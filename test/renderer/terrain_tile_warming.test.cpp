#include <mln/test/util.hpp>
#include <mln/test/map_adapter.hpp>

#include <mln/gfx/backend_scope.hpp>
#include <mln/gfx/headless_frontend.hpp>
#include <mln/map/bound_options.hpp>
#include <mln/map/camera.hpp>
#include <mln/map/map_observer.hpp>
#include <mln/map/map_options.hpp>
#include <mln/map/mode.hpp>
#include <mln/map/transform_state.hpp>
#include <mln/renderer/tile_warming.hpp>
#include <mln/storage/file_source.hpp>
#include <mln/storage/resource.hpp>
#include <mln/storage/resource_options.hpp>
#include <mln/storage/response.hpp>
#include <mln/style/style.hpp>
#include <mln/util/async_request.hpp>
#include <mln/util/chrono.hpp>
#include <mln/util/client_options.hpp>
#include <mln/util/image.hpp>
#include <mln/util/projection.hpp>
#include <mln/util/run_loop.hpp>
#include <mln/util/unitbezier.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <numbers>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

using namespace mln;

namespace {

double monotonicSeconds() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::string flatTile(uint8_t r, uint8_t g, uint8_t b) {
    constexpr uint32_t size = 64;
    PremultipliedImage image({size, size});
    for (uint32_t i = 0; i < size * size; ++i) {
        uint8_t* px = image.data.get() + i * 4;
        px[0] = r;
        px[1] = g;
        px[2] = b;
        px[3] = 255;
    }
    return encodePNG(image);
}

class LinkFileSource;

class LinkRequest : public AsyncRequest {
public:
    LinkRequest(LinkFileSource& source_, uint64_t id_)
        : source(source_),
          id(id_) {}
    ~LinkRequest() override;
    LinkFileSource& source;
    uint64_t id;
};

// A network link and the cache in front of it, as the tile loader sees them: a fixed number of
// requests on the wire at once, each taking `latency`; those waiting start High first, then
// Regular, then Low, first come first served within each (OnlineFileSource); a response is kept
// and answers every later cache request at once (MainResourceLoader with its database).
//
// A request at Low priority is one made ahead of the view; every other is the view's own.
class LinkFileSource : public FileSource {
public:
    struct TileStats {
        double firstAsked = -1; // by the view
        bool wanted = false;    // the view had it from the cache or asked the network for it
        double ready = -1;      // the view had its data
        double gaveUp = -1;     // the view let go of it before it came
        bool aheadFetched = false;
        bool viewFetched = false;
        bool aheadUsed = false;
    };

    double latency = 0.02;
    /// For requests ahead of the view; below 0, `latency`
    double aheadLatency = -1;
    size_t slots = 20;
    /// A request whose URL has this in it is never answered
    std::string stalled;
    /// A request whose URL has this in it is answered with no content
    std::string empty;
    bool cacheOnlyRequests = true;
    std::string demTile = flatTile(1, 173, 176);
    std::string imageTile = flatTile(120, 140, 90);

    std::map<std::string, TileStats> tiles;
    size_t viewStarted = 0;
    size_t aheadStarted = 0;
    /// Requests ahead made, started or not, and the most of them unanswered at one time
    size_t aheadAsked = 0;
    size_t aheadPeak = 0;
    std::set<std::string> aheadURLs;
    size_t aheadCanceledOnWire = 0;
    size_t aheadCanceledWaiting = 0;
    size_t viewCanceledOnWire = 0;

    std::unique_ptr<AsyncRequest> request(const Resource& resource, Callback callback) override {
        if (resource.kind != Resource::Kind::Tile) throw std::runtime_error("unexpected request " + resource.url);
        const uint64_t id = ++lastID;
        const bool ahead = resource.priority == Resource::Priority::Low;
        Pending pending{.id = id, .resource = resource, .callback = std::move(callback), .ahead = ahead};
        if (!ahead) {
            auto& stats = tiles[resource.url];
            if (stats.firstAsked < 0) stats.firstAsked = monotonicSeconds();
        }
        live.insert(id);
        if (ahead) {
            ++aheadAsked;
            aheadURLs.insert(resource.url);
            liveAhead.insert(id);
            aheadPeak = std::max(aheadPeak, liveAhead.size());
        }
        const bool inCache = cache.contains(resource.url);
        if (resource.loadingMethod == Resource::LoadingMethod::NetworkOnly && resource.priorExpires &&
            *resource.priorExpires > util::now()) {
            // The copy the tile already has is fresh: the request waits for it to expire
            // (OnlineFileRequest::schedule), which no run lasts long enough to see.
            return std::make_unique<LinkRequest>(*this, id);
        }
        if (resource.loadingMethod == Resource::LoadingMethod::CacheOnly ||
            (resource.loadingMethod == Resource::LoadingMethod::All && inCache)) {
            cacheLookups.push_back(std::move(pending));
        } else {
            const int queue = resource.priority == Resource::Priority::High ? 0 : ahead ? 2 : 1;
            if (!ahead) tiles[resource.url].wanted = true;
            waiting[queue].push_back(std::move(pending));
        }
        return std::make_unique<LinkRequest>(*this, id);
    }

