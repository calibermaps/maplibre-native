#include <mln/test/util.hpp>
#include <mln/test/stub_file_source.hpp>
#include <mln/test/map_adapter.hpp>

#include <mln/gfx/headless_frontend.hpp>
#include <mln/map/bound_options.hpp>
#include <mln/map/camera.hpp>
#include <mln/map/map_observer.hpp>
#include <mln/map/map_options.hpp>
#include <mln/math/angles.hpp>
#include <mln/renderer/terrain_elevation_index.hpp>
#include <mln/renderer/update_parameters.hpp>
#include <mln/util/projection.hpp>
#include <mln/style/style.hpp>
#include <mln/util/image.hpp>
#include <mln/util/run_loop.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

using namespace mln;

namespace {

constexpr uint32_t demTileSize = 64;

// Ground that rises to the south: nothing north of the ridge line, then a steep climb to 6,000 m,
// as a function of latitude alone so the test knows the height anywhere.
constexpr double rampStartLatitude = 47.30;
double rampMeters(double latitude) {
    return std::clamp((rampStartLatitude - latitude) * 100000.0, 0.0, 6000.0);
}

std::string makeRampDEMTile(const std::string& url, double (*metersAt)(double) = rampMeters) {
    // ".../{z}-{x}-{y}.png"
    int z = 0, x = 0, y = 0;
    const auto name = url.substr(url.rfind('/') + 1);
    std::sscanf(name.c_str(), "%d-%d-%d.png", &z, &x, &y);
    const double n = std::pow(2.0, z);
    PremultipliedImage image({demTileSize, demTileSize});
    for (uint32_t row = 0; row < demTileSize; ++row) {
        const double mercatorY = (y + (row + 0.5) / demTileSize) / n;
        const double latitude = util::rad2deg(std::atan(std::sinh(M_PI * (1.0 - 2.0 * mercatorY))));
        const auto encoded = static_cast<uint32_t>(std::lround((metersAt(latitude) + 10000.0) * 10.0));
        for (uint32_t col = 0; col < demTileSize; ++col) {
            uint8_t* px = image.data.get() + (row * demTileSize + col) * 4;
            px[0] = static_cast<uint8_t>(encoded >> 16);
            px[1] = static_cast<uint8_t>((encoded >> 8) & 0xFF);
            px[2] = static_cast<uint8_t>(encoded & 0xFF);
            px[3] = 255;
        }
    }
    return encodePNG(image);
}

const char* climbStyle = R"STYLE({
  "version": 8,
  "sources": {
    "dem": {
      "type": "raster-dem",
      "tiles": ["http://example.com/{z}-{x}-{y}.png"],
      "encoding": "mapbox",
      "maxzoom": 14,
      "tileSize": 64
    }
  },
  "terrain": {"source": "dem", "exaggeration": 1.0},
  "layers": [{"id": "background", "type": "background", "paint": {"background-color": "#00ff00"}}]
})STYLE";

// One drawn frame: the eye it was drawn from, and the ground the map says the mesh drew under the eye
// and under the center (Map::getTerrainElevation, as handed over at the end of the frame), where a mesh
// tile was drawn. At pitch 85 the ground under the eye is often out of view, with no mesh drawn there.
struct Frame {
    double eyeLatitude;
    double eyeAltitude;
    bool meshUnderEye;
    std::optional<double> groundUnderEye;
    /// Map::getTerrainElevation under the eye: nothing where no elevation has loaded
    std::optional<double> publicGround;
    /// The ground the map kept the eye above there (TerrainElevationIndex::getElevationAhead), as it knew it
    /// before the frame
    std::optional<double> groundAhead;
    /// An update the map built before it read the heights of the frame before, drawn again
    bool stale;
    /// Whether the frame drew the climb itself, where the pan had waited on it, standing over the eye
    /// somewhere between the eye and the center: the view looks at it from inside
    bool climbOverTheEye;
};

