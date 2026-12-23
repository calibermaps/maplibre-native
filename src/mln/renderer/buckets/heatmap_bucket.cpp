#include <mln/renderer/buckets/heatmap_bucket.hpp>
#include <mln/renderer/bucket_parameters.hpp>
#include <mln/layout/clip_lines.hpp>
#include <mln/style/layers/heatmap_layer_impl.hpp>
#include <mln/renderer/layers/render_heatmap_layer.hpp>
#include <mln/util/constants.hpp>
#include <mln/util/math.hpp>
#include <mln/util/subdivision.hpp>

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4244)
#endif

#include <mapbox/earcut.hpp>

#ifdef _MSC_VER
#pragma warning(pop)
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>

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
HeatmapGeometryModeType layersGeometryMode(const std::vector<Immutable<style::LayerProperties>>& layers) {
    assert(!layers.empty());
    return staticImmutableCast<HeatmapLayerProperties>(layers.front())->layerImpl().geometryMode();
}

// The highest level HeatmapPolygonRadii records a radius at; a larger radius is recorded at this one.
constexpr float MaxRadiusLevel = 30.0f;

// Returns `radius` as a level of HeatmapRadiusLevelsPerDoubling to each doubling, between 0 and MaxRadiusLevel.
float radiusLevel(const float radius) {
    return std::clamp(heatmapRadiusLevel(std::max(radius, 1.0f)), 0.0f, MaxRadiusLevel);
}

} // namespace

HeatmapBucket::HeatmapBucket(const BucketParameters& parameters,
                             const std::vector<Immutable<style::LayerProperties>>& layers)
    : mode(parameters.mode),
      subdivisionGranularity(parameters.subdivisionGranularity),
      geometryMode(layersGeometryMode(layers)),
      zoom(parameters.tileID.overscaledZ) {
    for (const auto& layer : layers) {
        const auto& id = layer->baseImpl->id;
        const auto& evaluated = getEvaluated<HeatmapLayerProperties>(layer);
        // Lines and polygons get binders of their own only in the modes that draw them.
        for (auto* binders : {&paintPropertyBinders,
                              spreadsLines() ? &linePaintPropertyBinders : nullptr,
                              fillsPolygons() ? &fillPaintPropertyBinders : nullptr}) {
            if (binders) {
                binders->emplace(std::piecewise_construct,
                                 std::forward_as_tuple(id),
                                 std::forward_as_tuple(evaluated, parameters.tileID.overscaledZ));
            }
        }
        if (fillsPolygons()) {
            polygonRadii.try_emplace(id);
            polygonRadiusValues.emplace(id, evaluated.get<HeatmapRadius>());
        }
    }
}

void HeatmapBucket::recordPolygonRadius(const std::string& layerID,
                                        const GeometryTileFeature& feature,
                                        const FeatureState& state,
                                        const CanonicalTileID* canonical) {
    using style::expression::EvaluationContext;
    const auto at = [&](const float z) {
        return polygonRadiusValues.at(layerID).match(
            [](const float constant) { return constant; },
            [&](const style::PropertyExpression<float>& expression) {
                return expression.evaluate(EvaluationContext(z, &feature, &state).withCanonicalTileID(canonical),
                                           HeatmapRadius::defaultValue());
            });
    };
    polygonRadii.at(layerID).record(at(zoom), at(zoom + 1));
}

void HeatmapBucket::updatePolygonRadii(const FeatureStates& states,
                                       const GeometryTileLayer& layer,
                                       const std::string& layerID) {
    const auto radius = polygonRadiusValues.find(layerID);
    if (radius == polygonRadiusValues.end() ||
        !radius->second.match([](const float) { return false; },
                              [](const style::PropertyExpression<float>& expression) {
                                  return detail::usesFeatureState(expression.getExpression());
                              })) {
        return;
    }
    for (const auto& [id, state] : states) {
        const auto positions = polygonFeatures.find(id);
        if (positions == polygonFeatures.end()) {
            continue;
        }
        for (const auto index : positions->second) {
            if (const auto feature = layer.getFeature(index)) {
                recordPolygonRadius(layerID, *feature, state, nullptr);
            }
        }
    }
}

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
}

