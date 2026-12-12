#pragma once

#include <mln/renderer/change_request.hpp>
#include <mln/style/sky_impl.hpp>
#include <mln/util/immutable.hpp>

#include <array>
#include <memory>

namespace mln {

class TransformState;
class TransitionParameters;
class PropertyEvaluationParameters;
class LayerGroupBase;

namespace gfx {
class Context;
class ShaderRegistry;
} // namespace gfx

using TransitioningSky = style::SkyProperties::Unevaluated;
using EvaluatedSky = style::SkyProperties::PossiblyEvaluated;

namespace sky {

/// The depth range maplibre-gl-js gives its fog: the camera to sea level distance, where the fog
/// begins, and its far plane, where the fog is full. Both in pixels of view depth.
struct FogPlanes {
    double nearZ = 0;
    double farZ = 0;
};
FogPlanes fogPlanes(const TransformState&);

/// Pixels above the view's center where the sky begins: the edge of the ground at native's far
/// plane (TransformState::getFarZ), and never below maplibre-gl-js's horizon (getMercatorSkyHorizon).
double horizon(const TransformState&);

/// How much of the fog shows at a pitch: none below 60 degrees, all of it from 70 (the horizon is
/// out of view below that).
double fogOpacity(double pitchRadians);

/// The sky as its shader takes it: the device pixels above the horizon at a point (x, y) of the
/// view, from -1 to 1 with y up, are x * line[0] + y * line[1] + line[2].
struct Horizon {
    std::array<float, 3> line;
    float skyHorizonBlend; // device pixels over which the sky turns to the horizon color
};
Horizon horizonLine(const EvaluatedSky&, const TransformState&, float pixelRatio);

/// The fog over the terrain as its shaders take it: fog depth = ramp[0] - ramp[1] / view depth, 0
/// at the fog's near plane and 1 at its far plane.
struct Fog {
    Color fogColor;
    Color horizonColor;
    std::array<float, 2> ramp{{0.0f, 0.0f}};
    float groundBlend = 1.0f;
    float horizonFogBlend = 1.0f;
    float opacity = 0.0f; // 0 is no fog
};
Fog fog(const EvaluatedSky&, const TransformState&);

} // namespace sky

/// The style's root `sky`: drawn above the horizon before everything else, and the fog the terrain
/// takes from it (RenderTerrain).
class RenderSky {
public:
    explicit RenderSky(Immutable<style::Sky::Impl>);
    ~RenderSky();

    void transition(const TransitionParameters&);
    void evaluate(const PropertyEvaluationParameters&);
    bool hasTransition() const;
    const EvaluatedSky& getEvaluated() const;

    /// Builds the full-view drawable once and sets its uniforms for this view.
    void update(
        gfx::ShaderRegistry&, gfx::Context&, const TransformState&, float pixelRatio, UniqueChangeRequestVec& changes);
    /// Takes the drawable out of the orchestrator, before the sky is dropped.
    void deactivate(UniqueChangeRequestVec& changes);

    Immutable<style::Sky::Impl> impl;

    /// Below every layer and the terrain mesh (RenderTerrain::TERRAIN_LAYER_INDEX).
    static constexpr int32_t SKY_LAYER_INDEX = -2000;

private:
    TransitioningSky transitioning;
    EvaluatedSky evaluated;
    std::shared_ptr<LayerGroupBase> layerGroup;
};

} // namespace mln
