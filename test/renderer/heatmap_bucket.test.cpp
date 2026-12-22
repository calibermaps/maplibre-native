#include <mln/test/util.hpp>
#include <mln/test/stub_geometry_tile_feature.hpp>

#include <mln/renderer/bucket_parameters.hpp>
#include <mln/renderer/buckets/heatmap_bucket.hpp>
#include <mln/style/conversion/json.hpp>
#include <mln/style/conversion/layer.hpp>
#include <mln/style/layers/heatmap_layer_impl.hpp>
#include <mln/util/constants.hpp>

#include <array>
#include <cmath>
#include <limits>
#include <string>
#include <vector>

using namespace mln;

namespace {

using Segment = std::array<int16_t, 4>;

// Builds a bucket for a heatmap layer with the given heatmap-geometry-mode.
std::unique_ptr<HeatmapBucket> makeBucket(const std::string& geometryMode) {
    style::conversion::Error error;
    auto layer = style::conversion::convertJSON<std::unique_ptr<style::Layer>>(
        R"({"type": "heatmap", "id": "heatmap", "source": "s", "layout": {"heatmap-geometry-mode": ")" + geometryMode +
            R"("}})",
        error);
    EXPECT_TRUE(layer) << error.message;

    const Immutable<style::LayerProperties> properties = makeMutable<style::HeatmapLayerProperties>(
        staticImmutableCast<style::HeatmapLayer::Impl>(layer.value()->baseImpl));
    const BucketParameters parameters{
        .tileID = OverscaledTileID(0, 0, 0), .mode = MapMode::Static, .pixelRatio = 1.0f, .layerType = nullptr};
    return std::make_unique<HeatmapBucket>(parameters, std::vector<Immutable<style::LayerProperties>>{properties});
}

