#include <mln/test/util.hpp>
#include <mln/test/stub_file_source.hpp>
#include <mln/test/map_adapter.hpp>

#include <mln/gfx/backend_scope.hpp>
#include <mln/gfx/headless_frontend.hpp>
#include <mln/map/camera.hpp>
#include <mln/map/map_options.hpp>
#include <mln/map/mode.hpp>
#include <mln/renderer/renderer.hpp>
#include <mln/style/layers/heatmap_layer.hpp>
#include <mln/style/sources/geojson_source.hpp>
#include <mln/style/style.hpp>
#include <mln/util/image.hpp>
#include <mln/util/run_loop.hpp>

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>

using namespace mln;

namespace {

// Flat ground under one red layer. The background is white.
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
    "red": RED_SOURCE
  },
  "terrain": {"source": "dem", "exaggeration": 1.0},
  "layers": [
    {"id": "background", "type": "background", "paint": {"background-color": "#ffffff"}},
    RED_LAYER
  ]
})STYLE";

struct RedLayer {
    std::string source;
    std::string layer;
};

RedLayer nothingRed() {
    return {.source = R"({"type": "geojson", "data": {"type": "FeatureCollection", "features": []}})",
            .layer = R"({"id": "red", "type": "fill", "source": "red"})"};
}

/// A polygon in tiles no deeper than `maxZoom`
[[maybe_unused]] RedLayer redFill(int maxZoom) {
    return {.source = R"({"type": "geojson", "maxzoom": )" + std::to_string(maxZoom) +
                      R"(, "data": {"type": "Polygon",
                          "coordinates": [[[8, 45], [12, 45], [12, 47], [8, 47], [8, 45]]]}})",
            .layer = R"({"id": "red", "type": "fill", "source": "red",
                         "paint": {"fill-color": "#ff0000", "fill-antialias": false}})"};
}

RedLayer redImage() {
    return {.source = R"({"type": "image", "url": "http://example.com/red.png",
                          "coordinates": [[9.8, 46.1], [10.1, 46.1], [10.1, 45.9], [9.8, 45.9]]})",
            .layer = R"({"id": "red", "type": "raster", "source": "red", "paint": {"raster-fade-duration": 0}})"};
}

Response solidPNG(uint8_t r, uint8_t g, uint8_t b) {
    PremultipliedImage image({256, 256});
    for (uint32_t i = 0; i < 256 * 256; ++i) {
        uint8_t* px = image.data.get() + i * 4;
        px[0] = r;
        px[1] = g;
        px[2] = b;
        px[3] = 255;
    }
    Response res;
    res.data = std::make_shared<std::string>(encodePNG(image));
    return res;
}

struct RedMap {
    RedMap(uint32_t viewSize, const RedLayer& red, TerrainLoadMode mode)
        : frontend({viewSize, viewSize}, 1),
          map(frontend,
              MapObserver::nullObserver(),
              fileSource,
              MapOptions().withMapMode(MapMode::Continuous).withSize(frontend.getSize())) {
        // Sea level in Terrain-RGB: (0 + 10000) / 0.1 = 100000 = 1 * 65536 + 134 * 256 + 160
        fileSource->tileResponse = [sea = solidPNG(1, 134, 160)](const Resource&) {
            return sea;
        };
        fileSource->imageResponse = [image = solidPNG(255, 0, 0)](const Resource&) {
            return image;
        };
        map.setTerrainLoadMode(mode);
        std::string style = redStyle;
        const auto fill = [&](const std::string& placeholder, const std::string& value) {
            style.replace(style.find(placeholder), placeholder.size(), value);
        };
        fill("RED_SOURCE", red.source);
        fill("RED_LAYER", red.layer);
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
    double redShare() {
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
        while (redShare() < 0.99 && std::chrono::steady_clock::now() < end) {
            pump(std::chrono::milliseconds(100));
        }
        return redShare();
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

// About three tiles of zoom 15 to the side, inside the same tile of zoom 10
void expectRedAfterAPan(RedMap& red) {
    red.map.jumpTo(view(9.95, 15.0));
    ASSERT_GT(red.redWithin(std::chrono::seconds(30)), 0.99) << "the first view";
    red.map.jumpTo(view(9.98, 15.0));
    EXPECT_GT(red.redWithin(std::chrono::seconds(5)), 0.99) << "after the pan";
}

} // namespace

// A pan brings new drape targets under the same image, so the draped content is unchanged and its tweakers
// were skipped. An image source's drawables are rebuilt on every frame, though, and the new ones had no
// uniforms yet: the new targets baked empty, and kept it.
TEST(TerrainDrape, APanBakesAnImageSource) {
    RedMap red(256, redImage(), TerrainLoadMode::Quality);
    expectRedAfterAPan(red);
}

// A heatmap is drawn on the screen, not into the drapes, but its uniforms were set only in the frames that
// bake them: added over drapes that stand still it did not show, and a change of its opacity did not either.
TEST(TerrainDrape, AHeatmapShowsWhileTheDrapesStandStill) {
    RedMap red(256, nothingRed(), TerrainLoadMode::Quality);
    red.map.jumpTo(view(9.95, 15.0));
    red.pump(std::chrono::seconds(3));
    ASSERT_EQ(red.redShare(), 0.0);

    auto source = std::make_unique<style::GeoJSONSource>("heat");
    source->setGeoJSON(mapbox::geometry::geometry<double>{mapbox::geometry::point<double>{9.95, 46.0}});
    red.map.getStyle().addSource(std::move(source));
    auto layer = std::make_unique<style::HeatmapLayer>("heat", "heat");
    layer->setHeatmapRadius(600.0f);
    layer->setHeatmapIntensity(1000.0f);
    red.map.getStyle().addLayer(std::move(layer));
    EXPECT_GT(red.redWithin(std::chrono::seconds(10)), 0.99) << "the heatmap that was added";

    static_cast<style::HeatmapLayer*>(red.map.getStyle().getLayer("heat"))->setHeatmapOpacity(0.5f);
    red.pump(std::chrono::seconds(2));
    EXPECT_EQ(red.redShare(), 0.0) << "the heatmap at half opacity";
}

// On the Android emulator the renderer throws every layer's drawables away and builds them again on every
// frame. OpenGL only.
#if MLN_RENDER_BACKEND_OPENGL

// As above, for every layer: here one tile of zoom 10 covers all the drape targets of the view.
TEST(TerrainDrape, APanBakesDrawablesRebuiltWithTheSameContent) {
    RedMap red(256, redFill(10), TerrainLoadMode::Quality);
    red.frontend.getRenderer()->enableAndroidEmulatorGoldfishMitigation(true);
    expectRedAfterAPan(red);
}

// The load mode's budget of new tiles a frame counts every tile as new here, so the tiles past it were put
// off on every frame and never drawn.
TEST(TerrainDrape, TheTileBudgetSparesDrawablesRebuiltEveryFrame) {
    RedMap red(1536, redFill(18), TerrainLoadMode::Performance);
    red.frontend.getRenderer()->enableAndroidEmulatorGoldfishMitigation(true);
    red.map.jumpTo(view(9.95, 15.0));
    EXPECT_GT(red.redWithin(std::chrono::seconds(30)), 0.99);
}

#endif // MLN_RENDER_BACKEND_OPENGL
