#include <mln/test/util.hpp>
#include <mln/test/stub_geometry_tile_feature.hpp>

#include <mln/renderer/bucket_parameters.hpp>
#include <mln/renderer/buckets/heatmap_bucket.hpp>
#include <mln/renderer/property_evaluation_parameters.hpp>
#include <mln/style/conversion/json.hpp>
#include <mln/style/conversion/layer.hpp>
#include <mln/style/layers/heatmap_layer_impl.hpp>
#include <mln/util/constants.hpp>

#include <array>
#include <stdexcept>
#include <string>
#include <vector>

using namespace mln;

namespace {

using Segment = std::array<int16_t, 4>;

// Builds a bucket for a heatmap layer with the given heatmap-geometry-mode and paint properties.
std::unique_ptr<HeatmapBucket> makeBucket(const std::string& geometryMode, const std::string& paint = "{}") {
    style::conversion::Error error;
    auto layer = style::conversion::convertJSON<std::unique_ptr<style::Layer>>(
        R"({"type": "heatmap", "id": "heatmap", "source": "s", "layout": {"heatmap-geometry-mode": ")" + geometryMode +
            R"("}, "paint": )" + paint + "}",
        error);
    if (!layer) {
        throw std::runtime_error(error.message);
    }

    const auto impl = staticImmutableCast<style::HeatmapLayer::Impl>(layer.value()->baseImpl);
    const Immutable<style::LayerProperties> properties = makeMutable<style::HeatmapLayerProperties>(
        impl,
        impl->paint.untransitioned().evaluate(PropertyEvaluationParameters(0.0f),
                                              style::HeatmapPaintProperties::PossiblyEvaluated()));
    const BucketParameters parameters{
        .tileID = OverscaledTileID(0, 0, 0), .mode = MapMode::Static, .pixelRatio = 1.0f, .layerType = nullptr};
    return std::make_unique<HeatmapBucket>(parameters, std::vector<Immutable<style::LayerProperties>>{properties});
}

void addFeature(HeatmapBucket& bucket,
                FeatureType type,
                const GeometryCollection& geometry,
                const PropertyMap& properties = {}) {
    bucket.addFeature(StubGeometryTileFeature{{}, type, geometry.clone(), properties},
                      geometry,
                      {},
                      PatternLayerMap(),
                      0,
                      CanonicalTileID(0, 0, 0));
}

// The segments of the bucket's line quads, from the ends that each quad's corners carry.
std::vector<Segment> segmentEnds(HeatmapBucket& bucket) {
    std::vector<Segment> result;
    EXPECT_EQ(0u, bucket.lineVertices.elements() % 4);
    for (std::size_t i = 0; i < bucket.lineVertices.elements(); i += 4) {
        result.push_back(bucket.lineVertices.at(i).a1);
    }
    return result;
}

} // namespace

TEST(HeatmapBucket, PointModeDrawsVertices) {
    auto bucket = makeBucket("point");
    addFeature(*bucket, FeatureType::LineString, {{{100, 100}, {200, 100}}});
    addFeature(*bucket, FeatureType::Polygon, {{{100, 100}, {200, 100}, {200, 200}, {100, 100}}});

    EXPECT_EQ(6u * 4, bucket->vertices.elements());
    EXPECT_TRUE(bucket->lineSegments.empty());
    EXPECT_TRUE(bucket->hasData());
}

TEST(HeatmapBucket, LineModeSpreadsLines) {
    auto bucket = makeBucket("line");
    addFeature(*bucket, FeatureType::Point, {{{50, 50}}});
    addFeature(*bucket, FeatureType::LineString, {{{100, 100}, {200, 100}, {200, 200}}});

    // Points are still drawn as points.
    EXPECT_EQ(4u, bucket->vertices.elements());
    EXPECT_EQ((std::vector<Segment>{{100, 100, 200, 100}, {200, 100, 200, 200}}), segmentEnds(*bucket));
    ASSERT_EQ(1u, bucket->lineSegments.size());
    EXPECT_EQ(2u * 4, bucket->lineSegments.front().vertexLength);
    EXPECT_EQ(2u * 6, bucket->lineSegments.front().indexLength);
}

TEST(HeatmapBucket, LineModeClosesPolygonRings) {
    auto bucket = makeBucket("line");
    // One ring that ends at its first point, and one that does not.
    addFeature(*bucket,
               FeatureType::Polygon,
               {{{100, 100}, {200, 100}, {200, 200}, {100, 100}}, {{300, 300}, {400, 300}, {400, 400}}});

    EXPECT_EQ((std::vector<Segment>{{100, 100, 200, 100},
                                    {200, 100, 200, 200},
                                    {200, 200, 100, 100},
                                    {300, 300, 400, 300},
                                    {400, 300, 400, 400},
                                    {400, 400, 300, 300}}),
              segmentEnds(*bucket));
    EXPECT_EQ(0u, bucket->vertices.elements());
}

TEST(HeatmapBucket, LineSegmentsAreClippedToTheTile) {
    constexpr int16_t extent = util::EXTENT;
    auto bucket = makeBucket("line");
    addFeature(*bucket, FeatureType::LineString, {{{-100, 100}, {100, 100}}});
    // A segment along the right or bottom edge is left to the tile beside it, and one along the
    // left or top edge is kept, so that each is drawn by one tile only.
    addFeature(*bucket, FeatureType::LineString, {{{extent, 100}, {extent, 200}}});
    addFeature(*bucket, FeatureType::LineString, {{{100, extent}, {200, extent}}});
    addFeature(*bucket, FeatureType::LineString, {{{0, 100}, {0, 200}}});
    addFeature(*bucket, FeatureType::LineString, {{{100, 0}, {200, 0}}});
    // A segment of no length is left out.
    addFeature(*bucket, FeatureType::LineString, {{{300, 300}, {300, 300}}});

    EXPECT_EQ((std::vector<Segment>{{0, 100, 100, 100}, {0, 100, 0, 200}, {100, 0, 200, 0}}), segmentEnds(*bucket));
}