    void cancel(uint64_t id) {
        if (!live.erase(id)) return;
        liveAhead.erase(id);
        const double now = monotonicSeconds();
        for (auto& queue : waiting) {
            for (const auto& pending : queue) {
                if (pending.id != id) continue;
                if (pending.ahead) {
                    ++aheadCanceledWaiting;
                } else {
                    noteGaveUp(pending.resource.url, now);
                }
            }
        }
        for (const auto& pending : onWire) {
            if (pending.id != id) continue;
            if (pending.ahead) {
                ++aheadCanceledOnWire;
            } else {
                ++viewCanceledOnWire;
                noteGaveUp(pending.resource.url, now);
            }
        }
        std::erase_if(onWire, [&](const Pending& pending) { return pending.id == id; });
    }

    // Answers what is due. Called from the test's loop, on the thread the requests were made on.
    void pump() {
        const double now = monotonicSeconds();

        auto lookups = std::move(cacheLookups);
        cacheLookups.clear();
        for (auto& pending : lookups) {
            if (!live.erase(pending.id)) continue;
            Response response;
            if (cache.contains(pending.resource.url)) {
                if (const std::string* data = payload(pending.resource.url)) {
                    response.data = std::make_shared<std::string>(*data);
                } else {
                    response.noContent = true;
                }
                response.expires = util::now() + std::chrono::hours(1);
                if (!pending.ahead) {
                    auto& stats = tiles[pending.resource.url];
                    stats.wanted = true;
                    if (stats.ready < 0) {
                        stats.ready = now;
                        stats.gaveUp = -1;
                        if (stats.aheadFetched && !stats.viewFetched) stats.aheadUsed = true;
                    }
                }
            } else {
                response.noContent = true;
                response.error = std::make_unique<Response::Error>(Response::Error::Reason::NotFound, "not cached");
            }
            pending.callback(response);
        }

        std::vector<Pending> done;
        for (auto it = onWire.begin(); it != onWire.end();) {
            if (it->finish <= now) {
                done.push_back(std::move(*it));
                it = onWire.erase(it);
            } else {
                ++it;
            }
        }
        for (auto& pending : done) {
            if (!live.erase(pending.id)) continue;
            liveAhead.erase(pending.id);
            cache.insert(pending.resource.url);
            auto& stats = tiles[pending.resource.url];
            if (pending.ahead) {
                stats.aheadFetched = true;
            } else {
                stats.viewFetched = true;
                if (stats.ready < 0) {
                    stats.ready = now;
                    stats.gaveUp = -1;
                }
            }
            Response response;
            const std::string* data = has(pending.resource.url, empty) ? nullptr : payload(pending.resource.url);
            if (data) {
                response.data = std::make_shared<std::string>(*data);
            } else {
                response.noContent = true;
            }
            response.expires = util::now() + std::chrono::hours(1);
            pending.callback(response);
        }

        for (auto& queue : waiting) {
            while (onWire.size() < slots && !queue.empty()) {
                Pending pending = std::move(queue.front());
                queue.pop_front();
                if (!live.contains(pending.id)) continue;
                pending.finish = has(pending.resource.url, stalled)
                                     ? std::numeric_limits<double>::infinity()
                                     : now + (pending.ahead && aheadLatency >= 0 ? aheadLatency : latency);
                (pending.ahead ? aheadStarted : viewStarted)++;
                onWire.push_back(std::move(pending));
            }
        }
    }

    bool quiet() const {
        return onWire.empty() && cacheLookups.empty() && waiting[0].empty() && waiting[1].empty() && waiting[2].empty();
    }

    /// Requests ahead of the view that are waiting or on the wire
    size_t aheadAlive() const { return liveAhead.size(); }

    /// Requests on the wire that will never be answered
    size_t stalledOnWire() const {
        return static_cast<size_t>(std::count_if(onWire.begin(), onWire.end(), [&](const Pending& pending) {
            return live.contains(pending.id) && has(pending.resource.url, stalled);
        }));
    }

