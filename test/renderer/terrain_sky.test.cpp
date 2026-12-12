#include <mln/test/util.hpp>
#include <mln/test/stub_file_source.hpp>
#include <mln/test/map_adapter.hpp>

#include <mln/gfx/headless_frontend.hpp>
#include <mln/map/bound_options.hpp>
#include <mln/map/camera.hpp>
#include <mln/map/map_options.hpp>
#include <mln/map/transform_state.hpp>
#include <mln/math/angles.hpp>
#include <mln/renderer/render_sky.hpp>
#include <mln/style/style.hpp>
#include <mln/util/image.hpp>
#include <mln/util/run_loop.hpp>

#include <memory>
#include <string>

using namespace mln;

namespace {

// Flat ground at sea level under a solid green drape, and a sky given by `sky` (none when empty).
// Without terrain the map is flat and the green is its background.
std::string skyStyle(const std::string& sky, bool terrain) {
    return std::string(R"STYLE({
  "version": 8,
  "sources": {
    "dem": {
      "type": "raster-dem",
      "tiles": ["http://example.com/dem/{z}-{x}-{y}.png"],
      "encoding": "mapbox",
      "maxzoom": 11,
      "tileSize": 256
    }
  },
  "layers": [{"id": "ground", "type": "background", "paint": {"background-color": "rgb(0, 200, 0)"}}])STYLE") +
           (terrain ? R"STYLE(, "terrain": {"source": "dem", "exaggeration": 1.0})STYLE" : "") +
           (sky.empty() ? std::string() : R"STYLE(, "sky": )STYLE" + sky) + "}";
}

// Sea level everywhere: Terrain-RGB (0 m + 10000) / 0.1 = 100000.
std::string flatTile() {
    PremultipliedImage image({256, 256});
    for (size_t i = 0; i < image.bytes(); i += 4) {
        image.data[i] = 1;
        image.data[i + 1] = 134;
        image.data[i + 2] = 160;
        image.data[i + 3] = 255;
    }
    return encodePNG(image);
}

class SkyView {
public:
    explicit SkyView(const std::string& sky,
                     NorthOrientation orientation = NorthOrientation::Upwards,
                     ViewportMode viewportMode = ViewportMode::Default,
                     bool terrain = true)
        : map{frontend,
              MapObserver::nullObserver(),
              fileSource,
              MapOptions()
                  .withMapMode(MapMode::Static)
                  .withSize(frontend.getSize())
                  .withNorthOrientation(orientation)
                  .withViewportMode(viewportMode)} {
        fileSource->tileResponse = [this](const Resource&) {
            Response res;
            res.data = std::make_shared<std::string>(dem);
            return res;
        };
        map.getStyle().loadJSON(skyStyle(sky, terrain));
        map.setBounds(BoundOptions().withMaxPitch(85.0));
    }

    void setTerrainLoadMode(TerrainLoadMode mode) { map.setTerrainLoadMode(mode); }

    PremultipliedImage render(double pitch, double roll = 0.0) {
        map.jumpTo(CameraOptions().withCenter(LatLng{46.0, 10.0}).withZoom(13.0).withPitch(pitch).withRoll(roll));
        PremultipliedImage image;
        for (int i = 0; i < 4; ++i) {
            loop.runOnce();
            image = frontend.render(map).image;
        }
        return image;
    }

private:
    util::RunLoop loop;
    std::shared_ptr<StubFileSource> fileSource = std::make_shared<StubFileSource>(ResourceOptions::Default(),
                                                                                  ClientOptions());
    const std::string dem = flatTile();
    HeadlessFrontend frontend{{512, 512}, 1};
    MapAdapter map;
};

std::array<int, 4> pixel(const PremultipliedImage& image, uint32_t x, uint32_t y) {
    const uint8_t* px = image.data.get() + (y * image.size.width + x) * 4;
    return {px[0], px[1], px[2], px[3]};
}

const std::array<int, 4> blue{0, 0, 255, 255};
const std::array<int, 4> green{0, 200, 0, 255};

} // namespace

// The sky begins where native's ground ends, at its far plane (TransformState::getFarZ): flat
// ground at sea level, a 512 px view (camera 768 px from the center) and a far plane 768 / (1 - 0.99)
// * 1.01 = 77,568 px away. At a pitch of 85 the camera is 768 cos 85 = 66.94 px up, and the ground
// at that depth is 768 (cos 85 - 66.94 / 77,568) / sin 85 = 66.53 px above the center; the sky
// begins a pixel under it. At 75 the ground ends 203.75 px up. Both are above maplibre-gl-js's
// horizon (57.07 and 174.9 px), which is nearer as its far plane is.
TEST(TerrainSky, TheSkyBeginsWhereTheGroundEnds) {
    TransformState state;
    state.setSize({512, 512});
    state.setMaxPitch(util::deg2rad(85.0));
    state.setLatLngZoom(LatLng{31.55, 35.38}, 15.0);
    state.setPitch(util::deg2rad(85.0));

    EXPECT_NEAR(state.getCameraToCenterDistance(), 768.0, 1e-3);
    EXPECT_NEAR(state.getFarZ(), 77568.0, 1e-2);
    EXPECT_NEAR(sky::horizon(state), 65.526, 1e-3);

    state.setPitch(util::deg2rad(75.0));
    EXPECT_NEAR(sky::horizon(state), 202.748, 1e-3);
}

