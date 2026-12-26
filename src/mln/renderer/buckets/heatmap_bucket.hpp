#pragma once

#include <mln/renderer/bucket.hpp>
#include <mln/renderer/paint_property_binder.hpp>
#include <mln/map/mode.hpp>
#include <mln/tile/geometry_tile_data.hpp>
#include <mln/gfx/vertex_buffer.hpp>
#include <mln/gfx/index_buffer.hpp>
#include <mln/shaders/segment.hpp>
#include <mln/style/layers/heatmap_layer_properties.hpp>

#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <string>
#include <vector>

namespace mln {

class BucketParameters;

using HeatmapBinders = PaintPropertyBinders<style::HeatmapPaintProperties::DataDrivenProperties>;
using HeatmapLayoutVertex = gfx::Vertex<TypeList<attributes::pos>>;
using HeatmapTextureLayoutVertex = gfx::Vertex<TypeList<attributes::pos>>;
using HeatmapLineLayoutVertex = gfx::Vertex<TypeList<attributes::segment, attributes::corner>>;
using HeatmapFillLayoutVertex = HeatmapTextureLayoutVertex;

/// Levels to each doubling of a radius in `HeatmapPolygonRadii`: level `k` is `2 ^ (k / 2)` px, so level
/// 0 is 1 px. A polygon between two levels is drawn as a mix of the blurs at both.
constexpr float HeatmapRadiusLevelsPerDoubling = 2.0f;

/// Returns `radius` px as a level at HeatmapRadiusLevelsPerDoubling levels to each doubling from 1 px.
inline float heatmapRadiusLevel(const float radius) {
    return HeatmapRadiusLevelsPerDoubling * std::log2(radius);
}

/// The values of heatmap-radius that a layer's polygons in one bucket are drawn with. A feature-state
/// update adds its radii to those already recorded and takes none away, so until the bucket is built
/// again they cover every radius a polygon has had.
struct HeatmapPolygonRadii {
    /// Takes in every radius from `a` to `b`.
    void record(float a, float b);

    /// The smallest radius, or infinity before any.
    float min = std::numeric_limits<float>::infinity();
    /// The largest radius, or minus infinity before any.
    float max = -std::numeric_limits<float>::infinity();
    /// The levels of the radii, as a bitmask with bit `k` for level `k`: for each radius, the level
    /// just below it and the one just above, which are one and the same when it lies on a level. A
    /// radius under 1 px counts as 1 px.
    uint32_t levels = 0;
};

class HeatmapBucket final : public Bucket {
public:
    HeatmapBucket(const BucketParameters&, const std::vector<Immutable<style::LayerProperties>>&);
    ~HeatmapBucket() override;

    void addFeature(const GeometryTileFeature&,
                    const GeometryCollection&,
                    const ImagePositions&,
                    const PatternLayerMap&,
                    std::size_t,
                    const CanonicalTileID&) override;
    bool hasData() const override;

    void upload(gfx::UploadPass&) override;

    void update(const FeatureStates&, const GeometryTileLayer&, const std::string&, const ImagePositions&) override;

    float getQueryRadius(const RenderLayer&) const override;

    /*
     * @param {number} x vertex position
     * @param {number} y vertex position
     * @param {number} ex extrude normal
     * @param {number} ey extrude normal
     */
    static HeatmapLayoutVertex vertex(Point<int16_t> p, float ex, float ey) {
        return HeatmapLayoutVertex{
            {{static_cast<int16_t>((p.x * 2) + ((ex + 1) / 2)), static_cast<int16_t>((p.y * 2) + ((ey + 1) / 2))}}};
    }

    static HeatmapTextureLayoutVertex textureVertex(Point<int16_t> p) {
        return HeatmapTextureLayoutVertex{{{p.x, p.y}}};
    }

    /*
     * One corner of a line segment's quad. Every corner carries both ends of its segment, so that
     * the shader can place the corner around the segment and compute the kernel at each fragment.
     * @param {number} along 0 at the segment's start, 1 at its end
     * @param {number} side -1 on one side of the segment, 1 on the other
     */
    static HeatmapLineLayoutVertex lineVertex(Point<int16_t> start, Point<int16_t> end, int16_t along, int16_t side) {
        return HeatmapLineLayoutVertex{.a1 = {{start.x, start.y, end.x, end.y}}, .a2 = {{along, side}}};
    }

    static HeatmapFillLayoutVertex fillVertex(Point<int16_t> p) { return textureVertex(p); }