// The ground the mesh draws at `latLng` (a placeholder where no elevation has loaded), from the heights
// handed to the map at the end of the frame
std::optional<double> drawnGround(const Map& map, const LatLng& latLng) {
    const auto index = map.getTerrainElevationIndex();
    return index ? index->getDrawnElevation(latLng) : std::nullopt;
}

bool meshDrawnAt(const TerrainElevationIndex* index, const LatLng& latLng) {
    if (!index) {
        return false;
    }
    for (const auto& id : index->getMeshTiles()) {
        const Point<double> world = Projection::project(latLng, id.canonical.z);
        if (std::floor(world.x) == id.canonical.x && std::floor(world.y) == id.canonical.y) {
            return true;
        }
    }
    return false;
}

struct FrameWatch final : MapObserver {
    std::function<void()> willStart;
    std::function<void()> didFinish;
    long frames = 0;
    void onWillStartRenderingFrame() override {
        if (willStart) willStart();
    }
    void onDidFinishRenderingFrame(const RenderFrameStatus&) override {
        ++frames;
        if (didFinish) didFinish();
    }
};

// A frontend whose renderer can draw an update the map built before it read the heights handed at the
// end of the previous frame, as a renderer on its own thread does (Android, Qt): a gesture step queued
// before the map lifts the camera is the next update drawn.
struct RenderThread final : HeadlessFrontend {
    using HeadlessFrontend::HeadlessFrontend;
    std::shared_ptr<UpdateParameters> latest;
    std::shared_ptr<UpdateParameters> drawing;
    void update(std::shared_ptr<UpdateParameters> parameters) override {
        latest = parameters;
        drawing = parameters;
        HeadlessFrontend::update(std::move(parameters));
    }
    void drawAgain(const std::shared_ptr<UpdateParameters>& stale) {
        drawing = stale;
        HeadlessFrontend::update(stale);
        renderFrame();
        drawing = latest;
        HeadlessFrontend::update(latest);
    }
};

// A continuous map over the climb with the clamp on, at pitch 85 looking north, as in the TerrainCamera
// climb tests. Tiles first asked for while `holdNewTiles` is set are not sent until it is cleared.
struct ClimbOnASlowLink {
    util::RunLoop loop;
    FrameWatch watch;
    std::shared_ptr<StubFileSource> fileSource = std::make_shared<StubFileSource>(ResourceOptions::Default(),
                                                                                  ClientOptions());
    RenderThread frontend{{390, 844}, 1};
    MapAdapter map;
    std::set<std::string> askedFor;
    /// Each frame is followed by the update it was drawn with, drawn again
    bool drawStaleUpdates = false;
    std::shared_ptr<UpdateParameters> frameParameters;
    bool drawingStale = false;
    std::set<std::string> held;
    bool holdNewTiles = false;
    /// The ground of the tiles sent from now on
    double (*metersAt)(double) = rampMeters;
    std::vector<Frame> frames;
    std::optional<LatLngAltitude> frameEye;
    LatLng frameCenter;
    std::optional<double> frameGroundAhead;
    /// South of here, the ground had not loaded when the tiles were held back
    double heldSouthOf = -90.0;