// The fog's depth range is maplibre-gl-js's: at a pitch of 85 degrees in a 512 px view (its
// terrain/fog render tests) it runs from the camera's distance to sea level, 768 px, to gl-js's far
// plane at 5150.6 px (calculateNearFarZ). It fades in between pitches 60 and 70.
TEST(TerrainSky, TheFogPlanesAreGLJSs) {
    TransformState state;
    state.setSize({512, 512});
    state.setMaxPitch(util::deg2rad(85.0));
    state.setLatLngZoom(LatLng{31.55, 35.38}, 15.0);
    state.setPitch(util::deg2rad(85.0));

    const sky::FogPlanes planes = sky::fogPlanes(state);
    EXPECT_NEAR(planes.nearZ, 768.0, 1e-3);
    EXPECT_NEAR(planes.farZ, 5150.58, 1e-2);

    EXPECT_EQ(sky::fogOpacity(util::deg2rad(55.0)), 0.0);
    EXPECT_NEAR(sky::fogOpacity(util::deg2rad(65.0)), 0.5, 1e-9);
    EXPECT_EQ(sky::fogOpacity(util::deg2rad(85.0)), 1.0);
}

// Above the horizon the view shows the sky color; the ground below keeps its drape.
TEST(TerrainSky, TheSkyFillsTheViewAboveTheHorizon) {
    SkyView view(
        R"({"sky-color": "#0000ff", "horizon-color": "#0000ff", "sky-horizon-blend": 0, "fog-ground-blend": 1})");
    const PremultipliedImage image = view.render(80.0);
    for (uint32_t x = 0; x < 512; x += 32) {
        EXPECT_EQ(pixel(image, x, 0), blue) << "x " << x;
        EXPECT_EQ(pixel(image, x, 511), green) << "x " << x;
    }
}

// With no sky in the style nothing is drawn above the horizon, as before.
TEST(TerrainSky, NoSkyLeavesTheViewClearAboveTheHorizon) {
    SkyView view("");
    const PremultipliedImage image = view.render(80.0);
    EXPECT_EQ(pixel(image, 256, 0)[3], 0);
    EXPECT_EQ(pixel(image, 256, 511), green);
}

// The sky turns from the sky color to the horizon color over sky-horizon-blend of half the view,
// as (1 - distance / blend)^2 (maplibre-gl-js sky.fragment.glsl).
TEST(TerrainSky, TheSkyBlendsIntoTheHorizonColor) {
    SkyView view(
        R"({"sky-color": "#0000ff", "horizon-color": "#ff0000", "sky-horizon-blend": 1, "fog-ground-blend": 1})");
    const PremultipliedImage image = view.render(85.0);
    // The sky begins 65.53 px above the center (TheSkyBeginsWhereTheGroundEnds), at row 190.47; the
    // blend runs 256 px above it.
    const std::array<int, 4> top = pixel(image, 256, 0);
    const double t = std::pow(1.0 - (190.47 - 0.5) / 256.0, 2.0);
    EXPECT_NEAR(top[0], 255 * t, 2.0);
    EXPECT_NEAR(top[2], 255 * (1.0 - t), 2.0);
    // Toward the horizon the red grows.
    EXPECT_GT(pixel(image, 256, 180)[0], pixel(image, 256, 100)[0]);
}

// Rolled upside down, the sky is at the bottom of the view and the ground at the top.
TEST(TerrainSky, TheSkyTurnsWithTheRoll) {
    SkyView view(
        R"({"sky-color": "#0000ff", "horizon-color": "#0000ff", "sky-horizon-blend": 0, "fog-ground-blend": 1})");
    const PremultipliedImage image = view.render(80.0, 180.0);
    EXPECT_EQ(pixel(image, 256, 511), blue);
    EXPECT_EQ(pixel(image, 256, 0), green);
}

// No sky shows where native has ground: below the row where its ground ends at the far plane
// (TheSkyBeginsWhereTheGroundEnds). On a flat map the background is the clear color, so a sky line
// lower than the ground end showed sky there. On terrain with the mesh capped at 24 tiles (the
// Performance load mode) the mesh still reaches the far plane, its far tiles flat while they wait.
TEST(TerrainSky, NoSkyShowsBelowTheGroundEnd) {
    const std::string sky =
        R"({"sky-color": "#0000ff", "horizon-color": "#0000ff", "sky-horizon-blend": 0, "fog-ground-blend": 1})";
    // The rows the ground ends at, 256 - 66.53 and 256 - 203.75
    for (const auto& [pitch, groundEnd] : {std::pair{85.0, 189.47}, std::pair{75.0, 52.25}}) {
        SkyView flat(sky, NorthOrientation::Upwards, ViewportMode::Default, /*terrain=*/false);
        SkyView terrain(sky);
        terrain.setTerrainLoadMode(TerrainLoadMode::Performance);
        for (auto* view : {&flat, &terrain}) {
            const PremultipliedImage image = view->render(pitch);
            int skyBelow = 0;
            for (uint32_t y = static_cast<uint32_t>(groundEnd) + 2; y < 512; ++y) {
                for (uint32_t x = 0; x < 512; ++x) skyBelow += pixel(image, x, y) == blue ? 1 : 0;
            }
            EXPECT_EQ(skyBelow, 0) << (view == &flat ? "flat" : "terrain") << " at pitch " << pitch;
            // Above the ground end the sky shows
            EXPECT_EQ(pixel(image, 256, static_cast<uint32_t>(groundEnd) - 2), blue)
                << (view == &flat ? "flat" : "terrain") << " at pitch " << pitch;
        }
    }
}

// The far ground takes the fog as maplibre-gl-js draws it (draw_fog.ts, fog.fragment.glsl): the fog
// color over the ground, alpha blended at (fog depth past fog-ground-blend)^2. At a pitch of 85 the
// ground past gl-js's far plane, which native draws up to its own (TheSkyBeginsWhereTheGroundEnds),
// is all the horizon color, and the near ground keeps the drape. Below a pitch of 60 there is no fog.
TEST(TerrainSky, FarGroundTakesTheFog) {
    SkyView view(R"({"sky-color": "#0000ff", "horizon-color": "#0000ff", "fog-color": "#0000ff",
                     "sky-horizon-blend": 0, "fog-ground-blend": 0.5, "horizon-fog-blend": 0})");
    const PremultipliedImage image = view.render(85.0);
    EXPECT_EQ(pixel(image, 256, 511), green);
    for (const uint32_t y : {192u, 196u}) {
        const auto px = pixel(image, 256, y);
        EXPECT_LE(px[1], 2) << "y " << y;
        EXPECT_GE(px[2], 253) << "y " << y;
    }
    // Row 215: the ground is 1933 px deep (66.94 px of camera height over the sine of 5 degrees less
    // atan(40.5 / 768)), so the fog depth is 5150.6 / 4382.6 * (1 - 768 / 1933) = 0.708 and the fog
    // covers ((0.708 - 0.5) / 0.5)^2 = 0.174 of the green: 200 * 0.826 = 165 green, 255 * 0.174 = 44 blue.
    EXPECT_NEAR(pixel(image, 256, 215)[1], 165, 4);
    EXPECT_NEAR(pixel(image, 256, 215)[2], 44, 4);
    // Down the view the fog thins out.
    int previous = 255;
    for (uint32_t y = 201; y < 512; y += 8) {
        const int fogBlue = pixel(image, 256, y)[2];
        EXPECT_LE(fogBlue, previous) << "y " << y;
        previous = fogBlue;
    }

    const PremultipliedImage at55 = view.render(55.0);
    for (uint32_t y = 0; y < 512; y += 16) {
        EXPECT_EQ(pixel(at55, 256, y), green) << "y " << y;
    }
}

// A north orientation other than up and a flipped viewport turn the view, and the sky turns with
// the ground: of the middles of the four edges of the view, the one the ground does not reach shows
// the sky, not the clear color.
TEST(TerrainSky, TheSkyTurnsWithTheNorthOrientationAndAFlippedViewport) {
    const std::string sky =
        R"({"sky-color": "#0000ff", "horizon-color": "#0000ff", "sky-horizon-blend": 0, "fog-ground-blend": 1})";
    struct Case {
        const char* label;
        NorthOrientation orientation;
        ViewportMode viewportMode;
    };
    for (const Case& c : {Case{"rightwards", NorthOrientation::Rightwards, ViewportMode::Default},
                          Case{"leftwards", NorthOrientation::Leftwards, ViewportMode::Default},
                          Case{"downwards", NorthOrientation::Downwards, ViewportMode::Default},
                          Case{"flipped", NorthOrientation::Upwards, ViewportMode::FlippedY}}) {
        SkyView view(sky, c.orientation, c.viewportMode);
        const PremultipliedImage image = view.render(80.0);
        int groundEdges = 0;
        int skyEdges = 0;
        for (const auto& [x, y] :
             {std::pair{0u, 256u}, std::pair{511u, 256u}, std::pair{256u, 0u}, std::pair{256u, 511u}}) {
            const auto px = pixel(image, x, y);
            groundEdges += px == green ? 1 : 0;
            skyEdges += px == blue ? 1 : 0;
        }
        EXPECT_EQ(groundEdges, 3) << c.label;
        EXPECT_EQ(skyEdges, 1) << c.label;
    }
}
