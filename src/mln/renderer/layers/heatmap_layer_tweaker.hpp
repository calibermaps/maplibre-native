#pragma once

#include <mln/renderer/layer_tweaker.hpp>
#include <mln/shaders/heatmap_texture_layer_ubo.hpp>

namespace mln {

/**
    Heatmap layer specific tweaker
 */
class HeatmapLayerTweaker : public LayerTweaker {
public:
    HeatmapLayerTweaker(std::string id_, Immutable<style::LayerProperties> properties)
        : LayerTweaker(std::move(id_), properties) {}

public:
    ~HeatmapLayerTweaker() override = default;

    void execute(LayerGroupBase&, const PaintParameters&) override;

protected:
    gfx::UniformBufferPtr evaluatedPropsUniformBuffer;

#if MLN_UBO_CONSOLIDATION
    gfx::UniformBufferPtr drawableUniformBuffer;
#endif
};

/**
    Sets the uniforms of a quad that blurs heatmap polygons across the screen or down it
 */
class HeatmapBlurTweaker : public LayerTweaker {
public:
    HeatmapBlurTweaker(std::string id_, Immutable<style::LayerProperties> properties)
        : LayerTweaker(std::move(id_), properties) {}

    ~HeatmapBlurTweaker() override = default;

    void execute(LayerGroupBase&, const PaintParameters&) override;

    /// Set everything but the ground terms, which `execute` sets from the camera
    void setProps(const shaders::HeatmapBlurPropsUBO& props_) { props = props_; }

private:
    shaders::HeatmapBlurPropsUBO props{};
};

} // namespace mln
