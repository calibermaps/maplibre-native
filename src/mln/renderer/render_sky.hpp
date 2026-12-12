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

/// Pixels above the view's center where the sky begins: the edge of the ground at native's far
/// plane (TransformState::getFarZ), and never below maplibre-gl-js's horizon (getMercatorSkyHorizon).
double horizon(const TransformState&);

/// The sky as its shader takes it: the device pixels above the horizon at a point (x, y) of the
/// view, from -1 to 1 with y up, are x * line[0] + y * line[1] + line[2].
struct Horizon {
    std::array<float, 3> line;
    float skyHorizonBlend; // device pixels over which the sky turns to the horizon color
};
Horizon horizonLine(const EvaluatedSky&, const TransformState&, float pixelRatio);

} // namespace sky

/// The style's root `sky`, drawn above the horizon before everything else.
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
