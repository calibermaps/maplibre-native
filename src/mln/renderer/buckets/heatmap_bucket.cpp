#include <mln/renderer/buckets/heatmap_bucket.hpp>
#include <mln/renderer/bucket_parameters.hpp>
#include <mln/layout/clip_lines.hpp>
#include <mln/style/layers/heatmap_layer_impl.hpp>
#include <mln/renderer/layers/render_heatmap_layer.hpp>
#include <mln/util/constants.hpp>
#include <mln/util/math.hpp>

#include <cmath>
#include <limits>

namespace mln {

using namespace style;

namespace {

// Layers share a bucket only if their layout is the same, so the first one's mode is every one's.
HeatmapGeometryModeType layersGeometryMode(const std::vector<Immutable<style::LayerProperties>>& layers) {
    assert(!layers.empty());
    return staticImmutableCast<HeatmapLayerProperties>(layers.front())->layerImpl().geometryMode();
}

} // namespace

HeatmapBucket::HeatmapBucket(const BucketParameters& parameters,
                             const std::vector<Immutable<style::LayerProperties>>& layers)
    : mode(parameters.mode),
      geometryMode(layersGeometryMode(layers)) {
    for (const auto& layer : layers) {
        const auto& id = layer->baseImpl->id;
        const auto& evaluated = getEvaluated<HeatmapLayerProperties>(layer);
        // Lines get binders of their own only in the modes that draw them.
        for (auto* binders : {&paintPropertyBinders, spreadsLines() ? &linePaintPropertyBinders : nullptr}) {
            if (binders) {
                binders->emplace(std::piecewise_construct,
                                 std::forward_as_tuple(id),
                                 std::forward_as_tuple(evaluated, parameters.tileID.overscaledZ));
            }
        }
    }
}

HeatmapBucket::~HeatmapBucket() {
    sharedVertices->release();
    sharedLineVertices->release();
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
}

// Feature state can change the paint attributes of points and lines alike. The binders mark their own
// vertex vectors as modified, and the layout vertices do not change, so unlike other buckets this one
// marks nothing else.
void HeatmapBucket::update(const FeatureStates& states,
                           const GeometryTileLayer& layer,
                           const std::string& layerID,
                           const ImagePositions& imagePositions) {
    for (auto* binders : {&paintPropertyBinders, &linePaintPropertyBinders}) {
        if (auto it = binders->find(layerID); it != binders->end()) {
            it->second.updateVertexVectors(states, layer, imagePositions);
            uploaded = false;
        }
    }
}

bool HeatmapBucket::hasData() const {
    return !segments.empty() || !lineSegments.empty();
}

bool HeatmapBucket::spreadsLines() const {
    return geometryMode == HeatmapGeometryModeType::Line || geometryMode == HeatmapGeometryModeType::Polygon;
}

void HeatmapBucket::addFeature(const GeometryTileFeature& feature,
                               const GeometryCollection& geometry,
                               const ImagePositions&,
                               const PatternLayerMap&,
                               std::size_t featureIndex,
                               const CanonicalTileID& canonical) {
    const auto type = feature.getType();
    if (spreadsLines() && type == FeatureType::Polygon) {
        GeometryCollection rings;
        rings.reserve(geometry.size());
        for (const auto& ring : geometry) {
            rings.push_back(util::closeRing(ring));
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

// The radius a feature is hit within, as GL JS takes it: a constant radius, or the largest radius of any
// point of the layer. A negative radius counts by its size, as the hit test takes it.
float HeatmapBucket::getQueryRadius(const RenderLayer& layer) const {
    const auto& radius = getEvaluated<HeatmapLayerProperties>(layer.evaluatedProperties).get<HeatmapRadius>();
    if (const auto constant = radius.constant()) {
        return std::abs(*constant);
    }
    if (const auto it = paintPropertyBinders.find(layer.getID()); it != paintPropertyBinders.end()) {
        if (const auto max = it->second.statistics<HeatmapRadius>().max()) {
            return std::abs(*max);
        }
    }
    return HeatmapRadius::defaultValue();
}

} // namespace mln