    ClimbOnASlowLink()
        : map(frontend, watch, fileSource, MapOptions().withMapMode(MapMode::Continuous).withSize(frontend.getSize())) {
        fileSource->tileResponse = [this](const Resource& resource) -> std::optional<Response> {
            if (askedFor.insert(resource.url).second && holdNewTiles) {
                held.insert(resource.url);
            }
            if (holdNewTiles && held.contains(resource.url)) {
                return std::nullopt;
            }
            Response res;
            res.data = std::make_shared<std::string>(makeRampDEMTile(resource.url, metersAt));
            return res;
        };
        // The camera the frame is drawn with, which is the map's unless an old update is drawn again
        watch.willStart = [this] {
            frameParameters = frontend.drawing;
            frameEye = frameParameters->transformState.getFreeCameraOptions().getLocation();
            frameCenter = frameParameters->transformState.getLatLng();
            const auto index = map.getTerrainElevationIndex();
            frameGroundAhead = index && frameEye ? index->getElevationAhead(frameEye->location) : std::nullopt;
        };
        watch.didFinish = [this] {
            if (frameEye) {
                const auto index = map.getTerrainElevationIndex();
                bool climbOverTheEye = false;
                for (int step = 0; step <= 20; ++step) {
                    const double t = step / 20.0;
                    const LatLng point{frameEye->location.latitude() * (1 - t) + frameCenter.latitude() * t,
                                       frameEye->location.longitude() * (1 - t) + frameCenter.longitude() * t};
                    const double climb = rampMeters(point.latitude());
                    const auto drawn = drawnGround(map, point);
                    climbOverTheEye |= point.latitude() < heldSouthOf && meshDrawnAt(index.get(), point) && drawn &&
                                       std::abs(*drawn - climb) < 50.0 && climb > frameEye->altitude + 100.0;
                }
                frames.push_back({frameEye->location.latitude(),
                                  frameEye->altitude,
                                  meshDrawnAt(index.get(), frameEye->location),
                                  drawnGround(map, frameEye->location),
                                  map.getTerrainElevation(frameEye->location),
                                  frameGroundAhead,
                                  drawingStale,
                                  climbOverTheEye});
            }
        };
        map.setCenterClampedToGround(true);
        map.setBounds(BoundOptions().withMaxPitch(85.0));
        map.getStyle().loadJSON(climbStyle);
        map.jumpTo(CameraOptions().withCenter(LatLng{47.34, 11.4041}).withZoom(14.0).withPitch(85.0).withBearing(0.0));
        settle();
        // The center near the ridge line, the eye lifted onto the climb behind it
        map.jumpTo(CameraOptions().withCenter(LatLng{47.30, 11.4041}));
        settle();
        frames.clear();
    }

    // Until the map has drawn `count` more frames; a still map is asked for each
    void drawFrames(long count) {
        for (long i = 0; i < count; ++i) {
            map.triggerRepaint();
            const long target = watch.frames + 1;
            const auto end = std::chrono::steady_clock::now() + std::chrono::minutes(1);
            while (watch.frames < target && std::chrono::steady_clock::now() < end) {
                loop.runOnce();
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            if (drawStaleUpdates && frameParameters) {
                drawingStale = true;
                frontend.drawAgain(frameParameters);
                drawingStale = false;
            }
        }
    }

    // Draws frames until the ground under the eye is loaded and the camera has stopped moving for ten
    // frames in a row; 300 frames at most.
    void settle() {
        const auto camera = [&] {
            const auto eye = map.getFreeCameraOptions().getLocation();
            return std::make_pair(eye ? eye->altitude : 0.0, map.getCameraOptions().centerAltitude.value_or(0.0));
        };
        auto last = camera();
        int still = 0;
        for (int frame = 0; frame < 300 && still < 10; ++frame) {
            drawFrames(1);
            const auto eye = map.getFreeCameraOptions().getLocation();
            const bool known = eye && map.getTerrainElevation(eye->location);
            const auto now = camera();
            still = known && now == last ? still + 1 : 0;
            last = now;
        }
    }

    double eyeAltitude() const {
        const auto eye = map.getFreeCameraOptions().getLocation();
        return eye ? eye->altitude : 0.0;
    }
};

} // namespace

