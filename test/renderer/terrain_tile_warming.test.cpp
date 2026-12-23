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
#include <mln/util/run_loop.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <numbers>
#include <numeric>
#include <optional>
#include <iterator>
#include <set>
#include <sstream>
#include <unistd.h>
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
    /// With a directory, tiles are the files <directory>/<path of the URL>; a missing file is an empty tile
    std::string tileDirectory;
    /// Bytes per second of one request on the wire, on top of `latency`; 0 = no limit
    double bytesPerSecond = 0;
    size_t viewBytes = 0;
    size_t aheadBytes = 0;
    /// Requests answered as an empty tile because the directory has no such file
    size_t missingFiles = 0;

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
                (pending.ahead ? aheadBytes : viewBytes) += data->size();
            } else {
                response.noContent = true;
                if (!tileDirectory.empty() && !has(pending.resource.url, empty)) ++missingFiles;
            }
            response.expires = util::now() + std::chrono::hours(1);
            pending.callback(response);
        }

        for (auto& queue : waiting) {
            while (onWire.size() < slots && !queue.empty()) {
                Pending pending = std::move(queue.front());
                queue.pop_front();
                if (!live.contains(pending.id)) continue;
                const std::string* data = payload(pending.resource.url);
                const double transfer = bytesPerSecond > 0 && data ? static_cast<double>(data->size()) / bytesPerSecond
                                                                   : 0.0;
                pending.finish = has(pending.resource.url, stalled)
                                     ? std::numeric_limits<double>::infinity()
                                     : now + (pending.ahead && aheadLatency >= 0 ? aheadLatency : latency) + transfer;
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
        viewBytes = aheadBytes = missingFiles = 0;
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

    // The bytes of a tile, or null for a tile that does not exist
    const std::string* payload(const std::string& url) {
        if (tileDirectory.empty()) return url.find("/dem/") != std::string::npos ? &demTile : &imageTile;
        const auto found = files.find(url);
        if (found != files.end()) return found->second ? &*found->second : nullptr;
        const auto path = url.find('/', url.find("//") + 2);
        std::ifstream in(tileDirectory + url.substr(path), std::ios::binary);
        std::optional<std::string> content;
        if (in) content = std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        const auto& stored = files.emplace(url, std::move(content)).first->second;
        return stored ? &*stored : nullptr;
    }

    std::map<std::string, std::optional<std::string>> files;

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
const char* benchStyle = R"STYLE({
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

// Terrarium elevation and image tiles from a directory (WARM_BENCH "tiles=<directory>", made by
// scripts/terrain-fetch-ahead-bench/prepare_tiles.py)
const char* realTilesStyle = R"STYLE({
  "version": 8,
  "sources": {
    "dem": {
      "type": "raster-dem",
      "tiles": ["http://example.com/dem/{z}/{x}/{y}.png"],
      "encoding": "terrarium",
      "maxzoom": 15,
      "tileSize": 256
    },
    "image": {
      "type": "raster",
      "tiles": ["http://example.com/image/{z}/{x}/{y}.png"],
      "maxzoom": 15,
      "tileSize": 256
    }
  },
  "terrain": {"source": "dem", "exaggeration": 1.0},
  "layers": [{"id": "image", "type": "raster", "source": "image"}]
})STYLE";

// How long each frame took the renderer, from the observer's two frame callbacks
class FrameTimer : public MapObserver {
public:
    void onWillStartRenderingFrame() override { began = monotonicSeconds(); }
    void onDidFinishRenderingFrame(const RenderFrameStatus&) override {
        if (recording) millis.push_back((monotonicSeconds() - began) * 1000.0);
    }
    bool recording = false;
    std::vector<double> millis;

private:
    double began = 0;
};

// Resident memory of this process now; 0 where /proc is missing
size_t residentBytes() {
    std::ifstream in("/proc/self/statm");
    size_t size = 0, resident = 0;
    if (!(in >> size >> resident)) return 0;
    return resident * static_cast<size_t>(sysconf(_SC_PAGESIZE));
}

struct Camera {
    double north = 0; // metres from the start
    double east = 0;
    double zoom = 15.6;
    double bearing = 0;
};

// Screen points per second to metres per second at the start
double metresPerPoint(double latitude, double zoom) {
    return 40075016.686 * std::cos(latitude * std::numbers::pi / 180.0) / (512.0 * std::pow(2.0, zoom));
}