    void resetCounts() {
        tiles.clear();
        viewStarted = aheadStarted = aheadCanceledOnWire = aheadCanceledWaiting = viewCanceledOnWire = 0;
        aheadAsked = 0;
        aheadURLs.clear();
        aheadPeak = liveAhead.size();
    }

    bool canRequest(const Resource&) const override { return true; }
    bool supportsCacheOnlyRequests() const override { return cacheOnlyRequests; }
    void setResourceOptions(ResourceOptions) override {}
    ResourceOptions getResourceOptions() override { return ResourceOptions::Default(); }
    void setClientOptions(ClientOptions) override {}
    ClientOptions getClientOptions() override { return {}; }

private:
    struct Pending {
        uint64_t id;
        Resource resource;
        Callback callback;
        bool ahead;
        double finish = 0;
    };

    void noteGaveUp(const std::string& url, double now) {
        auto& stats = tiles[url];
        if (stats.ready < 0) stats.gaveUp = now;
    }

    static bool has(const std::string& url, const std::string& part) {
        return !part.empty() && url.find(part) != std::string::npos;
    }

    // The bytes of a tile
    const std::string* payload(const std::string& url) const {
        return url.find("/dem/") != std::string::npos ? &demTile : &imageTile;
    }

    uint64_t lastID = 0;
    std::set<uint64_t> live;
    std::set<uint64_t> liveAhead;
    std::set<std::string> cache;
    std::vector<Pending> cacheLookups;
    std::array<std::deque<Pending>, 3> waiting;
    std::vector<Pending> onWire;
};

LinkRequest::~LinkRequest() {
    source.cancel(id);
}

// Imagery and elevation as the app's native 3D has them at its finest LiDAR setting
const char* terrainStyle = R"STYLE({
  "version": 8,
  "sources": {
    "dem": {
      "type": "raster-dem",
      "tiles": ["http://example.com/dem/{z}-{x}-{y}.png"],
      "encoding": "mapbox",
      "maxzoom": 17,
      "tileSize": 256
    },
    "image": {
      "type": "raster",
      "tiles": ["http://example.com/image/{z}-{x}-{y}.png"],
      "maxzoom": 17,
      "tileSize": 256
    }
  },
  "terrain": {"source": "dem", "exaggeration": 1.0},
  "layers": [{"id": "image", "type": "raster", "source": "image"}]
})STYLE";

struct Camera {
    double north = 0; // metres from the start
    double east = 0;
    double zoom = 15.6;
    double bearing = 0;
    double pitch = 60;
};

// Screen points per second to metres per second at the start
double metresPerPoint(double latitude, double zoom) {
    return 40075016.686 * std::cos(latitude * std::numbers::pi / 180.0) / (512.0 * std::pow(2.0, zoom));
}

// The same with two vector sources drawn over the imagery, as the app's maps have
const char* vectorStyle = R"STYLE({
  "version": 8,
  "sources": {
    "dem": {
      "type": "raster-dem",
      "tiles": ["http://example.com/dem/{z}-{x}-{y}.png"],
      "encoding": "mapbox",
      "maxzoom": 17,
      "tileSize": 256
    },
    "image": {
      "type": "raster",
      "tiles": ["http://example.com/image/{z}-{x}-{y}.png"],
      "maxzoom": 17,
      "tileSize": 256
    },
    "lines": {
      "type": "vector",
      "tiles": ["http://example.com/lines/{z}-{x}-{y}.mvt"],
      "maxzoom": 17
    },
    "lines2": {
      "type": "vector",
      "tiles": ["http://example.com/lines2/{z}-{x}-{y}.mvt"],
      "maxzoom": 17
    }
  },
  "terrain": {"source": "dem", "exaggeration": 1.0},
  "layers": [
    {"id": "image", "type": "raster", "source": "image"},
    {"id": "lines", "type": "line", "source": "lines", "source-layer": "lines"},
    {"id": "lines2", "type": "line", "source": "lines2", "source-layer": "lines"}
  ]
})STYLE";

const LatLng testStart{38.15224, -120.83795};

// z, x and y of a request for a tile of `source`, from its URL ("http://example.com/image/15-5-7.png")
std::optional<std::array<int, 3>> tileOfURL(const std::string& url, const std::string& source) {
    const std::string prefix = "http://example.com/" + source + "/";
    if (url.rfind(prefix, 0) != 0) return std::nullopt;
    int z = 0;
    int x = 0;
    int y = 0;
    // NOLINTNEXTLINE(cert-err34-c)
    if (std::sscanf(url.c_str() + prefix.size(), "%d-%d-%d", &z, &x, &y) != 3) return std::nullopt;
    return std::array<int, 3>{z, x, y};
}