namespace {

struct Counts {
    size_t frames = 0;
    int unknown = 0;
    int under = 0;
    double worst = 0.0;
    int underClimb = 0;
    int dips = 0;
    int madeUp = 0;
};

// The finger drags the center south up the climb, a step a frame, onto ground whose elevation is held
// back, and the elevation arrives while the finger is still down.
Counts panOntoGroundStillLoading(ClimbOnASlowLink& rig, bool drawStaleUpdates) {
    Counts counts;
    EXPECT_GT(rig.eyeAltitude(), rampMeters(rig.map.getFreeCameraOptions().getLocation()->location.latitude()))
        << "the eye starts over the climb";
    rig.holdNewTiles = true;
    rig.heldSouthOf = rig.map.getFreeCameraOptions().getLocation()->location.latitude();
    rig.map.setGestureInProgress(true);
    for (int i = 0; i < 40; ++i) {
        rig.map.moveBy({0, -4});
        rig.drawFrames(1);
    }
    EXPECT_FALSE(rig.held.empty()) << "the pan asked for no tile";
    if (rig.frames.empty() || rig.frames.back().eyeAltitude + 500.0 >= rampMeters(rig.frames.back().eyeLatitude)) {
        ADD_FAILURE() << "the pan did not reach ground far above the eye";
        return counts;
    }

    rig.holdNewTiles = false;
    rig.drawStaleUpdates = drawStaleUpdates;
    for (int frame = 0; frame < 300; ++frame) {
        rig.drawFrames(1);
        // Until the climb under the eye has loaded
        const auto eye = rig.map.getFreeCameraOptions().getLocation();
        const auto ground = eye ? rig.map.getTerrainElevation(eye->location) : std::nullopt;
        if (ground && std::abs(*ground - rampMeters(eye->location.latitude())) < 50.0) {
            break;
        }
    }
    rig.drawFrames(10);
    rig.drawStaleUpdates = false;
    rig.map.setGestureInProgress(false);

    counts.frames = rig.frames.size();
    double lastFresh = -std::numeric_limits<double>::infinity();
    for (const Frame& frame : rig.frames) {
        if (!frame.stale) {
            counts.dips += frame.eyeAltitude < lastFresh - 0.5 ? 1 : 0;
            lastFresh = frame.eyeAltitude;
        }
        counts.underClimb += frame.climbOverTheEye ? 1 : 0;
        if (!frame.meshUnderEye) {
            continue;
        }
        if (!frame.groundUnderEye) {
            ++counts.unknown;
            continue;
        }
        if (frame.eyeAltitude < *frame.groundUnderEye) {
            ++counts.under;
            counts.worst = std::max(counts.worst, *frame.groundUnderEye - frame.eyeAltitude);
        }
        // Drawn on a placeholder, far from the climb: no elevation has loaded under the eye
        if (std::abs(*frame.groundUnderEye - rampMeters(frame.eyeLatitude)) > 100.0 && frame.publicGround) {
            ++counts.madeUp;
        }
    }
    return counts;
}

} // namespace

// A pan up a climb on a slow link carries the eye over ground whose elevation is still on the way. The
// mesh draws that ground on a placeholder surface level with the ground around it, and the map did not
// know that surface, so nothing kept the eye above it. When the elevation came, the frame that drew it
// was drawn with the eye where it was, a kilometer under the climb, and the camera was lifted only in the
// frame after. The eye stays above the ground drawn under it in every frame, and above the climb from
// the first frame that draws it; the camera never comes down on the way. The heights the map answers an
// app stay those of elevation that has loaded: where the mesh still draws a placeholder,
// Map::getTerrainElevation (and the platforms' lookups built on it) say nothing.
TEST(TerrainEyeOverUnloadedGround, TheEyeIsAboveTheGroundDrawnUnderItInEveryFrame) {
    ClimbOnASlowLink rig;
    const Counts counts = panOntoGroundStillLoading(rig, false);
    EXPECT_EQ(counts.unknown, 0) << "frames whose ground drawn under the eye the map does not know, of "
                                 << counts.frames;
    EXPECT_EQ(counts.under, 0) << "frames drawn with the eye under the ground drawn there, by up to " << counts.worst
                               << " m";
    EXPECT_EQ(counts.underClimb, 0) << "frames that draw the climb that arrived standing over the eye";
    EXPECT_EQ(counts.dips, 0) << "frames where the camera came down";
    EXPECT_EQ(counts.madeUp, 0) << "frames where Map::getTerrainElevation answered a placeholder's height";
    EXPECT_GT(rig.eyeAltitude(), rampMeters(rig.map.getFreeCameraOptions().getLocation()->location.latitude()));
}

