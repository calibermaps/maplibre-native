#include <mln/renderer/layers/heatmap_texture_layer_tweaker.hpp>

#include <mln/gfx/context.hpp>
#include <mln/gfx/drawable.hpp>
#include <mln/renderer/layer_group.hpp>
#include <mln/renderer/layers/heatmap_layer_tweaker.hpp>
#include <mln/renderer/paint_parameters.hpp>
#include <mln/renderer/render_terrain.hpp>
#include <mln/renderer/render_tree.hpp>
#include <mln/shaders/heatmap_texture_layer_ubo.hpp>
#include <mln/style/layers/heatmap_layer_properties.hpp>
#include <mln/util/convert.hpp>

namespace mln {

using namespace style;
using namespace shaders;

void HeatmapTextureLayerTweaker::execute(LayerGroupBase& layerGroup, const PaintParameters& parameters) {
    if (layerGroup.empty()) {
        return;
    }

    const auto& evaluated = static_cast<const HeatmapLayerProperties&>(*evaluatedProperties).evaluated;

#ifndef NDEBUG
    const auto label = layerGroup.getName() + "-update-uniforms";
    const auto debugGroup = parameters.encoder->createDebugGroup(label.c_str());
#endif

    propertiesUpdated = false;

    mat4 matrix;
    const auto& size = parameters.renderableSize;
    matrix::ortho(matrix, 0, size.width, size.height, 0, -1, 1);

    // Drawn into a flat view over terrain, the heat is looked up at the ground seen at each pixel, which the
    // terrain's depth gives. The matrix takes that depth from the far plane.
    mat4 groundMatrix;
    matrix::identity(groundMatrix);
    const auto flatView = heatmapFlatView(*evaluatedProperties, parameters);
    if (flatView) {
        groundMatrix = flatView->screenToFlat;
        for (std::size_t row = 0; row < 4; ++row) {
            const double z = groundMatrix[8 + row];
            groundMatrix[8 + row] = z + groundMatrix[12 + row];
            groundMatrix[12 + row] = -z;
        }
        visitLayerGroupDrawables(layerGroup, [&](gfx::Drawable& drawable) {
            drawable.setTexture(parameters.terrain->getDepthTexture(parameters.context), idHeatmapDepthTexture);
        });
    }

    const HeatmapTexturePropsUBO propsUBO = {.matrix = util::cast<float>(matrix),
                                             .opacity = evaluated.get<HeatmapOpacity>(),
                                             .on_ground = flatView ? 1.0f : 0.0f,
                                             .pad1 = 0,
                                             .pad2 = 0,
                                             .ground_matrix = util::cast<float>(groundMatrix)};
    auto& layerUniforms = layerGroup.mutableUniformBuffers();
    layerUniforms.createOrUpdate(idHeatmapTexturePropsUBO, &propsUBO, parameters.context);
}

} // namespace mln
