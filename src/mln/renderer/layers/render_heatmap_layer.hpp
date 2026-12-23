#pragma once

#include <mln/gfx/offscreen_texture.hpp>
#include <mln/renderer/buckets/heatmap_bucket.hpp>
#include <mln/renderer/render_layer.hpp>
#include <mln/style/layers/heatmap_layer_impl.hpp>
#include <mln/style/layers/heatmap_layer_properties.hpp>

#include <array>
#include <optional>
#include <string>
#include <vector>

namespace mln {

class HeatmapLayerTweaker;
class HeatmapTextureLayerTweaker;
using HeatmapLayerTweakerPtr = std::shared_ptr<HeatmapLayerTweaker>;
using HeatmapTextureLayerTweakerPtr = std::shared_ptr<HeatmapTextureLayerTweaker>;

/// One of the blurs that a heatmap layer's polygons are drawn with, with heatmap-geometry-mode polygon.
struct HeatmapPolygonBlur {
    /// The radius, in pixels, as a level of its HeatmapPolygonBlurLadder: 0 at 1 px.
    float level = 0.0f;
    /// The radius, in pixels, that the blur spreads polygon edges over.
    float radius = 0.0f;

    bool operator==(const HeatmapPolygonBlur&) const = default;
};

/// The blurs that a heatmap layer's polygons are drawn with in a frame.
struct HeatmapPolygonBlurLadder {
    /// How many levels there are to each doubling of the radius.
    float levelsPerDoubling = HeatmapRadiusLevelsPerDoubling;
    /// One blur for each level, from the smallest radius to the largest.
    std::vector<HeatmapPolygonBlur> blurs;

    bool operator==(const HeatmapPolygonBlurLadder&) const = default;
};

/// The sizes of the textures of one heatmap polygon blur. They hold the screen in their middle and
/// around it a margin as wide as the blur reaches, so that what lies just past an edge of the screen
/// spreads onto it.
struct HeatmapPolygonTextureSizes {
    /// How many times larger than the screen's physical pixels the coverage and blur textures' texels are.
    int scale = 0;
    /// The size of the coverage and blur textures, margin included.
    Size size;
    /// The size of the texture that polygons are drawn into before they are averaged down to the
    /// coverage texture, or empty where they are drawn straight into it.
    Size areaSize;
    /// The part of each texture's width and height that the screen takes up.
    std::array<float, 2> screenShare{1.0f, 1.0f};
};

/// Returns the blurs that a heatmap layer's polygons are drawn with, with heatmap-geometry-mode polygon,
/// from `radius` and the radii recorded in `buckets` for the layer `layerID`. `screenLength` is the
/// longer side of the screen in logical pixels.
HeatmapPolygonBlurLadder heatmapPolygonBlurs(const PossiblyEvaluatedPropertyValue<float>& radius,
                                             const std::vector<const HeatmapBucket*>& buckets,
                                             const std::string& layerID,
                                             float screenLength);

class RenderHeatmapLayer final : public RenderLayer {
public:
    explicit RenderHeatmapLayer(Immutable<style::HeatmapLayer::Impl>);
    ~RenderHeatmapLayer() override;

    void markLayerRenderable(bool willRender, UniqueChangeRequestVec& changes) override;

    /// Generate any changes needed by the layer
    void update(gfx::ShaderRegistry&,
                gfx::Context&,
                const TransformState&,
                const std::shared_ptr<UpdateParameters>&,
                const PaintParameters&,
                const RenderTree&,
                UniqueChangeRequestVec&) override;

private:
    void transition(const TransitionParameters&) override;
    void evaluate(const PropertyEvaluationParameters&) override;
    bool hasTransition() const override;
    bool hasCrossfade() const override;
    bool queryIntersectsFeature(const GeometryCoordinates&,
                                const GeometryTileFeature&,
                                float,
                                const TransformState&,
                                float,
                                const TileProjector&,
                                const FeatureState&) const override;
    void updateColorRamp();

    /// Every render target of the layer, in the order they must render in.
    std::vector<RenderTargetPtr> orderedRenderTargets() const;

    /// Add or remove every render target of the layer, in the order they must render in.
    void activateRenderTargets(bool activate, UniqueChangeRequestVec& changes);

    /// Set up or resize the render targets of the polygon blurs, one set for each of `sizes`, and
    /// release those of blurs no longer drawn.
    void updatePolygonTargets(gfx::Context&,
                              const std::vector<HeatmapPolygonTextureSizes>& sizes,
                              const Size& screenSize,
                              UniqueChangeRequestVec&);

    /// Draw the ground of each render tile into the ground scale texture that the polygon blurs follow.
    void updateGroundScale(gfx::Context&, gfx::ShaderRegistry&);

    /// Make the grid and the quads that the ground is drawn into the ground scale texture with, if not made yet.
    void ensureGroundScaleMeshes();

    /// Remove the layer groups that add polygon blurs into the density texture, from the one of blur
    /// `first` on.
    void removePolygonCompositeGroups(std::size_t first);

