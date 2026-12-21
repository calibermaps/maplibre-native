#include <mln/renderer/buckets/heatmap_bucket.hpp>
#include <mln/renderer/bucket_parameters.hpp>
#include <mln/layout/clip_lines.hpp>
#include <mln/style/layers/heatmap_layer_impl.hpp>
#include <mln/renderer/layers/render_heatmap_layer.hpp>
#include <mln/util/constants.hpp>
#include <mln/util/math.hpp>

#include <mapbox/earcut.hpp>

#include <algorithm>
#include <cstdlib>
#include <cmath>
#include <limits>

namespace mapbox {
namespace util {

template <>
struct nth<0, mln::GeometryCoordinate> {
    static int64_t get(const mln::GeometryCoordinate& t) { return t.x; };
};

template <>
struct nth<1, mln::GeometryCoordinate> {
    static int64_t get(const mln::GeometryCoordinate& t) { return t.y; };
};

} // namespace util
} // namespace mapbox

namespace mln {

using namespace style;

namespace {

// Layers share a bucket only if their layout is the same, so the first one's mode is every one's.
HeatmapGeometryModeType evaluateGeometryMode(const BucketParameters& parameters,
                                             const std::vector<Immutable<style::LayerProperties>>& layers) {
    assert(!layers.empty());
    PropertyEvaluationParameters evaluationParameters(parameters.tileID.overscaledZ);
    evaluationParameters.globalState = parameters.globalState;
    const auto& layout = staticImmutableCast<HeatmapLayerProperties>(layers.front())->layerImpl().layout;
    return layout.evaluate(evaluationParameters).get<HeatmapGeometryMode>();
}

// Returns the ring ending at its first point, so that drawn as a line it goes all the way round.
GeometryCoordinates closeRing(const GeometryCoordinates& ring) {
    GeometryCoordinates closed = ring;
    if (closed.size() >= 2 && closed.front() != closed.back()) {
        closed.push_back(closed.front());
    }
    return closed;
}

// Returns the part of a closed ring between `start` and `end` on one axis, closed again, as GL JS's
// clipGeometry clips polygons.
GeometryCoordinates clipRingOnAxis(const GeometryCoordinates& ring,
                                   const int16_t start,
                                   const int16_t end,
                                   const bool xAxis) {
    GeometryCoordinates clipped;
    if (ring.empty()) {
        return clipped;
    }

    const auto position = [&](const GeometryCoordinate& p) {
        return xAxis ? p.x : p.y;
    };
    const auto intersection = [&](const GeometryCoordinate& a, const GeometryCoordinate& b, const int16_t edge) {
        const double t = static_cast<double>(edge - position(a)) / (position(b) - position(a));
        if (xAxis) {
            return GeometryCoordinate{edge, static_cast<int16_t>(std::round(a.y + (b.y - a.y) * t))};
        }
        return GeometryCoordinate{static_cast<int16_t>(std::round(a.x + (b.x - a.x) * t)), edge};
    };

    for (std::size_t i = 0; i + 1 < ring.size(); ++i) {
        const auto& a = ring[i];
        const auto& b = ring[i + 1];
        const auto pa = position(a);
        const auto pb = position(b);

        if (pa < start) {
            if (pb >= start) {
                clipped.push_back(intersection(a, b, start));
            }
        } else if (pa > end) {
            if (pb <= end) {
                clipped.push_back(intersection(a, b, end));
            }
        } else {
            clipped.push_back(a);
        }
        if (pb < start && pa >= start) {
            clipped.push_back(intersection(a, b, start));
        }
        if (pb > end && pa <= end) {
            clipped.push_back(intersection(a, b, end));
        }
    }

    const auto last = position(ring.back());
    if (last >= start && last <= end) {
        clipped.push_back(ring.back());
    }
    if (!clipped.empty() && clipped.front() != clipped.back()) {
        clipped.push_back(clipped.front());
    }
    return clipped;
}

// Returns the part of a ring inside the tile, as a closed ring, so that each tile draws only its own
// part of a polygon and no part is drawn twice.
GeometryCoordinates clipRingToTile(const GeometryCoordinates& ring) {
    return clipRingOnAxis(clipRingOnAxis(closeRing(ring), 0, util::EXTENT, true), 0, util::EXTENT, false);
}

} // namespace

HeatmapBucket::HeatmapBucket(const BucketParameters& parameters,
                             const std::vector<Immutable<style::LayerProperties>>& layers)
    : mode(parameters.mode),
      geometryMode(evaluateGeometryMode(parameters, layers)),
      buildsEdges(exactPolygons.load() && geometryMode == HeatmapGeometryModeType::Polygon) {
    for (const auto& layer : layers) {
        paintPropertyBinders.emplace(
            std::piecewise_construct,
            std::forward_as_tuple(layer->baseImpl->id),
            std::forward_as_tuple(getEvaluated<HeatmapLayerProperties>(layer), parameters.tileID.overscaledZ));
        linePaintPropertyBinders.emplace(
            std::piecewise_construct,
            std::forward_as_tuple(layer->baseImpl->id),
            std::forward_as_tuple(getEvaluated<HeatmapLayerProperties>(layer), parameters.tileID.overscaledZ));
        fillPaintPropertyBinders.emplace(
            std::piecewise_construct,
            std::forward_as_tuple(layer->baseImpl->id),
            std::forward_as_tuple(getEvaluated<HeatmapLayerProperties>(layer), parameters.tileID.overscaledZ));
        edgePaintPropertyBinders.emplace(
            std::piecewise_construct,
            std::forward_as_tuple(layer->baseImpl->id),
            std::forward_as_tuple(getEvaluated<HeatmapLayerProperties>(layer), parameters.tileID.overscaledZ));
        // Both maps are keyed by layer, and their elements stay where they are.
        auto& radii = polygonRadii[layer->baseImpl->id];
        fillPaintPropertyBinders.at(layer->baseImpl->id).get<HeatmapRadius>()->statistics.setRecorder(&radii);
    }
}

namespace {

/// The highest level `HeatmapPolygonRadii` records a radius at; a larger radius is recorded at this one.
constexpr float MaxRadiusLevel = 30.0f;

/// Returns `radius` as a level of `HeatmapRadiusLevelsPerDoubling` to each doubling, between 0 and `MaxRadiusLevel`.
float radiusLevel(const float radius) {
    return std::clamp(HeatmapRadiusLevelsPerDoubling * std::log2(std::max(radius, 1.0f)), 0.0f, MaxRadiusLevel);
}

} // namespace

std::atomic<bool> HeatmapBucket::exactPolygons{std::getenv("MLN_HEATMAP_EXACT_POLYGONS") != nullptr};

void HeatmapPolygonRadii::record(const float a, const float b) {
    // A radius that is not a number has no level, and turning it into one would be undefined.
    if (std::isnan(a) || std::isnan(b)) {
        return;
    }
    min = std::min({min, a, b});
    max = std::max({max, a, b});
    const auto first = static_cast<int>(std::floor(radiusLevel(std::min(a, b))));
    const auto last = static_cast<int>(std::ceil(radiusLevel(std::max(a, b))));
    for (int level = first; level <= last; ++level) {
        levels |= 1u << level;
    }
}

HeatmapBucket::~HeatmapBucket() {
    sharedVertices->release();
    sharedLineVertices->release();
    sharedFillVertices->release();
    sharedEdgeVertices->release();
}

void HeatmapBucket::upload([[maybe_unused]] gfx::UploadPass& uploadPass) {
    uploaded = true;
    // Layout is final: once these are in GPU buffers the CPU copies are dropped, unless the map
    // reads them back to report rendered features.
    if (retainFeaturesById) {
        return;
    }
    sharedVertices->release();
    sharedTriangles->release();
    for (auto& pair : paintPropertyBinders) {
        pair.second.release();
    }
    sharedLineVertices->release();
    sharedLineTriangles->release();
    for (auto& pair : linePaintPropertyBinders) {
        pair.second.release();
    }
    sharedFillVertices->release();
    sharedFillTriangles->release();
    for (auto& pair : fillPaintPropertyBinders) {
        pair.second.release();
    }
    sharedEdgeVertices->release();
    sharedEdgeTriangles->release();
    for (auto& pair : edgePaintPropertyBinders) {
        pair.second.release();
    }
}

// Feature state can change the paint attributes of points, lines and polygons alike.
void HeatmapBucket::update(const FeatureStates& states,
                           const GeometryTileLayer& layer,
                           const std::string& layerID,
                           const ImagePositions& imagePositions) {
    for (auto* binders :
         {&paintPropertyBinders, &linePaintPropertyBinders, &fillPaintPropertyBinders, &edgePaintPropertyBinders}) {
        if (auto it = binders->find(layerID); it != binders->end()) {
            it->second.updateVertexVectors(states, layer, imagePositions);
            uploaded = false;
        }
    }
}

bool HeatmapBucket::hasData() const {
    return !segments.empty() || !lineSegments.empty() || !fillSegments.empty();
}

bool HeatmapBucket::spreadsLines() const {
    return geometryMode == HeatmapGeometryModeType::Line || geometryMode == HeatmapGeometryModeType::Polygon;
}

bool HeatmapBucket::fillsPolygons() const {
    return geometryMode == HeatmapGeometryModeType::Polygon;
}

void HeatmapBucket::addFeature(const GeometryTileFeature& feature,
                               const GeometryCollection& geometry,
                               const ImagePositions&,
                               const PatternLayerMap&,
                               std::size_t featureIndex,
                               const CanonicalTileID& canonical) {
    const auto type = feature.getType();
    if (fillsPolygons() && type == FeatureType::Polygon) {
        addPolygons(geometry);
        for (auto& pair : fillPaintPropertyBinders) {
            pair.second.populateVertexVectors(feature, fillVertices.elements(), featureIndex, {}, {}, canonical);
        }
        if (buildsEdges) {
            for (auto& pair : edgePaintPropertyBinders) {
                pair.second.populateVertexVectors(feature, edgeVertices.elements(), featureIndex, {}, {}, canonical);
            }
        }
        return;
    } else if (spreadsLines() && type == FeatureType::Polygon) {
        GeometryCollection rings;
        rings.reserve(geometry.size());
        for (const auto& ring : geometry) {
            rings.push_back(closeRing(ring));
        }
        addLines(rings);
    } else if (spreadsLines() && type == FeatureType::LineString) {
        addLines(geometry);
    } else {
        addPoints(geometry);
        for (auto& pair : paintPropertyBinders) {
            pair.second.populateVertexVectors(feature, vertices.elements(), featureIndex, {}, {}, canonical);
        }
        return;
    }

    for (auto& pair : linePaintPropertyBinders) {
        pair.second.populateVertexVectors(feature, lineVertices.elements(), featureIndex, {}, {}, canonical);
    }
}

void HeatmapBucket::addPoints(const GeometryCollection& geometry) {
    constexpr const uint16_t vertexLength = 4;

    for (auto& points : geometry) {
        for (auto& point : points) {
            auto x = point.x;
            auto y = point.y;

            // Do not include points that are outside the tile boundaries.
            if (x < 0 || x >= util::EXTENT || y < 0 || y >= util::EXTENT) {
                continue;
            }

            if (segments.empty() ||
                segments.back().vertexLength + vertexLength > std::numeric_limits<uint16_t>::max()) {
                // Move to a new segments because the old one can't hold the geometry.
                segments.emplace_back(vertices.elements(), triangles.elements());
            }

            // this geometry will be of the Point type, and we'll derive
            // two triangles from it.
            //
            // ┌─────────┐
            // │ 4     3 │
            // │         │
            // │ 1     2 │
            // └─────────┘
            //
            vertices.emplace_back(HeatmapBucket::vertex(point, -1, -1)); // 1
            vertices.emplace_back(HeatmapBucket::vertex(point, 1, -1));  // 2
            vertices.emplace_back(HeatmapBucket::vertex(point, 1, 1));   // 3
            vertices.emplace_back(HeatmapBucket::vertex(point, -1, 1));  // 4

            auto& segment = segments.back();
            assert(segment.vertexLength <= std::numeric_limits<uint16_t>::max());
            const auto index = static_cast<uint16_t>(segment.vertexLength);

            // 1, 2, 3
            // 1, 4, 3
            triangles.emplace_back(index, index + 1, index + 2);
            triangles.emplace_back(index, index + 3, index + 2);

            segment.vertexLength += vertexLength;
            segment.indexLength += 6;
        }
    }
}

// Adds one quad per segment of each line, clipped to the tile. Joins need no geometry of their own:
// the kernel integrated along a line is the sum of its integrals along the segments. A segment
// along the tile's right or bottom edge is left out by the clipping: the tile beside it holds the
// same segment on its left or top edge, so it is drawn once rather than by both tiles.
void HeatmapBucket::addLines(const GeometryCollection& geometry) {
    for (const auto& line : util::clipLines(geometry, 0, 0, util::EXTENT, util::EXTENT)) {
        for (std::size_t i = 1; i < line.size(); ++i) {
            addLineSegment(line[i - 1], line[i]);
        }
    }
}

void HeatmapBucket::addLineSegment(const Point<int16_t> start, const Point<int16_t> end) {
    constexpr const uint16_t vertexLength = 4;

    if (start == end) {
        return;
    }

    if (lineSegments.empty() ||
        lineSegments.back().vertexLength + vertexLength > std::numeric_limits<uint16_t>::max()) {
        lineSegments.emplace_back(lineVertices.elements(), lineTriangles.elements());
    }

    auto& segment = lineSegments.back();
    const auto index = static_cast<uint16_t>(segment.vertexLength);

    lineVertices.emplace_back(HeatmapBucket::lineVertex(start, end, 0, -1));
    lineVertices.emplace_back(HeatmapBucket::lineVertex(start, end, 0, 1));
    lineVertices.emplace_back(HeatmapBucket::lineVertex(start, end, 1, -1));
    lineVertices.emplace_back(HeatmapBucket::lineVertex(start, end, 1, 1));

    lineTriangles.emplace_back(index, index + 1, index + 2);
    lineTriangles.emplace_back(index + 1, index + 3, index + 2);

    segment.vertexLength += vertexLength;
    segment.indexLength += 6;
}

float HeatmapBucket::getQueryRadius(const RenderLayer& layer) const {
    (void)layer;
    return 0;
}

// Triangulates the part of each polygon inside the tile. Its coverage is drawn from these triangles
// and then blurred by the kernel.
void HeatmapBucket::addPolygons(const GeometryCollection& geometry) {
    for (auto& polygon : classifyRings(geometry)) {
        // Optimize polygons with many interior rings for earcut tessellation.
        limitHoles(polygon, 500);

        GeometryCollection clipped;
        for (const auto& ring : polygon) {
            auto clippedRing = clipRingToTile(ring);
            if (clippedRing.size() >= 4) {
                clipped.push_back(std::move(clippedRing));
            } else if (clipped.empty()) {
                // The outer ring is outside the tile, and so are its holes.
                break;
            }
        }
        if (clipped.empty()) {
            continue;
        }

        std::size_t totalVertices = 0;
        for (const auto& ring : clipped) {
            totalVertices += ring.size();
        }
        // A polygon with more vertices than one segment can index is left out.
        if (totalVertices > std::numeric_limits<uint16_t>::max()) {
            continue;
        }

        if (fillSegments.empty() ||
            fillSegments.back().vertexLength + totalVertices > std::numeric_limits<uint16_t>::max()) {
            fillSegments.emplace_back(fillVertices.elements(), fillTriangles.elements());
        }

        auto& segment = fillSegments.back();
        const auto index = static_cast<uint16_t>(segment.vertexLength);

        for (const auto& ring : clipped) {
            for (const auto& point : ring) {
                fillVertices.emplace_back(HeatmapBucket::fillVertex(point));
            }
        }

        const std::vector<uint32_t> indices = mapbox::earcut(clipped);
        for (std::size_t i = 0; i + 2 < indices.size(); i += 3) {
            fillTriangles.emplace_back(static_cast<uint16_t>(index + indices[i]),
                                       static_cast<uint16_t>(index + indices[i + 1]),
                                       static_cast<uint16_t>(index + indices[i + 2]));
        }

        segment.vertexLength += totalVertices;
        segment.indexLength += indices.size();

        if (buildsEdges) {
            // Outer ring counterclockwise and holes clockwise, by their signed area, so that the
            // polygon is on the left of every edge. An edge along one of the tile's sides is left
            // out, as in GL JS's exact prototype: the tile beside it holds the same edge the other
            // way round, and the two strips would cancel, but only where the tiles' simplified
            // geometries cross the side at exactly the same points.
            for (std::size_t r = 0; r < clipped.size(); ++r) {
                const auto& ring = clipped[r];
                double area = 0;
                for (std::size_t i = 0, j = ring.size() - 1; i < ring.size(); j = i++) {
                    area += static_cast<double>(ring[j].x) * ring[i].y - static_cast<double>(ring[i].x) * ring[j].y;
                }
                const bool reverse = (r == 0) ? area < 0 : area > 0;
                for (std::size_t i = 1; i < ring.size(); ++i) {
                    const auto& a = ring[i - 1];
                    const auto& b = ring[i];
                    const auto onSide = [](const int16_t p, const int16_t q) {
                        return p == q && (p == 0 || p == util::EXTENT);
                    };
                    if (onSide(a.x, b.x) || onSide(a.y, b.y)) {
                        continue;
                    }
                    if (reverse) {
                        addEdge(b, a);
                    } else {
                        addEdge(a, b);
                    }
                }
            }
        }
    }
}

void HeatmapBucket::addEdge(const Point<int16_t> start, const Point<int16_t> end) {
    constexpr const uint16_t vertexLength = 4;
    if (start == end) {
        return;
    }
    if (edgeSegments.empty() ||
        edgeSegments.back().vertexLength + vertexLength > std::numeric_limits<uint16_t>::max()) {
        edgeSegments.emplace_back(edgeVertices.elements(), edgeTriangles.elements());
    }
    auto& segment = edgeSegments.back();
    const auto index = static_cast<uint16_t>(segment.vertexLength);
    edgeVertices.emplace_back(HeatmapBucket::lineVertex(start, end, 0, -1));
    edgeVertices.emplace_back(HeatmapBucket::lineVertex(start, end, 0, 1));
    edgeVertices.emplace_back(HeatmapBucket::lineVertex(start, end, 1, -1));
    edgeVertices.emplace_back(HeatmapBucket::lineVertex(start, end, 1, 1));
    edgeTriangles.emplace_back(index, index + 1, index + 2);
    edgeTriangles.emplace_back(index + 1, index + 3, index + 2);
    segment.vertexLength += vertexLength;
    segment.indexLength += 6;
}

} // namespace mln
