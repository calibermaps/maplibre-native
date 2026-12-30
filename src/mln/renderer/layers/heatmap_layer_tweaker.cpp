#include <cmath>
#include <mln/util/constants.hpp>
#include <mln/renderer/layers/heatmap_layer_tweaker.hpp>

#include <mln/gfx/context.hpp>
#include <mln/gfx/drawable.hpp>
#include <mln/map/vertical_perspective_projection.hpp>
#include <mln/renderer/layer_group.hpp>
#include <mln/renderer/paint_parameters.hpp>
#include <mln/renderer/render_static_data.hpp>
#include <mln/renderer/render_tree.hpp>
#include <mln/shaders/heatmap_layer_ubo.hpp>
#include <mln/style/layers/heatmap_layer_properties.hpp>
#include <mln/util/convert.hpp>
#include <mln/util/projection.hpp>

#include <array>

#if MLN_RENDER_BACKEND_METAL
#include <mln/shaders/mtl/heatmap.hpp>
#endif

namespace mln {

using namespace style;
using namespace shaders;

void HeatmapLayerTweaker::execute(LayerGroupBase& layerGroup, const PaintParameters& parameters) {
    if (layerGroup.empty()) {
        return;
    }

    auto& context = parameters.context;
    const auto zoom = static_cast<float>(parameters.state.getZoom());
    const auto& evaluated = static_cast<const HeatmapLayerProperties&>(*evaluatedProperties).evaluated;

#if !defined(NDEBUG)
    const auto label = layerGroup.getName() + "-update-uniforms";
    const auto debugGroup = parameters.encoder->createDebugGroup(label.c_str());
#endif

    if (!evaluatedPropsUniformBuffer || propertiesUpdated) {
        const HeatmapEvaluatedPropsUBO evaluatedPropsUBO = {
            .weight = evaluated.get<HeatmapWeight>().constantOr(HeatmapWeight::defaultValue()),
            .radius = evaluated.get<HeatmapRadius>().constantOr(HeatmapRadius::defaultValue()),
            .intensity = evaluated.get<HeatmapIntensity>(),
            .padding = 0};
        parameters.context.emplaceOrUpdateUniformBuffer(evaluatedPropsUniformBuffer, &evaluatedPropsUBO);
        propertiesUpdated = false;
    }
    auto& layerUniforms = layerGroup.mutableUniformBuffers();
    layerUniforms.set(idHeatmapEvaluatedPropsUBO, evaluatedPropsUniformBuffer);

#if MLN_UBO_CONSOLIDATION
    int i = 0;
    std::vector<HeatmapDrawableUBO> drawableUBOVector(layerGroup.getDrawableCount());
    std::vector<ProjectionUBO> projectionUBOVector(layerGroup.getDrawableCount());
#endif

    const double latitudeScale = parameters.state.getProjection().circleRadiusCorrection(parameters.state);
    // Line kernels spread over pixels of ground, which on the globe GL JS measures at the latitude of the map's
    // center: it divides their tile units per pixel by the projection's pixel scale. Point kernels take their
    // scale on the globe from globe_extrude_scale instead.
    const auto pixelScale = static_cast<float>(parameters.state.getProjection().pixelScale(parameters.state));
    visitLayerGroupDrawables(layerGroup, [&](gfx::Drawable& drawable) {
        if (!drawable.getTileID() || !checkTweakDrawable(drawable)) {
            return;
        }

        const UnwrappedTileID tileID = drawable.getTileID()->toUnwrapped();

        auto* binders = static_cast<HeatmapBinders*>(drawable.getBinders());
        const auto* tile = drawable.getRenderTile();
        if (!binders || !tile) {
            assert(false);
            return;
        }

        constexpr bool nearClipped = false;
        constexpr bool inViewportPixelUnits = false;
        const auto projection = getProjectionData(
            tileID, parameters, {0.f, 0.f}, TranslateAnchorType::Viewport, nearClipped, inViewportPixelUnits, drawable);
        const auto& matrix = projection.fallbackMatrix;
#if MLN_UBO_CONSOLIDATION
        projectionUBOVector[i] = toProjectionUBO(projection);
#else
        const auto projectionUBO = toProjectionUBO(projection);
        drawable.mutableUniformBuffers().createOrUpdate(idProjectionUBO, &projectionUBO, context);
#endif

#if MLN_UBO_CONSOLIDATION
        drawableUBOVector[i] = {
#else
        const HeatmapDrawableUBO drawableUBO = {
#endif
            .matrix = util::cast<float>(matrix),
            .extrude_scale = tileID.pixelsToTileUnits(1.0f, zoom) /
                             (drawable.getName() == "heatmap" ? 1.0f : pixelScale),

            .weight_t = std::get<0>(binders->get<HeatmapWeight>()->interpolationFactor(zoom)),
            .radius_t = std::get<0>(binders->get<HeatmapRadius>()->interpolationFactor(zoom)),
            .globe_extrude_scale = globeExtrudeScale(tileID, zoom, latitudeScale)
        };
#if MLN_UBO_CONSOLIDATION
        drawable.setUBOIndex(i++);
#else
        auto& drawableUniforms = drawable.mutableUniformBuffers();
        drawableUniforms.createOrUpdate(idHeatmapDrawableUBO, &drawableUBO, context);
#endif
    });

#if MLN_UBO_CONSOLIDATION
    const size_t drawableUBOVectorSize = sizeof(HeatmapDrawableUBO) * drawableUBOVector.size();
    if (!drawableUniformBuffer || drawableUniformBuffer->getSize() < drawableUBOVectorSize) {
        drawableUniformBuffer = context.createUniformBuffer(
            drawableUBOVector.data(), drawableUBOVectorSize, false, true);
    } else {
        drawableUniformBuffer->update(drawableUBOVector.data(), drawableUBOVectorSize);
    }

    layerUniforms.set(idHeatmapDrawableUBO, drawableUniformBuffer);
    uploadProjectionUBOs(layerUniforms, projectionUBOVector, context);
#endif
}

void HeatmapBlurTweaker::execute(LayerGroupBase& layerGroup, const PaintParameters& parameters) {
    // The ground, as the blur follows it: the map's plane, in pixels at the camera's zoom from the
    // center of the map, projected as the tiles are. A point (x, y) of it lands at clip coordinates
    // H (x, y, 1), with rows for clip x, y and w, and H's inverse takes a point of the screen back.
    const auto& state = parameters.state;
    const auto center = Projection::project(state.getLatLng(LatLng::Unwrapped), state.getScale());
    const mat4& projMatrix = parameters.transformParams.projMatrix;
    const auto proj = [&](const int row, const int column) {
        return projMatrix[column * 4 + row];
    };
    std::array<std::array<double, 3>, 3> h{};
    for (int i = 0; i < 3; ++i) {
        const int row = i == 2 ? 3 : i;
        h[i] = {proj(row, 0), proj(row, 1), proj(row, 0) * center.x + proj(row, 1) * center.y + proj(row, 3)};
    }
    const double det = h[0][0] * (h[1][1] * h[2][2] - h[1][2] * h[2][1]) -
                       h[0][1] * (h[1][0] * h[2][2] - h[1][2] * h[2][0]) +
                       h[0][2] * (h[1][0] * h[2][1] - h[1][1] * h[2][0]);
    props.ground_to_clip = {static_cast<float>(h[0][0]),
                            static_cast<float>(h[0][1]),
                            static_cast<float>(h[1][0]),
                            static_cast<float>(h[1][1])};
    props.ground_to_clip_w = {static_cast<float>(h[2][0]), static_cast<float>(h[2][1])};
    const auto& size = state.getSize();
    props.half_size = {static_cast<float>(size.width) / 2.0f, static_cast<float>(size.height) / 2.0f};
    // The last row of H's inverse, which gives the reciprocal of clip w at a point of the screen. With no
    // inverse it is 0, which the shader takes as off the ground, and does not blur.
    const double scale = det == 0.0 ? 0.0 : 1.0 / det;
    props.clip_to_ground_w = {static_cast<float>((h[1][0] * h[2][1] - h[1][1] * h[2][0]) * scale),
                              static_cast<float>((h[0][1] * h[2][0] - h[0][0] * h[2][1]) * scale),
                              static_cast<float>((h[0][0] * h[1][1] - h[0][1] * h[1][0]) * scale),
                              0.0f};

    props.globe_transition = static_cast<float>(state.getProjectionTransition());
    if (state.isGlobeRendering()) {
        const vec3 eye = state.getGlobeCameraPosition();
        const mat4& clipToGlobe = state.getInverseGlobeViewProjectionMatrix();
        // From the camera to a point of clip space, times the point's w: linear in the point, whatever its w.
        const auto toPoint = [&](const vec4& clip) {
            const vec4 p = matrix::transformMat4(clip, clipToGlobe);
            return vec3{p[0] - eye[0] * p[3], p[1] - eye[1] * p[3], p[2] - eye[2] * p[3]};
        };
        const vec3 middle = toPoint({0, 0, 1, 1});
        const double distance = std::hypot(middle[0], middle[1], middle[2]);
        const auto toFloat = [](const vec3& v, const double divisor) {
            return std::array<float, 3>{static_cast<float>(v[0] / divisor),
                                        static_cast<float>(v[1] / divisor),
                                        static_cast<float>(v[2] / divisor)};
        };
        props.globe_eye = toFloat(eye, 1.0);
        // Worked out here, in double precision: close to the ground it is the small difference of two large numbers.
        props.globe_eye_height = static_cast<float>(eye[0] * eye[0] + eye[1] * eye[1] + eye[2] * eye[2] - 1.0);
        props.globe_ray = toFloat(middle, distance);
        props.globe_ray_x = toFloat(toPoint({1, 0, 0, 0}), distance);
        props.globe_ray_y = toFloat(toPoint({0, 1, 0, 0}), distance);
        props.globe_pixel = static_cast<float>(
            1.0 / VerticalPerspectiveProjection::globeRadiusPixels(Projection::worldSize(state.getScale()),
                                                                   state.getLatLng().latitude()));
    }
    layerGroup.mutableUniformBuffers().createOrUpdate(idHeatmapBlurPropsUBO, &props, parameters.context);
}

} // namespace mln