    /// Set up the quads that average and blur each blur's polygon coverage and add it into the density
    /// texture, for the blurs of `ladder`. They are built again only when the blurs' targets change.
    void updatePolygonPasses(gfx::Context&,
                             gfx::ShaderRegistry&,
                             const PaintParameters&,
                             const HeatmapPolygonBlurLadder& ladder);

    /// Remove and free the render targets of every polygon blur.
    void releasePolygonTargets(UniqueChangeRequestVec&);

    /// Make the vertices, segments and indices of a quad over a whole texture, if not made yet.
    void ensureTextureQuad();

    void layerChanged(const TransitionParameters& parameters,
                      const Immutable<style::Layer::Impl>& impl,
                      UniqueChangeRequestVec& changes) override;

    /// Remove all drawables for the tile from the layer group
    /// @return The number of drawables actually removed.
    std::size_t removeTile(RenderPass, const OverscaledTileID&) override;

    /// Remove all the drawables for tiles
    /// @return The number of drawables actually removed.
    std::size_t removeAllDrawables() override;

    void layerRemoved(UniqueChangeRequestVec&) override;

    // Paint properties
    style::HeatmapPaintProperties::Unevaluated unevaluated;
    std::shared_ptr<PremultipliedImage> colorRamp;
    // The global-state snapshot used to generate the cached color ramp and detect when it needs to be rebuilt.
    std::shared_ptr<const GlobalStateMap> colorRampGlobalState;
    std::unique_ptr<gfx::OffscreenTexture> renderTexture;
    SegmentVector segments;

    gfx::ShaderGroupPtr heatmapShaderGroup;
    gfx::ShaderGroupPtr heatmapLineShaderGroup;
    gfx::ShaderGroupPtr heatmapFillShaderGroup;
    gfx::ShaderGroupPtr heatmapScaleShaderGroup;
    gfx::ShaderProgramBasePtr heatmapBlurShader;
    gfx::ShaderProgramBasePtr heatmapTextureShader;
    RenderTargetPtr renderTarget;

    using TextureVertexVector = gfx::VertexVector<HeatmapTextureLayoutVertex>;
    std::shared_ptr<TextureVertexVector> sharedTextureVertices;
    // The two triangles of every quad over a whole texture, uploaded once.
    std::shared_ptr<gfx::IndexVector<gfx::Triangles>> quadIndices;

    // This is the layer tweaker for applying the off-screen texture to the framebuffer.
    // The inherited layer tweaker is for applying tiles to the off-screen texture.
    LayerTweakerPtr textureTweaker;

    // The render targets of one of the blurs that polygons are drawn with, with heatmap-geometry-mode
    // polygon. Polygons are drawn into `area`, averaged down into `coverage`, blurred across into
    // `blur` and down into `blurred`, then added into renderTarget. A blur whose polygons are drawn at
    // its own size has no `area`, and polygons are drawn straight into `coverage`.
    struct PolygonBlurTargets {
        // How many times smaller than the screen the coverage and blur textures are.
        int scale = 0;
        // The part of each texture's width and height that the screen takes up.
        std::array<float, 2> screenShare{1.0f, 1.0f};
        RenderTargetPtr area;
        RenderTargetPtr coverage;
        RenderTargetPtr blur;
        RenderTargetPtr blurred;
        // The tweaker of the tile layer group that polygons are drawn into.
        LayerTweakerPtr tweaker;

        // The target that polygons are drawn into.
        const RenderTargetPtr& polygonTarget() const { return area ? area : coverage; }

        // Every target of the blur, in the order they render, `area` first and possibly null.
        std::array<const RenderTargetPtr*, 4> targets() const { return {&area, &coverage, &blur, &blurred}; }
    };
    std::vector<PolygonBlurTargets> polygonBlurTargets;

    // How many texels of the texture below a pixel of ground spans across the screen and down it, as in GL
    // JS: the polygon blurs spread over pixels of ground, so they read how wide they are on the screen here.
    // Drawn from the ground of the render tiles, raised onto 3D terrain, before the blurs. It is made with
    // the blurs' targets and freed with them.
    RenderTargetPtr groundScaleTarget;
    LayerTweakerPtr groundScaleTweaker;

    // The ground that is drawn into the ground scale texture: a grid over a tile, the quads that carry the top
    // and bottom rows of tiles on past the north and south edges of the world, where there are no tiles, as far
    // as the blur of a polygon on an edge reaches, and on the globe the caps from them to the poles.
    struct GroundScaleMesh {
        std::shared_ptr<TextureVertexVector> vertices;
        std::shared_ptr<gfx::IndexVector<gfx::Triangles>> indices;
        SegmentVector segments;
    };
    std::array<GroundScaleMesh, 5> groundScaleMeshes;

    // Whether the quads of the polygon passes are to be built again, as when the blurs' targets change.
    bool polygonPassesStale = true;
    // The ladder the polygon passes were last set up for.
    HeatmapPolygonBlurLadder polygonPassesLadder;
    // For each blur, whether a tile's polygon drawables are up to date; kept to save an allocation a tile.
    std::vector<bool> polygonsUpdated;
};

} // namespace mln
