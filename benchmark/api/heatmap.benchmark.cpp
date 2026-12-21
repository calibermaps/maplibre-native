// Heatmap frame cost by heatmap-geometry-mode, on the same data, view and frame count for each.
//
// Run from the repository's root. Run each benchmark in a process of its own, in a new random order
// each round, so that no approach runs all of its rounds first, for example:
//
//   names=$(mbgl-benchmark-runner --benchmark_list_tests=true --benchmark_filter=Heatmap)
//   for round in 1 2 3 4 5; do
//     for name in $(echo "$names" | sed 's|/iterations.*||' | sort -R); do
//       mbgl-benchmark-runner --benchmark_filter="^$name/" --benchmark_format=json
//     done
//   done
//
// On macOS with Metal, a process that draws a few hundred of these maps in a row starts returning
// empty frames, so the library's own repetitions are not used.
//
// Each benchmark draws one scene `FrameCount` times after a warm-up and reports, besides the wall
// time per frame:
// - load_ms: the first frame, which parses the tiles and builds the buckets;
// - cpu_ms: the renderer's CPU time per frame (encoding and rendering);
// - gpu_ms: the GPU time per frame, where the backend reports it;
// - texture_MB and buffer_MB: GPU memory once the scene is drawn;
// - covered: the share of the frame the heatmap covers, to check that the scene drew.

#include <benchmark/benchmark.h>

#include <mln/gfx/headless_frontend.hpp>
#include <mln/gfx/rendering_stats.hpp>
#include <mln/map/map.hpp>
#include <mln/map/map_observer.hpp>
#include <mln/map/map_options.hpp>
#include <mln/map/bound_options.hpp>
#include <mln/storage/network_status.hpp>
#include <mln/storage/resource_options.hpp>
#include <mln/style/style.hpp>
#include <mln/util/compression.hpp>
#include <mln/util/image.hpp>
#include <mln/util/io.hpp>
#include <mln/util/run_loop.hpp>
#include <mln/renderer/buckets/heatmap_bucket.hpp>
#include <mln/renderer/layers/render_heatmap_layer.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

using namespace mln;

#if MLN_RENDER_BACKEND_METAL
namespace mln::mtl {
extern std::atomic<uint64_t> benchmarkGPUNanoseconds;
} // namespace mln::mtl
#endif