// A renderer on its own thread draws the last update it was sent. One the map sent before it read the
// heights of the frame that brought the elevation, with the camera still under it, can be the next one
// drawn: the elevation is held until an update says its camera was placed with it.
TEST(TerrainEyeOverUnloadedGround, AnUpdateSentBeforeTheLiftIsNotDrawnFromInsideTheGround) {
    ClimbOnASlowLink rig;
    const Counts counts = panOntoGroundStillLoading(rig, true);
    EXPECT_EQ(counts.underClimb, 0) << "frames that draw the climb that arrived standing over the eye";
    EXPECT_EQ(counts.under, 0) << "frames drawn with the eye under the ground drawn there, by up to " << counts.worst
                               << " m";
}

// The elevation arrives a tile at a time, from the north. Until the eye's own comes, each tile next to it
// raises the placeholder drawn under the eye: that frame, too, waits until the camera is above it.
TEST(TerrainEyeOverUnloadedGround, TilesThatArriveAroundTheEyeDoNotRaiseTheGroundOverIt) {
    ClimbOnASlowLink rig;
    rig.holdNewTiles = true;
    rig.map.setGestureInProgress(true);
    for (int i = 0; i < 40; ++i) {
        rig.map.moveBy({0, -4});
        rig.drawFrames(1);
    }
    ASSERT_FALSE(rig.held.empty()) << "the pan asked for no tile";
    rig.frames.clear();
    rig.drawStaleUpdates = true;
    for (int i = 0; i < 300 && !rig.held.empty(); ++i) {
        rig.held.erase(rig.held.begin());
        rig.drawFrames(4);
    }
    rig.drawStaleUpdates = false;
    rig.map.setGestureInProgress(false);
    double worst = 0.0;
    int over = 0;
    for (const Frame& frame : rig.frames) {
        if (frame.meshUnderEye && frame.groundUnderEye) {
            ++over;
            worst = std::max(worst, *frame.groundUnderEye - frame.eyeAltitude);
        }
    }
    EXPECT_GT(over, 0) << "no frame drew ground under the eye";
    EXPECT_EQ(worst, 0.0) << "meters the eye was under the ground drawn there";
}

// The ground that arrives can stand lower than the placeholder the camera was lifted over. The camera
// keeps its height while the finger is down, as it does when it passes a ridge that has loaded.
TEST(TerrainEyeOverUnloadedGround, LowerGroundThatArrivesDoesNotDropTheCameraMidDrag) {
    ClimbOnASlowLink rig;
    rig.holdNewTiles = true;
    rig.map.setGestureInProgress(true);
    for (int i = 0; i < 40; ++i) {
        rig.map.moveBy({0, -4});
        rig.drawFrames(1);
    }
    ASSERT_FALSE(rig.held.empty()) << "the pan asked for no tile";
    const auto eye = rig.map.getFreeCameraOptions().getLocation();
    ASSERT_TRUE(eye && !rig.map.getTerrainElevation(eye->location)) << "the ground under the eye had loaded";

    rig.metersAt = [](double) {
        return 0.0;
    };
    rig.holdNewTiles = false;
    double lowest = eye->altitude;
    bool arrived = false;
    for (int frame = 0; frame < 300 && !arrived; ++frame) {
        rig.drawFrames(1);
        lowest = std::min(lowest, rig.eyeAltitude());
        arrived = rig.map.getTerrainElevation(eye->location).has_value();
    }
    ASSERT_TRUE(arrived);
    rig.drawFrames(10);
    lowest = std::min(lowest, rig.eyeAltitude());
    EXPECT_LT(*rig.map.getTerrainElevation(eye->location), eye->altitude - 500.0) << "the ground that arrived is low";
    EXPECT_GT(lowest, eye->altitude - 0.5) << "the camera dropped with the finger down";
    rig.map.setGestureInProgress(false);
}

