#pragma once

#include <mln/renderer/layer_tweaker.hpp>
#include <mln/shaders/heatmap_texture_layer_ubo.hpp>
#include <mln/util/mat4.hpp>

#include <optional>
#include <utility>

namespace mln {

class TransformState;

namespace style {
class LayerProperties;
}

/// How a heatmap of lines and polygons is drawn with 3D terrain on: into its textures as on a flat map, seen
/// from the camera's place with all the ground laid down at the height of the lowest, and then onto the
/// screen by finding where in that flat view the ground seen at each pixel lies. So the heat follows every
/// slope, and ground hidden behind a ridge adds nothing in front of it.
struct HeatmapFlatView {
    /// From world pixels to the clip space of the flat view, whatever the height
    mat4 worldToFlat;
    /// From the screen's clip space to that of the flat view, for the ground at a depth
    mat4 screenToFlat;
    /// About the most screen pixels that a pixel of ground spans anywhere in the flat view
    double largestScale = 0;
};

/// The flat view of this frame, or nullopt where the heatmap is drawn straight onto the screen: without
/// terrain, and with heatmap-geometry-mode point, whose kernels stand on the terrain themselves.
std::optional<HeatmapFlatView> heatmapFlatView(const style::LayerProperties&, const PaintParameters&);

/// The flat view for a camera whose matrix from world pixels and meters up to clip space is `worldToClip`, over
/// ground from `heights.first` to `heights.second` meters high, or nullopt where none fits.
std::optional<HeatmapFlatView> heatmapFlatView(const TransformState&,
                                               const mat4& worldToClip,
                                               const std::pair<double, double>& heights);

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
