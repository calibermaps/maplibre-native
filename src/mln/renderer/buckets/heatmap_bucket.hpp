#pragma once

#include <mln/renderer/bucket.hpp>
#include <mln/renderer/paint_property_binder.hpp>
#include <mln/map/mode.hpp>
#include <mln/tile/geometry_tile_data.hpp>
#include <mln/gfx/vertex_buffer.hpp>
#include <mln/gfx/index_buffer.hpp>
#include <mln/shaders/segment.hpp>
#include <mln/style/layers/heatmap_layer_properties.hpp>

namespace mln {

class BucketParameters;

using HeatmapBinders = PaintPropertyBinders<style::HeatmapPaintProperties::DataDrivenProperties>;
using HeatmapLayoutVertex = gfx::Vertex<TypeList<attributes::pos>>;
using HeatmapTextureLayoutVertex = gfx::Vertex<TypeList<attributes::pos>>;
using HeatmapLineLayoutVertex = gfx::Vertex<TypeList<attributes::segment, attributes::corner>>;
using HeatmapFillLayoutVertex = gfx::Vertex<TypeList<attributes::pos>>;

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

    static HeatmapFillLayoutVertex fillVertex(Point<int16_t> p) { return HeatmapFillLayoutVertex{{{p.x, p.y}}}; }

    /// Whether lines are spread along their length rather than drawn at their vertices, with
    /// heatmap-geometry-mode line or polygon. Polygon outlines are spread too with line.
    bool spreadsLines() const;

    /// Whether polygons are filled over their area, with heatmap-geometry-mode polygon.
    bool fillsPolygons() const;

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

private:
    void addPoints(const GeometryCollection&);
    void addLines(const GeometryCollection&);
    void addLineSegment(Point<int16_t> start, Point<int16_t> end);
    void addPolygons(const GeometryCollection&);
};

} // namespace mln