void addFeature(HeatmapBucket& bucket, FeatureType type, const GeometryCollection& geometry) {
    bucket.addFeature(
        StubGeometryTileFeature{type, geometry.clone()}, geometry, {}, PatternLayerMap(), 0, CanonicalTileID(0, 0, 0));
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

// The positions of the bucket's polygon vertices.
std::vector<GeometryCoordinate> fillVertices(HeatmapBucket& bucket) {
    std::vector<GeometryCoordinate> result;
    for (std::size_t i = 0; i < bucket.fillVertices.elements(); ++i) {
        const auto& pos = bucket.fillVertices.at(i).a1;
        result.emplace_back(pos[0], pos[1]);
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

TEST(HeatmapBucket, PolygonModeSpreadsLines) {
    auto bucket = makeBucket("polygon");
    addFeature(*bucket, FeatureType::LineString, {{{100, 100}, {200, 100}}});
    // Polygon outlines are not spread as lines in polygon mode.
    addFeature(*bucket, FeatureType::Polygon, {{{100, 100}, {200, 100}, {200, 200}, {100, 100}}});

    EXPECT_EQ((std::vector<Segment>{{100, 100, 200, 100}}), segmentEnds(*bucket));
    EXPECT_EQ(0u, bucket->vertices.elements());
}

TEST(HeatmapBucket, PolygonModeTriangulatesPolygons) {
    auto bucket = makeBucket("polygon");
    addFeature(*bucket, FeatureType::Polygon, {{{100, 100}, {200, 100}, {200, 200}, {100, 200}, {100, 100}}});
    // A ring that does not end at its first point is closed.
    addFeature(*bucket, FeatureType::Polygon, {{{300, 300}, {400, 300}, {400, 400}}});

    EXPECT_EQ((std::vector<GeometryCoordinate>{{100, 100},
                                               {200, 100},
                                               {200, 200},
                                               {100, 200},
                                               {100, 100},
                                               {300, 300},
                                               {400, 300},
                                               {400, 400},
                                               {300, 300}}),
              fillVertices(*bucket));
    ASSERT_EQ(1u, bucket->fillSegments.size());
    // Two triangles for the square and one for the triangle.
    EXPECT_EQ(3u * 3, bucket->fillSegments.front().indexLength);
    EXPECT_EQ(0u, bucket->vertices.elements());
    EXPECT_TRUE(bucket->lineSegments.empty());
}

TEST(HeatmapBucket, PolygonsAreClippedToTheTile) {
    constexpr int16_t extent = util::EXTENT;
    auto bucket = makeBucket("polygon");
    // Part inside the tile, across its left and top edges.
    addFeature(*bucket, FeatureType::Polygon, {{{-100, -100}, {100, -100}, {100, 100}, {-100, 100}, {-100, -100}}});
    // All outside the tile.
    addFeature(*bucket,
               FeatureType::Polygon,
               {{{extent + 10, 0}, {extent + 100, 0}, {extent + 100, 100}, {extent + 10, 100}, {extent + 10, 0}}});

    EXPECT_EQ((std::vector<GeometryCoordinate>{{100, 0}, {100, 100}, {0, 100}, {0, 0}, {100, 0}}),
              fillVertices(*bucket));
    ASSERT_EQ(1u, bucket->fillSegments.size());
    EXPECT_EQ(2u * 3, bucket->fillSegments.front().indexLength);
}

TEST(HeatmapBucket, PolygonHolesAreKept) {
    auto bucket = makeBucket("polygon");
    addFeature(*bucket,
               FeatureType::Polygon,
               {{{0, 0}, {300, 0}, {300, 300}, {0, 300}, {0, 0}},
                {{100, 100}, {100, 200}, {200, 200}, {200, 100}, {100, 100}}});

    EXPECT_EQ(10u, bucket->fillVertices.elements());
    ASSERT_EQ(1u, bucket->fillSegments.size());
    // A square with a square hole takes eight triangles.
    EXPECT_EQ(8u * 3, bucket->fillSegments.front().indexLength);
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

// The radii that the polygon blurs are chosen from: each radius sets the levels around it, and a
// radius that is not a number, as heatmap-radius ["/", 0, 0] gives, sets none.
TEST(HeatmapBucket, PolygonRadiiRecordLevels) {
    HeatmapPolygonRadii radii;
    radii.record(4.0f, 4.0f);
    EXPECT_EQ(radii.min, 4.0f);
    EXPECT_EQ(radii.max, 4.0f);
    EXPECT_EQ(radii.levels, 1u << 4);

    // From 2 to 3 px: level 2 and the levels around 2 * log2(3) = 3.17.
    radii.record(2.0f, 3.0f);
    EXPECT_EQ(radii.min, 2.0f);
    EXPECT_EQ(radii.levels, (1u << 2) | (1u << 3) | (1u << 4));

    HeatmapPolygonRadii notANumber;
    notANumber.record(std::nanf(""), std::nanf(""));
    notANumber.record(std::nanf(""), 4.0f);
    EXPECT_EQ(notANumber.levels, 0u);
    EXPECT_TRUE(std::isinf(notANumber.min));
    EXPECT_TRUE(std::isinf(notANumber.max));
}

TEST(HeatmapBucket, PolygonsOverOneSegmentAreSplit) {
    // A square with 480 star-shaped holes of 150 corners each, none of them on a straight line with its
    // neighbors: more corners than one segment can index.
    constexpr double pi = 3.14159265358979323846;
    GeometryCollection rings{{{0, 0}, {8000, 0}, {8000, 8000}, {0, 8000}, {0, 0}}};
    double area = 8000.0 * 8000.0;
    for (int row = 0; row < 24; ++row) {
        for (int column = 0; column < 20; ++column) {
            GeometryCoordinates hole;
            for (int k = 0; k < 150; ++k) {
                const double angle = -2.0 * pi * k / 150.0;
                const double radius = k % 2 ? 90.0 : 100.0;
                hole.emplace_back(static_cast<int16_t>(std::lround(200 + column * 380 + radius * std::cos(angle))),
                                  static_cast<int16_t>(std::lround(200 + row * 320 + radius * std::sin(angle))));
            }
            hole.push_back(hole.front());
            double twiceArea = 0;
            for (std::size_t i = 0; i + 1 < hole.size(); ++i) {
                twiceArea += static_cast<double>(hole[i].x) * hole[i + 1].y -
                             static_cast<double>(hole[i + 1].x) * hole[i].y;
            }
            area -= std::abs(twiceArea) / 2.0;
            rings.push_back(std::move(hole));
        }
    }

    auto bucket = makeBucket("polygon");
    addFeature(*bucket, FeatureType::Polygon, rings);

    // Every segment indexes its own vertices, and together their triangles cover the polygon.
    ASSERT_GE(bucket->fillSegments.size(), 2u);
    double covered = 0;
    const auto& indices = bucket->fillTriangles.vector();
    for (const auto& segment : bucket->fillSegments) {
        EXPECT_LE(segment.vertexLength, std::numeric_limits<uint16_t>::max());
        for (std::size_t i = segment.indexOffset; i < segment.indexOffset + segment.indexLength; i += 3) {
            std::array<GeometryCoordinate, 3> corners;
            for (std::size_t k = 0; k < 3; ++k) {
                ASSERT_LT(indices[i + k], segment.vertexLength);
                const auto& pos = bucket->fillVertices.at(segment.vertexOffset + indices[i + k]).a1;
                corners[k] = {pos[0], pos[1]};
            }
            covered += std::abs(static_cast<double>(corners[1].x - corners[0].x) * (corners[2].y - corners[0].y) -
                                static_cast<double>(corners[2].x - corners[0].x) * (corners[1].y - corners[0].y)) /
                       2.0;
        }
    }
    EXPECT_NEAR(area, covered, 1.0);
}