// Tiles asked for ahead that the view has come to, and those of them the view then asked the
// network for itself
std::pair<size_t, size_t> inViewAndAskedAgain(const LinkFileSource& source) {
    std::pair<size_t, size_t> counts{0, 0};
    for (const auto& url : source.aheadURLs) {
        const auto it = source.tiles.find(url);
        if (it == source.tiles.end() || it->second.firstAsked < 0) continue;
        ++counts.first;
        if (it->second.wanted) ++counts.second;
    }
    return counts;
}

// A continuous map with terrain at a tilt of 60 degrees over a LinkFileSource, moved by the test
// in real time: the camera's motion is measured against the clock.
class WarmingTest {
public:
    explicit WarmingTest(const char* style = terrainStyle)
        : map(frontend,
              MapObserver::nullObserver(),
              fileSource,
              MapOptions().withMapMode(MapMode::Continuous).withSize(frontend.getSize())) {
        map.setTerrainLoadMode(TerrainLoadMode::Balanced);
        map.getStyle().loadJSON(style);
        map.setBounds(BoundOptions().withMaxPitch(85.0));
    }

    ~WarmingTest() { tileWarmingOptions() = savedOptions; }

    void jumpTo(const Camera& camera) {
        const double latitude = testStart.latitude() + camera.north / 111320.0;
        const double longitude = testStart.longitude() +
                                 camera.east / (111320.0 * std::cos(testStart.latitude() * std::numbers::pi / 180.0));
        map.jumpTo(CameraOptions()
                       .withCenter(LatLng{latitude, longitude})
                       .withZoom(camera.zoom)
                       .withBearing(camera.bearing)
                       .withPitch(camera.pitch));
    }

    void turnLoop() {
        fileSource->pump();
        loop.runOnce();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    void runFor(double seconds) {
        const double began = monotonicSeconds();
        while (monotonicSeconds() - began < seconds) turnLoop();
    }

    /// The start view, loaded over a fast link; then the counts start from nothing.
    void loadStart(double atMost = 20.0) {
        jumpTo(start);
        const double began = monotonicSeconds();
        double quietSince = -1;
        while (monotonicSeconds() - began < atMost) {
            turnLoop();
            const bool quiet = fileSource->stalled.empty() ? fileSource->quiet()
                                                           : fileSource->stalledOnWire() == stalledBefore;
            stalledBefore = fileSource->stalledOnWire();
            if (!quiet) {
                quietSince = -1;
            } else if (quietSince < 0) {
                quietSince = monotonicSeconds();
            } else if (monotonicSeconds() - quietSince >= 0.4) {
                break;
            }
        }
        fileSource->resetCounts();
    }

    /// A pan north at 150 screen points per second, the pace of a slow drag
    void pan(double seconds, const std::function<void(double)>& during = {}) {
        const double speed = 150.0 * metresPerPoint(testStart.latitude(), 15.6);
        const double began = monotonicSeconds();
        double t = 0;
        while (t < seconds) {
            Camera camera = start;
            camera.north += travelled + speed * t;
            jumpTo(camera);
            turnLoop();
            if (during) during(t);
            t = monotonicSeconds() - began;
        }
        travelled += speed * seconds;
    }

    /// Tiles the view had from what was fetched ahead
    std::ptrdiff_t usedAhead() const {
        return std::count_if(fileSource->tiles.begin(), fileSource->tiles.end(), [](const auto& tile) {
            return tile.second.aheadUsed;
        });
    }

    util::RunLoop loop;
    std::shared_ptr<LinkFileSource> fileSource = std::make_shared<LinkFileSource>();
    HeadlessFrontend frontend{Size{393, 852}, 1};
    MapAdapter map;
    Camera start;

private:
    TileWarmingOptions savedOptions = tileWarmingOptions();
    double travelled = 0;
    size_t stalledBefore = 0;
};

// Frames of a camera moving at fixed rates, a sixtieth of a second apart
struct Frames {
    TransformState state;
    TimePoint time = Clock::now();
    double latitude = 38.0;
    double longitude = -120.0;
    double zoom = 15.0;
    double bearing = 0.0; // radians

    Frames() {
        state.setSize(Size{400, 800});
        apply();
    }

    void apply() {
        state.setLatLngZoom(LatLng{latitude, longitude}, zoom);
        state.setBearing(bearing);
    }

