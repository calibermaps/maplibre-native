#pragma once

#include <mln/gfx/offscreen_texture.hpp>
#include <mln/renderer/buckets/heatmap_bucket.hpp>
#include <mln/renderer/render_layer.hpp>
#include <mln/style/layers/heatmap_layer_impl.hpp>
#include <mln/style/layers/heatmap_layer_properties.hpp>

#include <atomic>
#include <optional>
#include <vector>

namespace mln {

class HeatmapLayerTweaker;
class HeatmapTextureLayerTweaker;
using HeatmapLayerTweakerPtr = std::shared_ptr<HeatmapLayerTweaker>;
using HeatmapTextureLayerTweakerPtr = std::shared_ptr<HeatmapTextureLayerTweaker>;

/// One of the blurs that a heatmap layer's polygons are drawn with, with heatmap-geometry-mode polygon.
struct HeatmapPolygonBlur {
    /// The radius, in pixels, as a level of its HeatmapPolygonBlurLadder: 0 at 1 px.
    float level;
    /// The radius, in pixels, that the blur spreads polygon edges over.
    float radius;
};

/// The blurs that a heatmap layer's polygons are drawn with in a frame.
struct HeatmapPolygonBlurLadder {
    /// How many levels there are to each doubling of the radius.
    float levelsPerDoubling = HeatmapRadiusLevelsPerDoubling;
    /// One blur for each level, from the smallest radius to the largest.
    std::vector<HeatmapPolygonBlur> blurs;
};

class RenderHeatmapLayer final : public RenderLayer {
public:
    explicit RenderHeatmapLayer(Immutable<style::HeatmapLayer::Impl>);
    ~RenderHeatmapLayer() override;

    void markLayerRenderable(bool willRender, UniqueChangeRequestVec& changes) override;

    // PROTOTYPE, for benchmarks only: read the polygon blur's taps in linearly filtered pairs, as GL
    // JS does since its commit 23445e0.
    static std::atomic<bool> pairedBlurTaps;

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
                                const mat4&,
                                const FeatureState&) const override;
    void updateColorRamp();

    /// Every render target of the layer, in the order they must render in.
    std::vector<RenderTargetPtr> orderedRenderTargets() const;

    /// Add or remove every render target of the layer, in the order they must render in.
    void activateRenderTargets(bool activate, UniqueChangeRequestVec& changes);

    /// Set up or resize the render targets of the polygon blurs, one set for each of `scales`, how
    /// many times smaller than the screen each blur's textures are, and release those of blurs no
    /// longer drawn. `screenSize` is in physical pixels.
    void updatePolygonTargets(gfx::Context&,
                              const Size& screenSize,
                              const std::vector<int>& scales,
                              UniqueChangeRequestVec&);

    /// Build the quads that average and blur each blur's polygon coverage and add it into the density
    /// texture, for the blurs of `ladder`.
    void updatePolygonPasses(gfx::Context&,
                             gfx::ShaderRegistry&,
                             const TransformState&,
                             const PaintParameters&,
                             const HeatmapPolygonBlurLadder& ladder);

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
    gfx::ShaderProgramBasePtr heatmapBlurShader;
    gfx::ShaderProgramBasePtr heatmapTextureShader;
    RenderTargetPtr renderTarget;

    using TextureVertexVector = gfx::VertexVector<HeatmapTextureLayoutVertex>;
    std::shared_ptr<TextureVertexVector> sharedTextureVertices;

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
        RenderTargetPtr area;
        RenderTargetPtr coverage;
        RenderTargetPtr blur;
        RenderTargetPtr blurred;
        // The tweaker of the tile layer group that polygons are drawn into.
        LayerTweakerPtr tweaker;

        // The target that polygons are drawn into.
        const RenderTargetPtr& polygonTarget() const { return area ? area : coverage; }
    };
    std::vector<PolygonBlurTargets> polygonBlurTargets;
};

} // namespace mln
