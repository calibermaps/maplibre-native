#include <mln/renderer/render_sky.hpp>

#include <mln/gfx/color_mode.hpp>
#include <mln/gfx/context.hpp>
#include <mln/gfx/cull_face_mode.hpp>
#include <mln/gfx/drawable.hpp>
#include <mln/gfx/drawable_builder.hpp>
#include <mln/gfx/shader_registry.hpp>
#include <mln/map/transform_state.hpp>
#include <mln/renderer/layer_group.hpp>
#include <mln/renderer/render_pass.hpp>
#include <mln/shaders/segment.hpp>
#include <mln/shaders/shader_defines.hpp>
#include <mln/shaders/sky_layer_ubo.hpp>
#include <mln/util/constants.hpp>
#include <mln/util/logging.hpp>
#include <mln/math/angles.hpp>
#include <mln/util/projection.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>

namespace mln {

namespace sky {

namespace {

// maplibre-gl-js's limit on the angle to the horizon (maxMercatorHorizonAngle), as in TransformState
const double maxHorizonAngle = util::deg2rad(89.25);

double pixelsPerMeter(const TransformState& state) {
    return 1.0 / Projection::getMetersPerPixelAtLatitude(state.getLatLng().latitude(), state.getZoom());
}

// Pixels above the center to the horizon of a camera at sea level, shortened to stand in for the
// curve of the earth (maplibre-gl-js getMercatorHorizon).
double mercatorHorizon(const TransformState& state) {
    const double pitch = state.getPitch();
    return state.getCameraToCenterDistance() *
           std::min(std::tan(std::numbers::pi / 2 - pitch) * 0.85, std::tan(maxHorizonAngle - pitch));
}

} // namespace

double horizon(const TransformState& state) {
    // maplibre-gl-js getMercatorSkyHorizon puts the sky where its ground ends at its far plane. Native's
    // far plane reaches farther, so the sky begins where native's ground ends.
    const double horizonPixels = mercatorHorizon(state);
    const double pitch = state.getPitch();
    const double sinPitch = std::sin(pitch);
    if (sinPitch <= 1e-6) {
        return horizonPixels;
    }
    const double cosPitch = std::cos(pitch);
    const double cameraToCenter = state.getCameraToCenterDistance();
    const double elevation = state.getCenterAltitude();
    const double groundElevation = std::min({0.0, elevation, state.getLowestGround()});
    const double cameraHeight = cameraToCenter * cosPitch + (elevation - groundElevation) * pixelsPerMeter(state);
    if (cameraHeight <= 0) {
        return horizonPixels;
    }
    // The edge of the ground at native's far plane (TransformState::getFarZ). gl-js puts its sky a pixel
    // past its ground's edge, as it draws the ground over the sky; native leaves the background undrawn
    // on a flat map, so that row would show sky over ground. The sky meets the ground's edge exactly.
    return cameraToCenter * (cosPitch - cameraHeight / state.getFarZ()) / sinPitch;
}

Horizon horizonLine(const EvaluatedSky& evaluated, const TransformState& state, float pixelRatio) {
    // maplibre-gl-js getSkyHorizonUniforms: the horizon is a line through the point `horizon` pixels
    // above the center, turned with the roll, and its normal points up the rolled view.
    // A north orientation other than up turns the whole view as a roll does (TransformState::getProjMatrix),
    // and a flipped viewport turns it upside down.
    const Size size = state.getSize();
    const double roll = state.getRoll() - state.getNorthOrientationAngle();
    const double flip = state.getViewportMode() == ViewportMode::FlippedY ? -1.0 : 1.0;
    const double width = size.width * pixelRatio;
    const double height = size.height * pixelRatio;
    // Padding moves the perspective's center, and the ground's end with it, right by offset x and down
    // by offset y on the screen (TransformState::getCenterOffset, used by getProjMatrix).
    const EdgeInsets insets = state.getEdgeInsets();
    const double offsetX = 0.5 * (insets.left() - insets.right());
    const double offsetY = 0.5 * (insets.top() - insets.bottom());
    const double above = -horizon(state) + std::sin(roll) * offsetX + std::cos(roll) * offsetY * flip;
    return {.line = {{static_cast<float>(-0.5 * width * std::sin(roll)),
                      static_cast<float>(0.5 * height * std::cos(roll) * flip),
                      static_cast<float>(above * pixelRatio)}},
            .skyHorizonBlend = static_cast<float>(evaluated.get<style::SkySkyHorizonBlend>() * height / 2)};
}

} // namespace sky

RenderSky::RenderSky(Immutable<style::Sky::Impl> impl_)
    : impl(std::move(impl_)),
      transitioning(impl->properties.untransitioned()) {}

RenderSky::~RenderSky() = default;

void RenderSky::transition(const TransitionParameters& parameters) {
    transitioning = impl->properties.transitioned(parameters, std::move(transitioning));
}

void RenderSky::evaluate(const PropertyEvaluationParameters& parameters) {
    evaluated = transitioning.evaluate(parameters);
}

bool RenderSky::hasTransition() const {
    return transitioning.hasTransition();
}

const EvaluatedSky& RenderSky::getEvaluated() const {
    return evaluated;
}

void RenderSky::update(gfx::ShaderRegistry& shaders,
                       gfx::Context& context,
                       const TransformState& state,
                       float pixelRatio,
                       UniqueChangeRequestVec& changes) {
    if (!layerGroup) {
        auto shader = context.getGenericShader(shaders, "SkyShader");
        if (!shader) {
            return;
        }
        layerGroup = context.createLayerGroup(SKY_LAYER_INDEX, /*initialCapacity=*/1, "sky", false);
        if (!layerGroup) {
            return;
        }

        // One quad over the whole view, from -1 to 1 (the shader takes it as clip space)
        const std::array<int16_t, 8> corners{{-1, -1, 1, -1, -1, 1, 1, 1}};
        std::vector<uint8_t> vertices(sizeof(corners));
        std::memcpy(vertices.data(), corners.data(), vertices.size());
        SegmentVector segments;
        segments.emplace_back(0, 0, 4, 6);

        auto builder = context.createDrawableBuilder("sky");
        builder->setShader(shader);
        // Drawn first, in the translucent pass under the terrain, at the depth of the bottom layer: what
        // the opaque pass drew in front of it keeps it out.
        builder->setRenderPass(RenderPass::Translucent);
        builder->setEnableDepth(true);
        builder->setDepthType(gfx::DepthMaskType::ReadOnly);
        builder->setColorMode(gfx::ColorMode::alphaBlended());
        builder->setCullFaceMode(gfx::CullFaceMode::disabled());
        builder->setRawVertices(std::move(vertices), 4, gfx::AttributeDataType::Short2);
        builder->setSegments(gfx::Triangles(), {0, 1, 2, 1, 2, 3}, segments.data(), segments.size());
        builder->flush(context);
        auto* group = static_cast<LayerGroup*>(layerGroup.get());
        for (auto& drawable : builder->clearDrawables()) {
            group->addDrawable(std::move(drawable));
        }
        changes.emplace_back(std::make_unique<AddLayerGroupRequest>(layerGroup));
    }

    const sky::Horizon horizon = sky::horizonLine(evaluated, state, pixelRatio);
    const Color skyColor = evaluated.get<style::SkySkyColor>();
    const Color horizonColor = evaluated.get<style::SkyHorizonColor>();
    const shaders::SkyPropsUBO ubo = {.sky_color = {skyColor.r, skyColor.g, skyColor.b, skyColor.a},
                                      .horizon_color = {horizonColor.r, horizonColor.g, horizonColor.b, horizonColor.a},
                                      .horizon_line = {horizon.line[0], horizon.line[1], horizon.line[2], 0.0f},
                                      .sky_horizon_blend = horizon.skyHorizonBlend,
                                      .pad1 = 0.0f,
                                      .pad2 = 0.0f,
                                      .pad3 = 0.0f};
    layerGroup->mutableUniformBuffers().createOrUpdate(shaders::idSkyPropsUBO, &ubo, context);

    // With the horizon out of view (below a pitch of about 60) the pass would discard every fragment
    const bool visible = std::abs(horizon.line[0]) + std::abs(horizon.line[1]) + horizon.line[2] > 0.0f;
    static_cast<LayerGroup&>(*layerGroup).visitDrawables([&](gfx::Drawable& drawable) {
        drawable.setEnabled(visible);
    });
}

void RenderSky::deactivate(UniqueChangeRequestVec& changes) {
    if (layerGroup) {
        changes.emplace_back(std::make_unique<RemoveLayerGroupRequest>(layerGroup));
        layerGroup.reset();
    }
}

} // namespace mln