    std::optional<TransformState> step(CameraPredictor& predictor,
                                       double seconds,
                                       double dLatitude = 0,
                                       double dBearing = 0,
                                       double frame = 1.0 / 60.0) {
        latitude += dLatitude;
        bearing += dBearing;
        apply();
        time += std::chrono::duration_cast<Duration>(std::chrono::duration<double>(frame));
        return predictor.predict(state, time, seconds);
    }
};

} // namespace

TEST(TerrainTileWarming, PredictorCarriesAPanForward) {
    CameraPredictor predictor;
    Frames frames;
    // 0.0006 degrees of latitude a second: about 100 screen points a second at this zoom
    const double perFrame = 0.0006 / 60.0;
    std::optional<TransformState> ahead;
    for (int i = 0; i < 60; ++i) ahead = frames.step(predictor, 1.0, perFrame);
    ASSERT_TRUE(ahead);
    EXPECT_FALSE(predictor.jumped());
    EXPECT_NEAR(ahead->getLatLng().latitude(), frames.latitude + 0.0006, 0.00006);
    EXPECT_NEAR(ahead->getLatLng().longitude(), frames.longitude, 1e-9);
    EXPECT_NEAR(ahead->getZoom(), frames.zoom, 1e-9);
}

TEST(TerrainTileWarming, PredictorCarriesATurnForwardAcrossSouth) {
    CameraPredictor predictor;
    Frames frames;
    // 20 degrees a second, starting just short of the bearing where the angle wraps
    frames.bearing = 170.0 * std::numbers::pi / 180.0;
    frames.apply();
    const double perFrame = 20.0 / 60.0 * std::numbers::pi / 180.0;
    std::optional<TransformState> ahead;
    for (int i = 0; i < 60; ++i) ahead = frames.step(predictor, 1.0, 0, perFrame);
    ASSERT_TRUE(ahead);
    EXPECT_FALSE(predictor.jumped());
    // 170 + 20 turned + 20 ahead = 210 degrees
    const double expected = 210.0 * std::numbers::pi / 180.0;
    const double difference = std::remainder(ahead->getBearing() - expected, 2.0 * std::numbers::pi);
    EXPECT_NEAR(difference, 0.0, 2.0 * std::numbers::pi / 180.0);
}

TEST(TerrainTileWarming, PredictorExpectsNothingOfAStillCamera) {
    CameraPredictor predictor;
    Frames frames;
    for (int i = 0; i < 30; ++i) {
        EXPECT_FALSE(frames.step(predictor, 1.0));
        EXPECT_FALSE(predictor.jumped());
    }
}

TEST(TerrainTileWarming, PredictorForgetsAMotionThatJumps) {
    CameraPredictor predictor;
    Frames frames;
    const double perFrame = 0.0006 / 60.0;
    for (int i = 0; i < 60; ++i) frames.step(predictor, 1.0, perFrame);

    // Further in one frame than the view is tall
    EXPECT_FALSE(frames.step(predictor, 1.0, 0.5));
    EXPECT_TRUE(predictor.jumped());
    // What it was doing before the jump is not carried on from where it landed
    EXPECT_FALSE(frames.step(predictor, 1.0));
    EXPECT_FALSE(predictor.jumped());
}

TEST(TerrainTileWarming, PredictorForgetsAMotionAfterAPause) {
    CameraPredictor predictor;
    Frames frames;
    const double perFrame = 0.0006 / 60.0;
    for (int i = 0; i < 60; ++i) frames.step(predictor, 1.0, perFrame);
    EXPECT_FALSE(frames.step(predictor, 1.0, perFrame, 0, /*frame*/ 0.8));
    EXPECT_FALSE(frames.step(predictor, 1.0));
}

TEST(TerrainTileWarming, PredictorLooksNoFurtherThanOneView) {
    CameraPredictor predictor;
    Frames frames;
    // 600 screen points a second, looked ahead ten seconds: 6000 points, the view is 800 tall
    const double perFrame = 0.0036 / 60.0;
    std::optional<TransformState> ahead;
    for (int i = 0; i < 60; ++i) ahead = frames.step(predictor, 10.0, perFrame);
    ASSERT_TRUE(ahead);
    const double worldSize = 512.0 * std::pow(2.0, frames.zoom);
    const double points = (ahead->getLatLng().latitude() - frames.latitude) / 360.0 * worldSize /
                          std::cos(frames.latitude * std::numbers::pi / 180.0);
    EXPECT_NEAR(points, 800.0, 8.0);
}

TEST(TerrainTileWarming, OffUnlessTheMapAsksForIt) {
    WarmingTest test;
    EXPECT_FALSE(test.map.getTerrainFetchAhead());
    test.loadStart();
    test.fileSource->latency = 0.1;
    test.pan(1.5);
    EXPECT_EQ(0u, test.fileSource->aheadAsked);
    EXPECT_GT(test.fileSource->viewStarted, 0u);
}