namespace {

constexpr Size FrameSize{1280, 800};
constexpr double PixelRatio = 1.0;
constexpr int WarmFrames = 10;
constexpr int FrameCount = 60;

const std::string CachePath{"benchmark/fixtures/api/cache.db"};

// How the heatmap draws its data.
enum class Approach {
    Point,    // heatmap-geometry-mode point: every vertex a point kernel
    Geometry, // heatmap-geometry-mode line for line data, polygon for polygon data
    // PROTOTYPES: polygon mode drawn with GL JS's blur as at its head (taps read in filtered pairs),
    // and with mln-rs's exact edges.
    GLJSLayers,
    Exact,
};

const char* approachName(const Approach approach) {
    switch (approach) {
        case Approach::Point:
            return "point";
        case Approach::Geometry:
            return "geometry";
        case Approach::GLJSLayers:
            return "gljs-layers";
        case Approach::Exact:
            return "exact";
    }
    return "";
}

// Selects the approach before a map is made.
void selectApproach(const Approach approach) {
    HeatmapBucket::exactPolygons = approach == Approach::Exact;
    RenderHeatmapLayer::pairedBlurTaps = approach == Approach::GLJSLayers;
}

struct View {
    std::string name;
    LatLng center;
    double zoom;
    double pitch;
};

struct Dataset {
    std::string name;
    // The source, as style JSON.
    std::function<std::string()> source;
    // The source layer, for vector tiles.
    std::string sourceLayer;
    // The mode that spreads this data: line or polygon.
    std::string mode;
    // heatmap-radius as a constant, and as an expression of feature data (empty when not measured).
    std::string radius;
    std::string radiusByFeature;
    std::string intensity;
    std::vector<View> views;
};

// A few huge, overlapping polygons: eight circles of 720 vertices each, 14 to 42 degrees across, with
// a radius property from 10 to 45 px.
std::string hugePolygons() {
    std::ostringstream json;
    json << R"({"type": "geojson", "data": {"type": "FeatureCollection", "features": [)";
    for (int i = 0; i < 8; ++i) {
        const double cx = -40.0 + 11.0 * i;
        const double cy = (i % 2 ? 8.0 : -8.0);
        const double r = 7.0 + 2.0 * i;
        json << (i ? "," : "") << R"({"type": "Feature", "properties": {"r": )" << 10 + 5 * i
             << R"(}, "geometry": {"type": "Polygon", "coordinates": [[)";
        for (int k = 0; k <= 720; ++k) {
            const double a = 2.0 * M_PI * (k % 720) / 720.0;
            json << (k ? "," : "") << "[" << cx + r * std::cos(a) << "," << cy + r * std::sin(a) << "]";
        }
        json << "]]}}";
    }
    json << "]}}";
    return json.str();
}

// The render benchmark's cached tiles of Manhattan, at zoom 15. The source asks for no tile outside
// them: the benchmark runs offline, where a tile that is not in the cache would never load.
std::string vectorTiles() {
    return R"({"type": "vector", "minzoom": 15, "maxzoom": 15, "bounds": [-74.0258, 40.7057, -73.9601, 40.7472], )"
           R"("tiles": ["mapbox://tiles/mapbox.mapbox-terrain-v2,mapbox.mapbox-streets-v7/{z}/{x}/{y}.vector.pbf"]})";
}

std::string storms() {
    return R"({"type": "geojson", "data": )" +
           util::decompress(util::read_file("benchmark/fixtures/heatmap/atlantic-storms.geojson.gz")) + "}";
}

std::vector<View> views(const LatLng center, const double low, const double high) {
    std::vector<View> result;
    for (const auto& [zoomName, zoom] : {std::pair{"low", low}, std::pair{"high", high}}) {
        for (const double pitch : {0.0, 60.0, 75.0}) {
            result.push_back(
                {std::string(zoomName) + "-pitch" + std::to_string(static_cast<int>(pitch)), center, zoom, pitch});
        }
    }
    return result;
}

const std::vector<Dataset>& datasets() {
    static const std::vector<Dataset> all = {
        // Many small polygons: OpenStreetMap buildings in Manhattan, as in the vector tiles of the
        // render benchmark. Like sargunv's San Francisco buildings for GL JS PR 9284: radius 9, or
        // from the building's height.
        {"buildings",
         vectorTiles,
         "building",
         "polygon",
         "9",
         R"(["interpolate", ["linear"], ["get", "height"], 0, 5, 100, 25])",
         "0.1",
         views(LatLng{40.7264, -73.9929}, 15.0, 16.5)},
        // A few huge, overlapping polygons.
        {"huge-polygons",
         hugePolygons,
         "",
         "polygon",
         "30",
         R"(["get", "r"])",
         "0.5",
         views(LatLng{0.0, -2.0}, 2.5, 5.0)},
        // Long, dense lines: the roads of the same tiles.
        {"roads", vectorTiles, "road", "line", "6", "", "0.2", views(LatLng{40.7264, -73.9929}, 15.0, 16.5)},
        // A mixed real-world set: NOAA's Atlantic storm landfalls, tracks and wind swaths, 2009 to
        // 2025, the data of GL JS's heatmap example and of sargunv's storm scenes: radius 15, or by
        // category.
        {"storms",
         storms,
         "",
         "polygon",
         "15",
         R"(["interpolate", ["linear"], ["get", "category"], 0, 7.5, 5, 30])",
         "0.06",
         views(LatLng{27.0, -72.0}, 3.0, 6.0)},
    };
    return all;
}

// A grayscale density ramp, so that frames can be compared as densities.
std::string styleJSON(const Dataset& dataset, const Approach approach, const bool byFeature) {
    const auto mode = approach == Approach::Point ? std::string("point") : dataset.mode;
    const auto& radius = byFeature ? dataset.radiusByFeature : dataset.radius;
    std::ostringstream json;
    json << R"({"version": 8, "sources": {"data": )" << dataset.source() << R"(}, "layers": [)"
         << R"({"id": "background", "type": "background", "paint": {"background-color": "white"}},)"
         << R"({"id": "heatmap", "type": "heatmap", "source": "data", )";
    if (!dataset.sourceLayer.empty()) {
        json << R"("source-layer": ")" << dataset.sourceLayer << R"(", )";
    }
    json
        << R"("layout": {"heatmap-geometry-mode": ")" << mode << R"("}, )"
        << R"("paint": {"heatmap-radius": )" << radius << R"(, "heatmap-intensity": )" << dataset.intensity
        << R"json(, "heatmap-color": ["interpolate", ["linear"], ["heatmap-density"], 0, "rgba(0, 0, 0, 0)", 1, "rgba(0, 0, 0, 1)"]}}]})json";
    return json.str();
}

double milliseconds(const std::chrono::steady_clock::duration duration) {
    return std::chrono::duration<double, std::milli>(duration).count();
}

// The GPU time of the frames drawn since the last call, in milliseconds, or NaN if the backend does
// not report it.
#if MLN_RENDER_BACKEND_METAL
std::function<double()> gpuTimer = [] {
    // Command buffers report their times once they complete, which follows the frame's wait.
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    return static_cast<double>(mtl::benchmarkGPUNanoseconds.exchange(0)) / 1e6;
};
#else
std::function<double()> gpuTimer;
#endif

void renderScene(::benchmark::State& state,
                 const Dataset& dataset,
                 const View& view,
                 const Approach approach,
                 const bool byFeature) {
    if (std::getenv("HEATMAP_BENCHMARK_VERBOSE")) {
        std::fprintf(stderr, "%s\n", state.name().c_str());
    }
    NetworkStatus::Set(NetworkStatus::Status::Offline);
    selectApproach(approach);

    util::RunLoop loop;
    HeadlessFrontend frontend{FrameSize, PixelRatio};
    Map map{frontend,
            MapObserver::nullObserver(),
            MapOptions().withMapMode(MapMode::Static).withSize(FrameSize).withPixelRatio(PixelRatio),
            ResourceOptions().withCachePath(CachePath).withApiKey("none")};
    map.setBounds(BoundOptions().withMaxPitch(view.pitch));
    map.getStyle().loadJSON(styleJSON(dataset, approach, byFeature));
    map.jumpTo(CameraOptions().withCenter(view.center).withZoom(view.zoom).withPitch(view.pitch));

    const auto loadStart = std::chrono::steady_clock::now();
    frontend.render(map);
    const double loadTime = milliseconds(std::chrono::steady_clock::now() - loadStart);

    PremultipliedImage image;
    for (int i = 0; i < WarmFrames; ++i) {
        image = frontend.render(map).image;
    }

    std::size_t covered = 0;
    for (std::size_t i = 0; i < image.bytes(); i += 4) {
        // The background is opaque white: a transparent frame did not draw.
        covered += image.data[i] < 255 && image.data[i + 3] == 255;
    }
    if (covered == 0) {
        state.SkipWithError("The scene drew nothing");
        return;
    }

    if (const char* directory = std::getenv("HEATMAP_BENCHMARK_IMAGES")) {
        auto name = state.name();
        std::replace(name.begin(), name.end(), '/', '_');
        util::write_file(std::string(directory) + "/" + name + ".png", encodePNG(image));
    }

    if (gpuTimer) {
        gpuTimer();
    }
    double cpuTime = 0;
    gfx::RenderingStats stats;
    for (auto _ : state) {
        stats = frontend.render(map).stats;
        cpuTime += (stats.encodingTime + stats.renderingTime) * 1000.0;
    }

    const auto frames = static_cast<double>(state.iterations());
    state.counters["load_ms"] = loadTime;
    state.counters["cpu_ms"] = cpuTime / frames;
    state.counters["gpu_ms"] = gpuTimer ? gpuTimer() / frames : NAN;
    state.counters["texture_MB"] = static_cast<double>(stats.memTextures) / 1048576.0;
    state.counters["buffer_MB"] = static_cast<double>(stats.memVertexBuffers + stats.memIndexBuffers) / 1048576.0;
    state.counters["covered"] = static_cast<double>(covered) / static_cast<double>(image.bytes() / 4);
}

// Registers one benchmark for each dataset, view, radius and approach that applies: the polygon
// approaches differ only on polygon data.
[[maybe_unused]] const bool registered = [] {
    for (const auto& dataset : datasets()) {
        for (const auto& view : dataset.views) {
            for (const bool byFeature : {false, true}) {
                if (byFeature && dataset.radiusByFeature.empty()) {
                    continue;
                }
                for (const auto approach :
                     {Approach::Point, Approach::Geometry, Approach::GLJSLayers, Approach::Exact}) {
                    if (dataset.mode != "polygon" &&
                        (approach == Approach::GLJSLayers || approach == Approach::Exact)) {
                        continue;
                    }
                    // Upstream's benchmark job leaves out names starting with API.
                    const auto name = "API_Heatmap/" + dataset.name + "/" + view.name + "/radius-" +
                                      (byFeature ? "by-feature" : "constant") + "/" + approachName(approach);
                    ::benchmark::RegisterBenchmark(name,
                                                   [&dataset, view, approach, byFeature](::benchmark::State& state) {
                                                       try {
                                                           renderScene(state, dataset, view, approach, byFeature);
                                                       } catch (const std::exception& error) {
                                                           state.SkipWithError(error.what());
                                                       }
                                                   })
                        ->Iterations(FrameCount)
                        ->Unit(::benchmark::kMillisecond)
                        ->UseRealTime();
                }
            }
        }
    }
    return true;
}();

} // namespace
