#include <mln/renderer/buckets/heatmap_bucket.hpp>
#include <mln/renderer/bucket_parameters.hpp>
#include <mln/style/layers/heatmap_layer_impl.hpp>
#include <mln/renderer/layers/render_heatmap_layer.hpp>
#include <mln/util/constants.hpp>
#include <mln/util/math.hpp>

#include <cmath>

namespace mln {

using namespace style;

HeatmapBucket::HeatmapBucket(const BucketParameters& parameters,
                             const std::vector<Immutable<style::LayerProperties>>& layers)
    : mode(parameters.mode) {
    for (const auto& layer : layers) {
        paintPropertyBinders.emplace(
            std::piecewise_construct,
            std::forward_as_tuple(layer->baseImpl->id),
            std::forward_as_tuple(getEvaluated<HeatmapLayerProperties>(layer), parameters.tileID.overscaledZ));
    }
}

HeatmapBucket::~HeatmapBucket() {
    sharedVertices->release();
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
}

// Feature state can change the paint attributes of the points. The binders mark their own vertex
// vectors as modified, and the layout vertices do not change, so unlike other buckets this one marks
// nothing else.
void HeatmapBucket::update(const FeatureStates& states,
                           const GeometryTileLayer& layer,
                           const std::string& layerID,
                           const ImagePositions& imagePositions) {
    if (auto it = paintPropertyBinders.find(layerID); it != paintPropertyBinders.end()) {
        it->second.updateVertexVectors(states, layer, imagePositions);
        uploaded = false;
    }
}

bool HeatmapBucket::hasData() const {
    return !segments.empty();
}

void HeatmapBucket::addFeature(const GeometryTileFeature& feature,
                               const GeometryCollection& geometry,
                               const ImagePositions&,
                               const PatternLayerMap&,
                               std::size_t featureIndex,
                               const CanonicalTileID& canonical) {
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

    for (auto& pair : paintPropertyBinders) {
        pair.second.populateVertexVectors(feature, vertices.elements(), featureIndex, {}, {}, canonical);
    }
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