// Feature state can change the paint attributes of points, lines and polygons alike. The binders mark
// their own vertex vectors as modified, and the layout vertices do not change, so unlike other buckets
// this one marks nothing else.
void HeatmapBucket::update(const FeatureStates& states,
                           const GeometryTileLayer& layer,
                           const std::string& layerID,
                           const ImagePositions& imagePositions) {
    for (auto* binders : {&paintPropertyBinders, &linePaintPropertyBinders, &fillPaintPropertyBinders}) {
        if (auto it = binders->find(layerID); it != binders->end()) {
            it->second.updateVertexVectors(states, layer, imagePositions);
            uploaded = false;
        }
    }
    updatePolygonRadii(states, layer, layerID);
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
        const auto before = fillVertices.elements();
        addPolygons(geometry, canonical);
        // A polygon with no part in the tile adds no vertices, and its radius no blur.
        if (fillVertices.elements() != before) {
            for (auto& pair : fillPaintPropertyBinders) {
                pair.second.populateVertexVectors(feature, fillVertices.elements(), featureIndex, {}, {}, canonical);
            }
            for (const auto& pair : polygonRadiusValues) {
                recordPolygonRadius(pair.first, feature, {}, &canonical);
            }
            if (const auto id = featureIDtoString(feature.getID())) {
                polygonFeatures[*id].push_back(featureIndex);
            }
        }
        return;
    }
    if (spreadsLines() && type == FeatureType::Polygon) {
        GeometryCollection rings;
        rings.reserve(geometry.size());
        for (const auto& ring : geometry) {
            rings.push_back(util::closeRing(ring));
        }
        addLines(rings, canonical);
    } else if (spreadsLines() && type == FeatureType::LineString) {
        addLines(geometry, canonical);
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

namespace {

// The fewest cells to each side of a tile that lines and polygons are split into, as in GL JS.
constexpr uint32_t MinShapeGranularity = 16;

} // namespace

// Adds one quad per segment of each line, clipped to the tile. Joins need no geometry of their own:
// the kernel integrated along a line is the sum of its integrals along the segments. A segment
// along the tile's right or bottom edge is left out by the clipping: the tile beside it holds the
// same segment on its left or top edge, so it is drawn once rather than by both tiles. The bottom
// row of tiles has none below it, so there a segment along the bottom edge is kept, as in GL JS.
void HeatmapBucket::addLines(const GeometryCollection& geometry, const CanonicalTileID& canonical) {
    const bool bottomRow = canonical.y == (1u << canonical.z) - 1;
    const auto bottom = static_cast<int16_t>(bottomRow ? util::EXTENT + 1 : util::EXTENT);
    // Split where the line crosses the edges of the cells the tile is divided into, so that it follows the globe,
    // as in GL JS, which divides it into at least MinShapeGranularity cells to each side.
    const auto granularity = std::max(subdivisionGranularity.line.getGranularityForZoomLevel(canonical.z),
                                      MinShapeGranularity);
    GeometryCollection subdivided;
    subdivided.reserve(geometry.size());
    for (const auto& line : geometry) {
        subdivided.push_back(util::subdivideVertexLine(line, granularity));
    }
    for (const auto& line : util::clipLines(subdivided, 0, 0, util::EXTENT, bottom)) {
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

// The radius a feature is hit within, as GL JS takes it: a constant radius, or the largest radius of any
// point, line or polygon of the layer. A negative radius counts by its size, as the hit test takes it.
float HeatmapBucket::getQueryRadius(const RenderLayer& layer) const {
    const auto& radius = getEvaluated<HeatmapLayerProperties>(layer.evaluatedProperties).get<HeatmapRadius>();
    if (const auto constant = radius.constant()) {
        return std::abs(*constant);
    }
    std::optional<float> largest;
    for (const auto* binders : {&paintPropertyBinders, &linePaintPropertyBinders, &fillPaintPropertyBinders}) {
        if (const auto it = binders->find(layer.getID()); it != binders->end()) {
            if (const auto max = it->second.statistics<HeatmapRadius>().max()) {
                largest = std::max(largest.value_or(0.0f), std::abs(*max));
            }
        }
    }
    return largest.value_or(HeatmapRadius::defaultValue());
}

// Triangulates the part of each polygon inside the tile. Its coverage is drawn from these triangles
// and then blurred by the kernel.
void HeatmapBucket::addPolygons(const GeometryCollection& geometry, const CanonicalTileID& canonical) {
    const auto granularity = std::max(subdivisionGranularity.fill.getGranularityForZoomLevel(canonical.z),
                                      MinShapeGranularity);
    for (auto& polygon : classifyRings(geometry)) {
        // Optimize polygons with many interior rings for earcut tessellation.
        limitHoles(polygon, 500);

        GeometryCollection clipped;
        for (const auto& ring : polygon) {
            auto clippedRing = util::clipRing(ring, 0, 0, util::EXTENT, util::EXTENT);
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

        // Triangulated and split at the edges of the cells, so that it follows the globe, as in GL JS. A ring
        // that clipping has left with no area, such as one along the edge of a tile, has no triangles, and adds
        // nothing.
        // A polygon within one cell, and away from the poles, is triangulated as it is.
        int16_t minX = util::EXTENT, minY = util::EXTENT, maxX = 0, maxY = 0;
        for (const auto& ring : clipped) {
            for (const auto& point : ring) {
                minX = std::min(minX, point.x);
                minY = std::min(minY, point.y);
                maxX = std::max(maxX, point.x);
                maxY = std::max(maxY, point.y);
            }
        }
        const int32_t cellSize = util::EXTENT / static_cast<int32_t>(granularity);
        const bool atPole = (canonical.y == 0 && minY == 0) ||
                            (canonical.y == (1u << canonical.z) - 1 && maxY == util::EXTENT);
        const bool oneCell = minX / cellSize == (maxX - 1) / cellSize && minY / cellSize == (maxY - 1) / cellSize;
        std::vector<uint32_t> indices;
        if (oneCell && !atPole) {
            indices = mapbox::earcut(clipped);
        } else {
            auto result = util::subdividePolygon(clipped, canonical, granularity, /*generateOutlineLines=*/false);
            indices = std::move(result.triangleIndices);
            GeometryCoordinates corners;
            corners.reserve(result.vertices.size() / 2);
            for (std::size_t i = 0; i + 1 < result.vertices.size(); i += 2) {
                corners.emplace_back(result.vertices[i], result.vertices[i + 1]);
            }
            clipped = GeometryCollection{std::move(corners)};
        }
        if (indices.empty()) {
            continue;
        }
        std::size_t totalVertices = 0;
        for (const auto& ring : clipped) {
            totalVertices += ring.size();
        }
        constexpr std::size_t maxVertices = std::numeric_limits<uint16_t>::max();

        if (totalVertices > maxVertices) {
            addLargePolygon(clipped, indices);
            continue;
        }

        if (fillSegments.empty() || fillSegments.back().vertexLength + totalVertices > maxVertices) {
            fillSegments.emplace_back(fillVertices.elements(), fillTriangles.elements());
        }

        auto& segment = fillSegments.back();
        const auto index = static_cast<uint16_t>(segment.vertexLength);

        for (const auto& ring : clipped) {
            for (const auto& point : ring) {
                fillVertices.emplace_back(HeatmapBucket::fillVertex(point));
            }
        }

        for (std::size_t i = 0; i + 2 < indices.size(); i += 3) {
            fillTriangles.emplace_back(static_cast<uint16_t>(index + indices[i]),
                                       static_cast<uint16_t>(index + indices[i + 1]),
                                       static_cast<uint16_t>(index + indices[i + 2]));
        }

        segment.vertexLength += totalVertices;
        segment.indexLength += indices.size();
    }
}

// A polygon with more vertices than one segment can index is drawn in parts, as GL JS's
// fillLargeMeshArrays draws it: each triangle goes into the last segment, which takes copies of the
// vertices the triangle uses, and a new segment is started when they no longer fit.
void HeatmapBucket::addLargePolygon(const GeometryCollection& rings, const std::vector<uint32_t>& indices) {
    constexpr std::size_t maxVertices = std::numeric_limits<uint16_t>::max();
    std::vector<GeometryCoordinate> corners;
    for (const auto& ring : rings) {
        corners.insert(corners.end(), ring.begin(), ring.end());
    }

    // Where each corner is in the last segment, if it is there.
    constexpr uint32_t absent = std::numeric_limits<uint32_t>::max();
    std::vector<uint32_t> local(corners.size(), absent);
    const auto startSegment = [&] {
        fillSegments.emplace_back(fillVertices.elements(), fillTriangles.elements());
        std::fill(local.begin(), local.end(), absent);
    };
    // A segment is started with the first triangle, so that a polygon with none leaves no empty segment.
    bool started = false;

    for (std::size_t i = 0; i + 2 < indices.size(); i += 3) {
        const std::array<uint32_t, 3> triangle = {indices[i], indices[i + 1], indices[i + 2]};
        const auto added = std::count_if(
            triangle.begin(), triangle.end(), [&](const uint32_t corner) { return local[corner] == absent; });
        if (!started || fillSegments.back().vertexLength + added > maxVertices) {
            startSegment();
            started = true;
        }
        auto& segment = fillSegments.back();
        for (const auto corner : triangle) {
            if (local[corner] == absent) {
                local[corner] = static_cast<uint32_t>(segment.vertexLength++);
                fillVertices.emplace_back(HeatmapBucket::fillVertex(corners[corner]));
            }
        }
        fillTriangles.emplace_back(static_cast<uint16_t>(local[triangle[0]]),
                                   static_cast<uint16_t>(local[triangle[1]]),
                                   static_cast<uint16_t>(local[triangle[2]]));
        segment.indexLength += 3;
    }
}

} // namespace mln