// A flight's end puts the center on its ground. With the ground under the eye still loading, that took
// back the height that had kept the eye above the ground drawn there, and the last update of the flight,
// the one drawn until something else moves the map, had the eye inside the climb.
TEST(TerrainEyeOverUnloadedGround, AFlightEndsAboveGroundThatIsStillLoading) {
    ClimbOnASlowLink rig;
    rig.holdNewTiles = true;
    bool ended = false;
    AnimationOptions animation{Seconds(4)};
    animation.transitionFinishFn = [&] {
        ended = true;
    };
    rig.map.easeTo(CameraOptions().withCenter(LatLng{47.28, 11.4041}), animation);
    // The map asks for the frames itself: a repaint asked for here would replace the flight's last update,
    // the one to look at, before it is drawn
    const auto run = [&](std::chrono::seconds limit, bool untilEnded) {
        const auto stop = std::chrono::steady_clock::now() + limit;
        while (std::chrono::steady_clock::now() < stop && !(untilEnded && ended)) {
            if (untilEnded) {
                rig.frames.clear();
            }
            rig.loop.runOnce();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    run(std::chrono::seconds(60), true);
    ASSERT_TRUE(ended);
    run(std::chrono::seconds(1), false);
    int unknown = 0;
    double worst = 0.0;
    for (const Frame& frame : rig.frames) {
        unknown += !frame.publicGround && frame.groundAhead ? 1 : 0;
        worst = std::max(worst, frame.groundAhead ? *frame.groundAhead - frame.eyeAltitude : 0.0);
    }
    EXPECT_GT(unknown, 0) << "no frame over ground still loading, drawn on a placeholder, when the flight ended";
    EXPECT_EQ(worst, 0.0) << "meters the eye was under the ground there, from the flight's last frame on";
}

// A still image is drawn once everything has loaded, from the camera it was asked for: a renderer that
// held elevation back for a camera under it finished the image with the ground on placeholders, as no
// one lifts the camera there. Holding is for a continuous map with the clamp on.
TEST(TerrainEyeOverUnloadedGround, AStillImageDrawsTheElevationItHas) {
    for (const bool clamp : {false, true}) {
        util::RunLoop loop;
        auto fileSource = std::make_shared<StubFileSource>(ResourceOptions::Default(), ClientOptions());
        fileSource->tileResponse = [](const Resource& resource) -> std::optional<Response> {
            Response res;
            res.data = std::make_shared<std::string>(makeRampDEMTile(resource.url));
            return res;
        };
        HeadlessFrontend frontend{{390, 844}, 1};
        MapAdapter map(frontend,
                       MapObserver::nullObserver(),
                       fileSource,
                       MapOptions().withMapMode(MapMode::Static).withSize(frontend.getSize()));
        map.setCenterClampedToGround(clamp);
        map.setBounds(BoundOptions().withMaxPitch(85.0));
        map.getStyle().loadJSON(climbStyle);
        // The center on the ridge line, the eye a few hundred meters up, kilometers inside the climb
        map.jumpTo(CameraOptions().withCenter(LatLng{47.30, 11.4041}).withZoom(14.0).withPitch(85.0).withBearing(0.0));
        const auto first = frontend.render(map);
        const auto index = map.getTerrainElevationIndex();
        ASSERT_TRUE(index);
        int onPlaceholders = 0;
        for (const auto& [tile, ground] : index->getDrawnGround()) {
            onPlaceholders += ground.placeholder ? 1 : 0;
        }
        EXPECT_EQ(onPlaceholders, 0) << "mesh tiles of the still drawn on placeholders, clamp " << clamp;
        if (!clamp) {
            // The camera stays where it was asked for, so a second still is the same picture
            const auto second = frontend.render(map);
            size_t differing = 0;
            for (size_t i = 0; i < first.image.bytes(); i += 4) {
                differing += std::memcmp(first.image.data.get() + i, second.image.data.get() + i, 4) != 0 ? 1 : 0;
            }
            EXPECT_EQ(differing, 0u) << "pixels that differ between the first still and the second";
        }
    }
}