TEST(TerrainTileWarming, FetchesWhatAPanIsHeadingForOnce) {
    WarmingTest test;
    test.map.setTerrainFetchAhead(true);
    EXPECT_TRUE(test.map.getTerrainFetchAhead());
    test.loadStart();
    test.fileSource->latency = 0.1;
    test.pan(3.0);
    test.runFor(0.5);

    EXPECT_GT(test.fileSource->aheadStarted, 0u);
    EXPECT_LE(test.fileSource->aheadPeak, tileWarmingOptions().maxInFlight);
    size_t used = 0;
    for (const auto& [url, stats] : test.fileSource->tiles) {
        if (!stats.aheadFetched) continue;
        if (stats.aheadUsed) ++used;
        // What was fetched ahead is read from the cache, not fetched again by the view
        EXPECT_FALSE(stats.viewFetched) << url;
    }
    EXPECT_GT(used, 0u);
}

// The elevation under the camera's eye keeps the eye above the ground, and looking almost level the
// view does not show that ground.
TEST(TerrainTileWarming, FetchesTheGroundTheEyeWillBeOver) {
    WarmingTest test;
    test.map.setCenterClampedToGround(true);
    // Looking east and going north, the eye goes over ground that was never in view
    test.start.bearing = 90.0;
    test.start.pitch = 85.0;
    test.map.setTerrainFetchAhead(true);
    test.loadStart();
    test.fileSource->latency = 0.3;

    std::set<std::string> under;
    test.pan(6.0, [&](double) {
        const auto eye = test.map.getFreeCameraOptions().getLocation();
        ASSERT_TRUE(eye);
        constexpr int demMaxZoom = 17;
        const auto at = Projection::project(eye->location, demMaxZoom);
        under.insert("http://example.com/dem/" + std::to_string(demMaxZoom) + "-" +
                     std::to_string(static_cast<int>(at.x)) + "-" + std::to_string(static_cast<int>(at.y)) + ".png");
    });

    size_t needed = 0;
    size_t aheadUsed = 0;
    for (const auto& url : under) {
        const auto it = test.fileSource->tiles.find(url);
        if (it == test.fileSource->tiles.end() || it->second.ready < 0) continue;
        if (it->second.viewFetched || it->second.aheadUsed) ++needed;
        if (it->second.aheadUsed) ++aheadUsed;
    }
    EXPECT_GE(needed, 3u);
    // Not all of them: the eye comes to the first soon after the start
    EXPECT_GE(aheadUsed, 2u) << needed;
}

TEST(TerrainTileWarming, NoneWithoutACacheToFetchInto) {
    WarmingTest test;
    test.fileSource->cacheOnlyRequests = false;
    test.map.setTerrainFetchAhead(true);
    test.loadStart();
    test.fileSource->latency = 0.1;
    test.pan(1.5);
    EXPECT_EQ(0u, test.fileSource->aheadAsked);
}

// The request slots are shared by every source: while the view's own tiles wait for most of
// them, whichever source they belong to, a request ahead would only queue behind them.
TEST(TerrainTileWarming, NoneWhileTheViewOfAnySourceFillsTheSlots) {
    {
        WarmingTest test(vectorStyle);
        test.fileSource->slots = 200;
        test.fileSource->stalled = "/lines";
        test.map.setTerrainFetchAhead(true);
        test.loadStart();
        ASSERT_GE(test.fileSource->stalledOnWire(), 16u);
        test.fileSource->latency = 0.1;
        test.pan(1.5);
        EXPECT_GE(test.fileSource->stalledOnWire(), 16u);
        EXPECT_EQ(0u, test.fileSource->aheadAsked);
    }
    {
        // The same once the vector tiles have come
        WarmingTest test(vectorStyle);
        test.fileSource->slots = 200;
        test.fileSource->empty = "/lines";
        test.map.setTerrainFetchAhead(true);
        test.loadStart();
        test.fileSource->latency = 0.1;
        test.pan(1.5);
        EXPECT_GT(test.fileSource->aheadAsked, 0u);
    }
}

