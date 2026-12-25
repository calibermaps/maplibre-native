#include <mln/test/util.hpp>
#include <mln/test/stub_file_source.hpp>
#include <mln/test/map_adapter.hpp>

#include <mln/gfx/backend_scope.hpp>
#include <mln/gfx/headless_frontend.hpp>
#include <mln/map/camera.hpp>
#include <mln/map/map_options.hpp>
#include <mln/map/mode.hpp>
#include <mln/renderer/renderer.hpp>
#include <mln/style/style.hpp>
#include <mln/util/image.hpp>
#include <mln/util/run_loop.hpp>

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>

// On the Android emulator the renderer throws every layer's drawables away and builds them again on every
// frame (Renderer::enableAndroidEmulatorGoldfishMitigation), so the same content comes back on drawables
// that are new each time. OpenGL only, as the mitigation is.
#if MLN_RENDER_BACKEND_OPENGL

using namespace mln;

namespace {

// Flat ground under one red polygon, in tiles no deeper than SOURCE_MAXZOOM. The background is white.
const char* redStyle = R"STYLE({
  "version": 8,
  "sources": {
    "dem": {
      "type": "raster-dem",
      "tiles": ["http://example.com/dem/{z}-{x}-{y}.png"],
      "encoding": "mapbox",
      "maxzoom": 11,
      "tileSize": 256
    },
    "red": {
      "type": "geojson",
      "maxzoom": SOURCE_MAXZOOM,
      "data": {"type": "Polygon", "coordinates": [[[8, 45], [12, 45], [12, 47], [8, 47], [8, 45]]]}
    }
  },
  "terrain": {"source": "dem", "exaggeration": 1.0},
  "layers": [
    {"id": "background", "type": "background", "paint": {"background-color": "#ffffff"}},
    {"id": "red", "type": "fill", "source": "red", "paint": {"fill-color": "#ff0000", "fill-antialias": false}}
  ]
})STYLE";

std::string demTile() {
    PremultipliedImage image({256, 256});
    for (uint32_t i = 0; i < 256 * 256; ++i) {
        uint8_t* px = image.data.get() + i * 4;
        // Sea level in Terrain-RGB: (0 + 10000) / 0.1 = 100000 = 1 * 65536 + 134 * 256 + 160
        px[0] = 1;
        px[1] = 134;
        px[2] = 160;
        px[3] = 255;
    }
    return encodePNG(image);
}

/// A map of the style above, drawn as the Android emulator draws it.
struct EmulatorMap {
    EmulatorMap(uint32_t viewSize, int sourceMaxZoom, TerrainLoadMode mode)
        : frontend({viewSize, viewSize}, 1),
          map(frontend,
              MapObserver::nullObserver(),
              fileSource,
              MapOptions().withMapMode(MapMode::Continuous).withSize(frontend.getSize())) {
        fileSource->tileResponse = [dem = demTile()](const Resource&) {
            Response res;
            res.data = std::make_shared<std::string>(dem);
            return res;
        };
        frontend.getRenderer()->enableAndroidEmulatorGoldfishMitigation(true);
        map.setTerrainLoadMode(mode);
        std::string style = redStyle;
        const std::string placeholder = "SOURCE_MAXZOOM";
        style.replace(style.find(placeholder), placeholder.size(), std::to_string(sourceMaxZoom));
        map.getStyle().loadJSON(style);
    }

    void pump(std::chrono::milliseconds duration) {
        const auto end = std::chrono::steady_clock::now() + duration;
        while (std::chrono::steady_clock::now() < end) {
            loop.runOnce();
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
        }
    }

    /// The share of the lower half of the view, all of it ground, that is red
    double red() {
        gfx::BackendScope guard{*frontend.getBackend()};
        const PremultipliedImage image = frontend.readStillImage();
        std::size_t count = 0;
        for (uint32_t i = image.size.width * (image.size.height / 2); i < image.size.area(); ++i) {
            const uint8_t* px = image.data.get() + i * 4;
            count += px[0] > 200 && px[1] < 60 && px[2] < 60;
        }
        return static_cast<double>(count) / (image.size.width * (image.size.height - image.size.height / 2));
    }

    /// The red share once the ground is all red, or after `limit`
    double redWithin(std::chrono::seconds limit) {
        const auto end = std::chrono::steady_clock::now() + limit;
        pump(std::chrono::milliseconds(500)); // a frame is drawn before the first read
        while (red() < 0.99 && std::chrono::steady_clock::now() < end) {
            pump(std::chrono::milliseconds(100));
        }
        return red();
    }

    util::RunLoop loop;
    std::shared_ptr<StubFileSource> fileSource = std::make_shared<StubFileSource>(ResourceOptions::Default(),
                                                                                  ClientOptions());
    HeadlessFrontend frontend;
    MapAdapter map;
};

CameraOptions view(double longitude, double zoom) {
    return CameraOptions().withCenter(LatLng{46.0, longitude}).withZoom(zoom).withPitch(50.0);
}

} // namespace

// One tile of zoom 10 covers every drape target of a view at zoom 15. A pan brings new targets under that
// same tile, so the draped content is unchanged and its tweakers were skipped. The drawables were new,
// though, and had no uniforms: the new targets baked empty, and kept it.
TEST(TerrainDrape, APanBakesDrawablesRebuiltWithTheSameContent) {
    EmulatorMap emulator(256, 10, TerrainLoadMode::Quality);
    emulator.map.jumpTo(view(9.95, 15.0));
    ASSERT_GT(emulator.redWithin(std::chrono::seconds(30)), 0.99) << "the first view";

    // About three tiles of zoom 15 to the side, inside the same tile of zoom 10
    emulator.map.jumpTo(view(9.98, 15.0));
    EXPECT_GT(emulator.redWithin(std::chrono::seconds(5)), 0.99) << "after the pan";
}

// The load mode's budget of new tiles a frame counts every tile as new here, so the tiles past it were put
// off on every frame and never drawn.
TEST(TerrainDrape, TheTileBudgetSparesDrawablesRebuiltEveryFrame) {
    EmulatorMap emulator(1536, 18, TerrainLoadMode::Performance);
    emulator.map.jumpTo(view(9.95, 15.0));
    EXPECT_GT(emulator.redWithin(std::chrono::seconds(30)), 0.99);
}

#endif // MLN_RENDER_BACKEND_OPENGL
