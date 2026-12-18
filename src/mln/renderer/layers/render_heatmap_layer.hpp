#pragma once

#include <mln/gfx/offscreen_texture.hpp>
#include <mln/renderer/buckets/heatmap_bucket.hpp>
#include <mln/renderer/render_layer.hpp>
#include <mln/style/layers/heatmap_layer_impl.hpp>
#include <mln/style/layers/heatmap_layer_properties.hpp>

#include <optional>

namespace mln {

class HeatmapLayerTweaker;
class HeatmapTextureLayerTweaker;
using HeatmapLayerTweakerPtr = std::shared_ptr<HeatmapLayerTweaker>;
using HeatmapTextureLayerTweakerPtr = std::shared_ptr<HeatmapTextureLayerTweaker>;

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
                                const mat4&,
                                const FeatureState&) const override;
    void updateColorRamp();

    /// Add or remove every render target of the layer, in the order they must render in.
    void activateRenderTargets(bool activate, UniqueChangeRequestVec& changes);

    /// Set up or resize the render targets of the polygon passes, or release them when no tile has polygons.
    /// `screenSize` is in physical pixels.
    void updatePolygonTargets(gfx::Context&,
                              const Size& screenSize,
                              float pixelRatio,
                              std::optional<float> polygonRadius,
                              UniqueChangeRequestVec&);

    /// Build the quads that blur polygon coverage and add it into the density texture.
    void updatePolygonPasses(gfx::Context&, gfx::ShaderRegistry&, float pixelRatio, float polygonRadius);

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

    // With heatmap-geometry-mode polygon, polygon coverage is drawn into coverageTarget, blurred
    // horizontally into blurTarget and vertically into blurredTarget, then added into renderTarget.
    // Polygons are blurred once for the whole layer, at a resolution chosen from the radius.
    RenderTargetPtr coverageTarget;
    RenderTargetPtr blurTarget;
    RenderTargetPtr blurredTarget;
    LayerTweakerPtr coverageTweaker;
};

} // namespace mln