TEST(TerrainTileWarming, LetsGoWhenTheCameraJumpsOrItIsSwitchedOff) {
    WarmingTest test;
    test.map.setTerrainFetchAhead(true);
    test.loadStart();
    // Requests ahead that stay on the wire for the length of the test
    test.fileSource->aheadLatency = 60.0;
    test.pan(1.0);
    ASSERT_GT(test.fileSource->aheadAlive(), 0u);

    test.jumpTo(Camera{.north = 50000.0});
    test.runFor(0.3);
    EXPECT_EQ(0u, test.fileSource->aheadAlive());
    EXPECT_GT(test.fileSource->aheadCanceledOnWire, 0u);

    test.loadStart();
    test.pan(1.0);
    ASSERT_GT(test.fileSource->aheadAlive(), 0u);
    test.map.setTerrainFetchAhead(false);
    test.runFor(0.3);
    EXPECT_EQ(0u, test.fileSource->aheadAlive());
}

// Where an animated move ends is known from its first frame, further ahead than the camera's motion
// is ever carried.
TEST(TerrainTileWarming, FetchesTheViewAnAnimationEndsAt) {
    WarmingTest test;
    test.map.setTerrainFetchAhead(true);
    test.loadStart();
    test.fileSource->latency = 0.05;
    // Forty views north, ten a second
    const double latitude = testStart.latitude() + 40.0 * 852.0 * metresPerPoint(testStart.latitude(), 15.6) / 111320.0;
    const auto end = CameraOptions().withCenter(LatLng{latitude, testStart.longitude()});
    AnimationOptions animation(Seconds(4));
    animation.easing.emplace(0.0, 0.0, 1.0, 1.0);
    test.map.easeTo(end, animation);
    test.runFor(2.5);

    // Put at the end from fifteen views away, the view finds tiles there
    const auto usedOnTheWay = test.usedAhead();
    test.map.jumpTo(end);
    test.runFor(1.5);
    EXPECT_GE(test.usedAhead() - usedOnTheWay, 12);
    EXPECT_LE(test.fileSource->aheadPeak, tileWarmingOptions().maxInFlight);
}

// Between here and there the view needs tiles too
TEST(TerrainTileWarming, FetchesTheWayOfASlowAnimation) {
    WarmingTest test;
    test.map.setTerrainFetchAhead(true);
    test.loadStart();
    test.fileSource->latency = 0.1;
    // Seven views north, at the pace of WarmingTest::pan
    const double latitude = testStart.latitude() + 6000.0 * metresPerPoint(testStart.latitude(), 15.6) / 111320.0;
    AnimationOptions animation(Seconds(40));
    animation.easing.emplace(0.0, 0.0, 1.0, 1.0);
    test.map.easeTo(CameraOptions().withCenter(LatLng{latitude, testStart.longitude()}), animation);
    test.runFor(4.0);

    EXPECT_GE(test.usedAhead(), 4);
}

TEST(TerrainTileWarming, LetsGoOfTheEndOfAnInterruptedAnimation) {
    WarmingTest test;
    test.map.setTerrainFetchAhead(true);
    test.loadStart();
    // Requests ahead that stay on the wire for the length of the test
    test.fileSource->aheadLatency = 60.0;
    // It has hardly set off when it is interrupted, so that there is no motion to carry forward
    AnimationOptions animation(Seconds(4));
    animation.easing.emplace(1.0, 0.0, 1.0, 0.0);
    test.map.easeTo(CameraOptions().withCenter(LatLng{testStart.latitude() + 0.1, testStart.longitude()}), animation);
    test.runFor(0.5);
    ASSERT_GT(test.fileSource->aheadAlive(), 0u);
    test.map.cancelTransitions();
    test.runFor(0.3);
    EXPECT_EQ(0u, test.fileSource->aheadAlive());
}

// Too fast for one motion by the frame, and no jump all the same
TEST(TerrainTileWarming, KeepsTheEndOfAFastAnimationToItsArrival) {
    WarmingTest test;
    test.map.setTerrainFetchAhead(true);
    test.loadStart();
    test.fileSource->aheadLatency = 60.0;
    AnimationOptions animation(Milliseconds(500));
    animation.easing.emplace(0.0, 0.0, 1.0, 1.0);
    test.map.easeTo(CameraOptions().withCenter(LatLng{testStart.latitude() + 5.0, testStart.longitude()}), animation);
    test.runFor(1.0);
    EXPECT_GT(test.fileSource->aheadAlive(), 0u);
    EXPECT_EQ(0u, test.fileSource->aheadCanceledOnWire);
}