    /// The radii that the polygons of each layer are drawn with, by layer id.
    std::map<std::string, HeatmapPolygonRadii> polygonRadii;

    using VertexVector = gfx::VertexVector<HeatmapLayoutVertex>;
    const std::shared_ptr<VertexVector> sharedVertices = std::make_shared<VertexVector>();
    VertexVector& vertices = *sharedVertices;

    using TriangleIndexVector = gfx::IndexVector<gfx::Triangles>;
    const std::shared_ptr<TriangleIndexVector> sharedTriangles = std::make_shared<TriangleIndexVector>();
    TriangleIndexVector& triangles = *sharedTriangles;

    SegmentVector segments;

    std::map<std::string, HeatmapBinders> paintPropertyBinders;

    // Each segment of a line as a quad, with heatmap-geometry-mode line or polygon.
    using LineVertexVector = gfx::VertexVector<HeatmapLineLayoutVertex>;
    const std::shared_ptr<LineVertexVector> sharedLineVertices = std::make_shared<LineVertexVector>();
    LineVertexVector& lineVertices = *sharedLineVertices;

    const std::shared_ptr<TriangleIndexVector> sharedLineTriangles = std::make_shared<TriangleIndexVector>();
    TriangleIndexVector& lineTriangles = *sharedLineTriangles;

    SegmentVector lineSegments;

    std::map<std::string, HeatmapBinders> linePaintPropertyBinders;

    // The triangles of each polygon, clipped to the tile, with heatmap-geometry-mode polygon.
    using FillVertexVector = gfx::VertexVector<HeatmapFillLayoutVertex>;
    const std::shared_ptr<FillVertexVector> sharedFillVertices = std::make_shared<FillVertexVector>();
    FillVertexVector& fillVertices = *sharedFillVertices;

    const std::shared_ptr<TriangleIndexVector> sharedFillTriangles = std::make_shared<TriangleIndexVector>();
    TriangleIndexVector& fillTriangles = *sharedFillTriangles;

    SegmentVector fillSegments;

    std::map<std::string, HeatmapBinders> fillPaintPropertyBinders;

    const MapMode mode;
    const style::HeatmapGeometryModeType geometryMode;

    /// `line` with a vertex added wherever it crosses the edge of one of the cells, 16 to each side of
    /// the tile, that lines and polygons are split into so that they follow the terrain.
    static GeometryCoordinates subdivideLine(const GeometryCoordinates& line);

    /// Adds to `vertices` and `triangles` the triangles `indices` of `corners`, each split into its parts
    /// in those cells.
    static void subdivideTriangles(const GeometryCoordinates& corners,
                                   const std::vector<uint32_t>& indices,
                                   GeometryCoordinates& vertices,
                                   std::vector<uint32_t>& triangles);

private:
    /// Whether lines are spread along their length rather than drawn at their vertices, with
    /// heatmap-geometry-mode line or polygon. Polygon outlines are spread too with line.
    bool spreadsLines() const;

    /// Whether polygons are filled over their area, with heatmap-geometry-mode polygon.
    bool fillsPolygons() const;

    void addPoints(const GeometryCollection&);
    void addLines(const GeometryCollection&, const CanonicalTileID&);
    void addLineSegment(Point<int16_t> start, Point<int16_t> end);
    void addPolygons(const GeometryCollection&);
    void addLargePolygon(const GeometryCollection& rings, const std::vector<uint32_t>& indices);

    /// Records in `polygonRadii` the radius that the layer `layerID` draws a polygon feature with:
    /// every value from the one at the bucket's zoom to the one at the next, which the shader
    /// interpolates between.
    void recordPolygonRadius(const std::string& layerID,
                             const GeometryTileFeature&,
                             const FeatureState&,
                             const CanonicalTileID*);

    /// Records the radii of the polygons that `states` are for, if the layer's radius depends on
    /// feature state.
    void updatePolygonRadii(const FeatureStates&, const GeometryTileLayer&, const std::string& layerID);

    /// The zoom the bucket is built at.
    const float zoom;

    /// The heatmap-radius of each layer, with heatmap-geometry-mode polygon.
    std::map<std::string, PossiblyEvaluatedPropertyValue<float>> polygonRadiusValues;

    /// The index in the source layer of each polygon feature that has an id, by that id, to find it
    /// again when its state changes.
    std::map<std::string, std::vector<std::size_t>> polygonFeatures;
};

} // namespace mln
