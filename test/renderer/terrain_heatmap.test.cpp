#include <mln/test/util.hpp>
#include <mln/test/stub_file_source.hpp>
#include <mln/test/map_adapter.hpp>

#include <mln/gfx/backend_scope.hpp>
#include <mln/gfx/headless_frontend.hpp>
#include <mln/map/camera.hpp>
#include <mln/map/map_options.hpp>
#include <mln/map/mode.hpp>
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

// Flat ground in white, with no other layer.
constexpr auto WhiteGroundStyle = R"STYLE({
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
  "terrain": {"source": "dem", "exaggeration": 1.0},
  "layers": [{"id": "background", "type": "background", "paint": {"background-color": "#ffffff"}}]
})STYLE";

Response seaLevelTile() {
    // Sea level in Terrain-RGB: (0 + 10000) / 0.1 = 100000 = 1 * 65536 + 134 * 256 + 160
    PremultipliedImage image({256, 256});
    for (uint32_t i = 0; i < image.size.area(); ++i) {
        uint8_t* px = image.data.get() + i * 4;
        px[0] = 1;
        px[1] = 134;
        px[2] = 160;
        px[3] = 255;
    }
    Response response;
    response.data = std::make_shared<std::string>(encodePNG(image));
    return response;
}

} // namespace

// A heatmap is drawn on the screen, not into the terrain's drapes, but its uniforms were set only in the frames
// that draw them: added over drapes that stand still it did not show, and a change of its opacity did not either.
TEST(TerrainHeatmap, ShowsWhileTheDrapesStandStill) {
    util::RunLoop loop;
    auto fileSource = std::make_shared<StubFileSource>();
    fileSource->tileResponse = [tile = seaLevelTile()](const Resource&) {
        return tile;
    };
    HeadlessFrontend frontend({256, 256}, 1);
    MapAdapter map(frontend,
                   MapObserver::nullObserver(),
                   fileSource,
                   MapOptions().withMapMode(MapMode::Continuous).withSize(frontend.getSize()));
    map.getStyle().loadJSON(WhiteGroundStyle);
    map.jumpTo(CameraOptions().withCenter(LatLng{46.0, 9.95}).withZoom(15.0).withPitch(50.0));

    const auto pump = [&](const std::chrono::milliseconds duration) {
        const auto end = std::chrono::steady_clock::now() + duration;
        while (std::chrono::steady_clock::now() < end) {
            loop.runOnce();
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
        }
    };
    // The share of the lower half of the view, all of it ground, that is red
    const auto redShare = [&] {
        gfx::BackendScope guard{*frontend.getBackend()};
        const PremultipliedImage image = frontend.readStillImage();
        const uint32_t half = image.size.width * (image.size.height / 2);
        std::size_t count = 0;
        for (uint32_t i = half; i < image.size.area(); ++i) {
            const uint8_t* px = image.data.get() + i * 4;
            count += px[0] > 200 && px[1] < 60 && px[2] < 60;
        }
        return static_cast<double>(count) / (image.size.area() - half);
    };

    pump(std::chrono::seconds(3));
    ASSERT_EQ(redShare(), 0.0);

    auto source = std::make_unique<style::GeoJSONSource>("heat");
    source->setGeoJSON(mapbox::geometry::geometry<double>{mapbox::geometry::point<double>{9.95, 46.0}});
    map.getStyle().addSource(std::move(source));
    auto heatmap = std::make_unique<style::HeatmapLayer>("heat", "heat");
    heatmap->setHeatmapRadius(600.0f);
    heatmap->setHeatmapIntensity(1000.0f);
    map.getStyle().addLayer(std::move(heatmap));
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    do {
        pump(std::chrono::milliseconds(200));
    } while (redShare() < 0.99 && std::chrono::steady_clock::now() < end);
    EXPECT_GT(redShare(), 0.99) << "the heatmap that was added";

    static_cast<style::HeatmapLayer*>(map.getStyle().getLayer("heat"))->setHeatmapOpacity(0.5f);
    pump(std::chrono::seconds(2));
    EXPECT_EQ(redShare(), 0.0) << "the heatmap at half opacity";
}