TEST(TerrainTileWarming, AsksForNothingOutsideASourcesBounds) {
    // Both sources end at the meridian the camera pans along: its east half has no tiles
    const double edge = testStart.longitude();
    std::string style = terrainStyle;
    const std::string bounds = R"("tileSize": 256, "bounds": [-121.5, 37.5, )" + std::to_string(edge) + ", 39.0]";
    for (auto at = style.find(R"("tileSize": 256)"); at != std::string::npos;
         at = style.find(R"("tileSize": 256)", at + bounds.size())) {
        style.replace(at, std::string(R"("tileSize": 256)").size(), bounds);
    }
    WarmingTest test(style.c_str());
    test.map.setTerrainFetchAhead(true);
    test.loadStart();
    test.fileSource->latency = 0.1;
    test.pan(3.0);

    ASSERT_FALSE(test.fileSource->aheadURLs.empty());
    for (const auto& url : test.fileSource->aheadURLs) {
        int z = 0;
        int x = 0;
        int y = 0;
        // NOLINTNEXTLINE(cert-err34-c)
        ASSERT_EQ(3, std::sscanf(url.substr(url.rfind('/') + 1).c_str(), "%d-%d-%d", &z, &x, &y)) << url;
        // The column of tiles the eastern edge of the bounds is in
        const double edgeColumn = std::floor((edge + 180.0) / 360.0 * static_cast<double>(1u << z));
        EXPECT_LE(x, edgeColumn) << url << " is east of the source's bounds";
    }
}

// The predicted view's cover starts the adaptive rule from the zoom the camera is heading for, not
// the one it has: this fails when the predicted cover keeps the view's own.
TEST(TerrainTileWarming, AsksAtTheDetailTheCameraIsZoomingTo) {
    WarmingTest test;
    test.map.setTileLodMode(TileLodMode::Adaptive);
    test.map.setTerrainFetchAhead(true);
    test.loadStart();
    test.jumpTo(Camera{.zoom = 12.0});
    test.runFor(2.0);
    test.fileSource->resetCounts();
    test.fileSource->latency = 0.1;

    // Zooming in at six tenths of a level a second, from 12 to 13.5: the view's own tiles are no
    // deeper than 15 until the very end. The adaptive rule gives the tiles of the view the camera
    // is heading for one level more, from the zoom it is heading for.
    const double began = monotonicSeconds();
    for (double t = 0; t < 2.5; t = monotonicSeconds() - began) {
        test.jumpTo(Camera{.zoom = 12.0 + 0.6 * t});
        test.turnLoop();
    }
    size_t deeperThanTheView = 0;
    for (const auto& url : test.fileSource->aheadURLs) {
        if (const auto tile = tileOfURL(url, "image"); tile && (*tile)[0] >= 16) ++deeperThanTheView;
    }
    EXPECT_GE(deeperThanTheView, 6u);
}

// With the camera still, nothing else draws a frame: the wait has to end all the same.
TEST(TerrainTileWarming, GivesUpAWaitWithTheCameraStill) {
    WarmingTest test;
    tileWarmingOptions().handOverSeconds = 30.0;
    test.map.setTerrainFetchAhead(true);
    test.loadStart();
    test.fileSource->latency = 0.05;
    test.fileSource->aheadLatency = 60.0;
    test.pan(3.0);
    // Long enough for the view's own tiles to come and for whatever they draw to be over
    test.runFor(1.5);
    ASSERT_EQ(0u, inViewAndAskedAgain(*test.fileSource).second);
    tileWarmingOptions().handOverSeconds = 0.5;
    test.runFor(1.0);
    EXPECT_GT(inViewAndAskedAgain(*test.fileSource).second, 0u);
}

// A tile that comes into view while its request ahead is on the wire waits for that request
// rather than ask again, but not for ever.
TEST(TerrainTileWarming, ViewTileWaitsForItsRequestAheadThenAsksForItself) {
    {
        WarmingTest test;
        tileWarmingOptions().handOverSeconds = 30.0;
        test.map.setTerrainFetchAhead(true);
        test.loadStart();
        // Requests ahead that stay on the wire for the length of the test
        test.fileSource->aheadLatency = 60.0;
        test.pan(3.0);
        const auto [inView, askedAgain] = inViewAndAskedAgain(*test.fileSource);
        EXPECT_GT(inView, 0u);
        EXPECT_EQ(0u, askedAgain);
    }
    {
        WarmingTest test;
        tileWarmingOptions().handOverSeconds = 0.3;
        test.map.setTerrainFetchAhead(true);
        test.loadStart();
        test.fileSource->aheadLatency = 60.0;
        test.pan(3.0);
        test.runFor(0.5);
        const auto [inView, askedAgain] = inViewAndAskedAgain(*test.fileSource);
        EXPECT_GT(inView, 0u);
        EXPECT_GT(askedAgain, 0u);
        EXPECT_GT(test.fileSource->aheadCanceledOnWire, 0u);
    }
}