struct Journey {
    double seconds;
    std::function<Camera(double)> at;
};

Journey journeyNamed(const std::string& name, double speed /* metres per second */, double turnRate) {
    if (name == "pan") {
        return {6.0, [=](double t) { return Camera{.north = speed * t}; }};
    }
    if (name == "turn") {
        return {6.0, [=](double t) { return Camera{.bearing = turnRate * t}; }};
    }
    if (name == "zoom") {
        return {3.0, [=](double t) { return Camera{.zoom = 15.0 + 0.4 * t}; }};
    }
    if (name == "wander") {
        // North, then east while turning, a pause, then back the way it came
        return {8.5, [=](double t) {
                    Camera camera;
                    camera.north = speed * std::min(t, 2.5);
                    if (t > 2.5) {
                        const double leg = std::min(t, 5.0) - 2.5;
                        camera.east = speed * leg;
                        camera.bearing = 0.75 * turnRate * leg;
                    }
                    if (t > 6.0) camera.east -= speed * (t - 6.0);
                    return camera;
                }};
    }
    throw std::runtime_error("unknown journey " + name);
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

// A continuous map with terrain at a tilt of 60 degrees over a LinkFileSource, moved by the test
// in real time: the camera's motion is measured against the clock.
class WarmingTest {
public:
    explicit WarmingTest(const char* style = benchStyle)
        : map(frontend,
              MapObserver::nullObserver(),
              fileSource,
              MapOptions().withMapMode(MapMode::Continuous).withSize(frontend.getSize())) {
        map.setTerrainLoadMode(TerrainLoadMode::Balanced);
        map.getStyle().loadJSON(style);
        map.setBounds(BoundOptions().withMaxPitch(85.0));
    }

    ~WarmingTest() {
        tileWarmingOptions() = savedOptions;
        tileWarmingStats() = TileWarmingStats{};
    }

    void jumpTo(const Camera& camera) {
        const double latitude = testStart.latitude() + camera.north / 111320.0;
        const double longitude = testStart.longitude() +
                                 camera.east / (111320.0 * std::cos(testStart.latitude() * std::numbers::pi / 180.0));
        map.jumpTo(CameraOptions()
                       .withCenter(LatLng{latitude, longitude})
                       .withZoom(camera.zoom)
                       .withBearing(camera.bearing)
                       .withPitch(pitch));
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
        jumpTo(Camera{});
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
        tileWarmingStats() = TileWarmingStats{.enabled = true};
    }

    /// A pan north at 150 screen points per second, the pace of a slow drag
    void pan(double seconds, const std::function<void(double)>& during = {}) {
        const double speed = 150.0 * metresPerPoint(testStart.latitude(), 15.6);
        const double began = monotonicSeconds();
        double t = 0;
        while (t < seconds) {
            jumpTo(Camera{.north = travelled + speed * t});
            turnLoop();
            if (during) during(t);
            t = monotonicSeconds() - began;
        }
        travelled += speed * seconds;
    }

    /// Of every camera the test makes
    double pitch = 60.0;

    util::RunLoop loop;
    std::shared_ptr<LinkFileSource> fileSource = std::make_shared<LinkFileSource>();
    HeadlessFrontend frontend{Size{393, 852}, 1};
    MapAdapter map;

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

std::map<std::string, std::string> parseSpec(const char* spec) {
    std::map<std::string, std::string> out;
    std::stringstream list(spec);
    std::string item;
    while (std::getline(list, item, ';')) {
        const auto equals = item.find('=');
        if (equals != std::string::npos) out[item.substr(0, equals)] = item.substr(equals + 1);
    }
    return out;
}

} // namespace

// Not a test of behaviour: a measurement, run by hand with WARM_BENCH set, e.g.
// WARM_BENCH="journey=pan;pitch=60;latency=0.5;warming=1;lookahead=1;inflight=4;handover=2"
// The tiles are flat unless "tiles=<directory>" names real ones (prepare_tiles.py), which also
// takes "rate=<bytes per second of one request>", "size=<width>x<height>", "start=<lat>,<lon>",
// "zoom=<zoom of the view>" and "seconds=<length of the move>".
// "frames=<directory>" saves a picture every "frameEvery" seconds (default 0.1) of the move.
// scripts/terrain-fetch-ahead-bench/run_bench.py runs it in pairs.
TEST(TerrainTileWarming, Bench) {
    const char* specText = std::getenv("WARM_BENCH");
    if (!specText) GTEST_SKIP() << "set WARM_BENCH to run";
    const auto spec = parseSpec(specText);
    const auto number = [&](const char* key, double fallback) {
        const auto it = spec.find(key);
        return it == spec.end() ? fallback : std::atof(it->second.c_str());
    };
    const std::string journeyName = spec.contains("journey") ? spec.at("journey") : "pan";
    const double pitch = number("pitch", 60);
    const double latency = number("latency", 0.5);
    const double pointsPerSecond = number("speed", 150);
    const double turnRate = number("turn", 20);
    const std::string tileDirectory = spec.contains("tiles") ? spec.at("tiles") : "";
    const std::string framesDirectory = spec.contains("frames") ? spec.at("frames") : "";
    const double frameEvery = number("frameEvery", 0.1);
    const double baseZoom = number("zoom", 15.6);
    LatLng start{38.15224, -120.83795};
    if (spec.contains("start")) {
        double latitude = 0, longitude = 0;
        if (std::sscanf(spec.at("start").c_str(), "%lf,%lf", &latitude, &longitude) == 2) {
            start = LatLng{latitude, longitude};
        }
    }
    Size size{393, 852};
    if (spec.contains("size")) {
        unsigned width = 0, height = 0;
        if (std::sscanf(spec.at("size").c_str(), "%ux%u", &width, &height) == 2) size = Size{width, height};
    }

    const bool fetchAhead = number("warming", 0) != 0;
    TileWarmingOptions& options = tileWarmingOptions();
    options.lookAheadSeconds = number("lookahead", 0.0);
    options.maxInFlight = static_cast<size_t>(number("inflight", 12));
    options.handOverSeconds = number("handover", 2.0);
    options.maxPitchDegrees = number("maxpitch", 90);
    options.holdBackLeaving = number("holdback", 0) != 0;

    util::RunLoop loop;
    auto fileSource = std::make_shared<LinkFileSource>();
    fileSource->tileDirectory = tileDirectory;
    fileSource->bytesPerSecond = number("rate", 0);
    HeadlessFrontend frontend(size, 1);
    FrameTimer frameTimer;
    MapAdapter map(
        frontend, frameTimer, fileSource, MapOptions().withMapMode(MapMode::Continuous).withSize(frontend.getSize()));
    const std::string loadMode = spec.contains("mode") ? spec.at("mode") : "balanced";
    map.setTerrainLoadMode(loadMode == "quality"       ? TerrainLoadMode::Quality
                           : loadMode == "performance" ? TerrainLoadMode::Performance
                                                       : TerrainLoadMode::Balanced);
    // The camera's center stays on the ground it looks at, as it does in an app; at sea level it would be inside the
    // mountains
    map.setCenterClampedToGround(true);
    map.setTerrainFetchAhead(fetchAhead);
    map.getStyle().loadJSON(spec.contains("vector") ? vectorStyle
                            : tileDirectory.empty() ? benchStyle
                                                    : realTilesStyle);
    map.setBounds(BoundOptions().withMaxPitch(85.0));
    if (spec.contains("vector")) fileSource->empty = "/lines";

    Journey journey = journeyNamed(journeyName, pointsPerSecond * metresPerPoint(start.latitude(), baseZoom), turnRate);
    journey.seconds = number("seconds", journey.seconds);
    const auto jumpTo = [&](const Camera& camera) {
        const double latitude = start.latitude() + camera.north / 111320.0;
        const double longitude = start.longitude() +
                                 camera.east / (111320.0 * std::cos(start.latitude() * std::numbers::pi / 180.0));
        map.jumpTo(CameraOptions()
                       .withCenter(LatLng{latitude, longitude})
                       .withZoom(camera.zoom + baseZoom - 15.6)
                       .withBearing(camera.bearing)
                       .withPitch(pitch));
    };
    const auto stillImage = [&] {
        gfx::BackendScope guard{*frontend.getBackend()};
        return encodePNG(frontend.readStillImage());
    };
    size_t turns = 0;
    const auto turnLoop = [&] {
        fileSource->pump();
        loop.runOnce();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        ++turns;
    };
    const auto settle = [&](double quietFor, double atMost) {
        const double began = monotonicSeconds();
        double quietSince = -1;
        while (monotonicSeconds() - began < atMost) {
            turnLoop();
            const double now = monotonicSeconds();
            if (!fileSource->quiet()) {
                quietSince = -1;
            } else if (quietSince < 0) {
                quietSince = now;
            } else if (now - quietSince >= quietFor) {
                return;
            }
        }
    };

    // The start view, loaded over a fast link so that every run begins from the same state
    jumpTo(journey.at(0));
    settle(1.0, 60.0);
    fileSource->latency = latency;
    fileSource->resetCounts();
    turns = 0;
    TileWarmingStats& engine = tileWarmingStats();
    engine = TileWarmingStats{.enabled = true};

    const size_t residentBefore = residentBytes();
    size_t residentPeak = residentBefore;
    double nextSample = 0, nextFrame = 0;
    size_t picture = 0;
    frameTimer.millis.clear();
    frameTimer.recording = framesDirectory.empty(); // the readback of a picture would be counted as frame time
    const double began = monotonicSeconds();
    double t = 0;
    while (t < journey.seconds) {
        jumpTo(journey.at(t));
        turnLoop();
        if (t >= nextSample) {
            residentPeak = std::max(residentPeak, residentBytes());
            nextSample = t + 0.1;
        }
        if (!framesDirectory.empty() && t >= nextFrame) {
            char name[64];
            std::snprintf(name, sizeof name, "/frame-%04zu-t%05.2f.png", picture++, t);
            std::ofstream(framesDirectory + name, std::ios::binary) << stillImage();
            nextFrame = t + frameEvery;
        }
        t = monotonicSeconds() - began;
    }
    const size_t journeyFrames = frameTimer.millis.size();
    const size_t journeyTurns = turns;
    // What was missing while the camera moved, before the tiles it left behind arrived
    const double motionMissImage = engine.missingTileSeconds[0];
    const double motionMissDem = engine.missingTileSeconds[1];
    jumpTo(journey.at(journey.seconds));
    settle(0.5, 30.0);
    const double ended = monotonicSeconds();
    if (!framesDirectory.empty()) std::ofstream(framesDirectory + "/settled.png", std::ios::binary) << stillImage();
    const size_t residentAfter = residentBytes();
    residentPeak = std::max(residentPeak, residentAfter);
    frameTimer.recording = false;
    // Over the whole run, the move and the settling after it: work that a slow link puts off to
    // after the move counts too
    const double renderSeconds = std::accumulate(frameTimer.millis.begin(), frameTimer.millis.end(), 0.0) / 1000.0;
    frameTimer.millis.resize(journeyFrames);
    std::sort(frameTimer.millis.begin(), frameTimer.millis.end());
    const auto frameAt = [&](double fraction) {
        return frameTimer.millis.empty()
                   ? 0.0
                   : frameTimer.millis[static_cast<size_t>(fraction * (frameTimer.millis.size() - 1))];
    };
    const double frameMean = frameTimer.millis.empty()
                                 ? 0.0
                                 : std::accumulate(frameTimer.millis.begin(), frameTimer.millis.end(), 0.0) /
                                       static_cast<double>(frameTimer.millis.size());

    size_t viewTiles = 0, instant = 0, abandoned = 0, aheadFetched = 0, aheadUsed = 0, bothFetched = 0;
    double tileSeconds = 0, finestSeconds = 0;
    std::vector<double> waits;
    for (const auto& [url, stats] : fileSource->tiles) {
        if (stats.aheadFetched) {
            ++aheadFetched;
            if (stats.aheadUsed) ++aheadUsed;
            if (stats.viewFetched) ++bothFetched;
        }
        // A tile only looked up in the cache was never one the view waited on (an ancestor
        // tried as a stand-in)
        if (stats.firstAsked < 0 || !stats.wanted) continue;
        ++viewTiles;
        double waited;
        if (stats.ready >= 0) {
            waited = stats.ready - stats.firstAsked;
            waits.push_back(waited);
            if (waited < 0.1) ++instant;
        } else {
            ++abandoned;
            waited = (stats.gaveUp >= 0 ? stats.gaveUp : ended) - stats.firstAsked;
        }
        tileSeconds += waited;
        if (url.find("/17-") != std::string::npos || url.find("/15/") != std::string::npos) finestSeconds += waited;
    }
    std::sort(waits.begin(), waits.end());
    const double mean = waits.empty() ? 0 : std::accumulate(waits.begin(), waits.end(), 0.0) / waits.size();
    const double p90 = waits.empty() ? 0 : waits[static_cast<size_t>(0.9 * (waits.size() - 1))];

    std::printf(
        "WARMBENCH journey=%s pitch=%.0f latency=%.2f speed=%.0f turn=%.0f warming=%d lookahead=%.2f inflight=%zu "
        "handover=%.1f holdback=%d | missImage=%.1f missImageNear=%.1f missDem=%.1f missDemNear=%.1f | viewTiles=%zu "
        "instant=%zu tileSeconds=%.1f finestSeconds=%.1f meanWait=%.2f "
        "p90Wait=%.2f abandoned=%zu | viewRequests=%zu aheadRequests=%zu aheadFetched=%zu aheadUsed=%zu "
        "fetchedTwice=%zu aheadCanceledOnWire=%zu aheadCanceledWaiting=%zu viewCanceledOnWire=%zu | "
        "loopTurnsPerSecond=%.0f | frames=%zu frameMeanMs=%.2f frameP50Ms=%.2f frameP95Ms=%.2f frameMaxMs=%.2f | "
        "motionMissImage=%.1f motionMissDem=%.1f | emptyTiles=%zu viewMB=%.2f aheadMB=%.2f | residentStartMB=%.1f "
        "residentPeakMB=%.1f residentEndMB=%.1f | renderSeconds=%.2f\n",
        journeyName.c_str(),
        pitch,
        latency,
        pointsPerSecond,
        turnRate,
        fetchAhead ? 1 : 0,
        options.lookAheadSeconds,
        options.maxInFlight,
        options.handOverSeconds,
        options.holdBackLeaving ? 1 : 0,
        engine.missingTileSeconds[0],
        engine.missingNearTileSeconds[0],
        engine.missingTileSeconds[1],
        engine.missingNearTileSeconds[1],
        viewTiles,
        instant,
        tileSeconds,
        finestSeconds,
        mean,
        p90,
        abandoned,
        fileSource->viewStarted,
        fileSource->aheadStarted,
        aheadFetched,
        aheadUsed,
        bothFetched,
        fileSource->aheadCanceledOnWire,
        fileSource->aheadCanceledWaiting,
        fileSource->viewCanceledOnWire,
        journeyTurns / journey.seconds,
        frameTimer.millis.size(),
        frameMean,
        frameAt(0.5),
        frameAt(0.95),
        frameAt(1.0),
        motionMissImage,
        motionMissDem,
        fileSource->missingFiles,
        static_cast<double>(fileSource->viewBytes) / 1e6,
        static_cast<double>(fileSource->aheadBytes) / 1e6,
        static_cast<double>(residentBefore) / 1e6,
        static_cast<double>(residentPeak) / 1e6,
        static_cast<double>(residentAfter) / 1e6,
        renderSeconds);
    std::fflush(stdout);
}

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
    EXPECT_GT(tileWarmingStats().aheadUsed, 0u);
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

TEST(TerrainTileWarming, AsksForNothingOutsideASourcesBounds) {
    // Both sources end at the meridian the camera pans along: its east half has no tiles
    const double edge = testStart.longitude();
    std::string style = benchStyle;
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

// With the camera still, nothing else draws a frame: the wait has to end all the same.
// The cover of the camera's predicted view takes from the view's own cover what is not the camera's
// (the tile cap and where it is measured from, the zoom the adaptive rule starts from): these two
// tests fail when the predicted cover keeps the present camera's.
TEST(TerrainTileWarming, AsksAtTheDetailTheCameraIsZoomingTo) {
    WarmingTest test;
    test.map.setTileLodMode(TileLodMode::Adaptive);
    test.map.setTerrainFetchAhead(true);
    test.loadStart();
    test.jumpTo(Camera{.zoom = 14.0});
    test.runFor(2.0);
    test.fileSource->resetCounts();
    test.fileSource->latency = 0.1;

    // Zooming in at half a level a second: the view's tiles get one level deeper at zoom 14.5, and
    // those of the view the camera is heading for 0.6 s before that.
    int deepestView = 0;
    int deepestAhead = 0;
    bool aheadFirst = false;
    const double began = monotonicSeconds();
    for (double t = 0; t < 2.0; t = monotonicSeconds() - began) {
        test.jumpTo(Camera{.zoom = 14.0 + 0.5 * t});
        test.turnLoop();
        for (const auto& [url, stats] : test.fileSource->tiles) {
            if (const auto tile = tileOfURL(url, "image")) deepestView = std::max(deepestView, (*tile)[0]);
        }
        for (const auto& url : test.fileSource->aheadURLs) {
            if (const auto tile = tileOfURL(url, "image")) deepestAhead = std::max(deepestAhead, (*tile)[0]);
        }
        if (deepestView > 0 && deepestAhead > deepestView) aheadFirst = true;
    }
    EXPECT_GT(deepestAhead, 0);
    EXPECT_TRUE(aheadFirst) << "deepest asked for by the view " << deepestView << ", ahead " << deepestAhead;
}

TEST(TerrainTileWarming, KeepsTheCapAroundWhereTheCameraIsHeading) {
    WarmingTest test;
    // The smallest cap on the tiles of a source, over a view that needs more than it
    test.map.setTerrainLoadMode(TerrainLoadMode::Performance);
    test.pitch = 80.0;
    test.map.setTerrainFetchAhead(true);
    test.loadStart();
    test.fileSource->latency = 0.1;
    test.pan(2.5);

    // North edge of a tile, in web mercator: smaller is further north
    const auto north = [](const std::array<int, 3>& tile) {
        return static_cast<double>(tile[2]) / static_cast<double>(1u << tile[0]);
    };
    double viewNorth = 1.0;
    double aheadNorth = 1.0;
    for (const auto& [url, stats] : test.fileSource->tiles) {
        if (const auto tile = tileOfURL(url, "image")) viewNorth = std::min(viewNorth, north(*tile));
    }
    for (const auto& url : test.fileSource->aheadURLs) {
        if (const auto tile = tileOfURL(url, "image")) aheadNorth = std::min(aheadNorth, north(*tile));
    }
    // Some of what is fetched ahead lies beyond the furthest the view has asked for
    EXPECT_LT(aheadNorth, viewNorth);
}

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
    ASSERT_EQ(0u, tileWarmingStats().aheadWaitedOut);
    tileWarmingOptions().handOverSeconds = 0.5;
    test.runFor(1.0);
    EXPECT_GT(tileWarmingStats().aheadWaitedOut, 0u);
}

// A tile that comes into view while its request ahead is on the wire waits for that request
// rather than ask again, but not for ever.
TEST(TerrainTileWarming, ViewTileWaitsForItsRequestAheadThenAsksForItself) {
    // Tiles asked for ahead that the view has come to, and those of them the view then asked
    // the network for itself
    const auto count = [](const LinkFileSource& source) {
        std::pair<size_t, size_t> inViewAndAskedAgain{0, 0};
        for (const auto& url : source.aheadURLs) {
            const auto it = source.tiles.find(url);
            if (it == source.tiles.end() || it->second.firstAsked < 0) continue;
            ++inViewAndAskedAgain.first;
            if (it->second.wanted) ++inViewAndAskedAgain.second;
        }
        return inViewAndAskedAgain;
    };
    {
        WarmingTest test;
        tileWarmingOptions().handOverSeconds = 30.0;
        test.map.setTerrainFetchAhead(true);
        test.loadStart();
        // Requests ahead that stay on the wire for the length of the test
        test.fileSource->aheadLatency = 60.0;
        test.pan(3.0);
        const auto [inView, askedAgain] = count(*test.fileSource);
        EXPECT_GT(inView, 0u);
        EXPECT_EQ(0u, askedAgain);
        EXPECT_EQ(0u, tileWarmingStats().aheadWaitedOut);
    }
    {
        WarmingTest test;
        tileWarmingOptions().handOverSeconds = 0.3;
        test.map.setTerrainFetchAhead(true);
        test.loadStart();
        test.fileSource->aheadLatency = 60.0;
        test.pan(3.0);
        test.runFor(0.5);
        const auto [inView, askedAgain] = count(*test.fileSource);
        EXPECT_GT(inView, 0u);
        EXPECT_GT(askedAgain, 0u);
        EXPECT_GT(tileWarmingStats().aheadWaitedOut, 0u);
        EXPECT_GT(test.fileSource->aheadCanceledOnWire, 0u);
    }
}
