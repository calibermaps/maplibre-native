#include <mln/renderer/layers/render_heatmap_layer.hpp>
#include <mln/renderer/buckets/heatmap_bucket.hpp>
#include <mln/renderer/render_tile.hpp>
#include <mln/renderer/paint_parameters.hpp>
#include <mln/renderer/render_static_data.hpp>
#include <mln/tile/tile.hpp>
#include <mln/style/layers/heatmap_layer_impl.hpp>
#include <mln/geometry/feature_index.hpp>
#include <mln/gfx/context.hpp>
#include <mln/gfx/cull_face_mode.hpp>
#include <mln/gfx/render_pass.hpp>
#include <mln/util/math.hpp>
#include <mln/util/intersection_tests.hpp>
#include <mln/util/projection.hpp>

#include <mln/renderer/layers/heatmap_layer_tweaker.hpp>
#include <mln/renderer/layers/heatmap_texture_layer_tweaker.hpp>
#include <mln/renderer/layer_group.hpp>
#include <mln/renderer/render_target.hpp>
#include <mln/shaders/heatmap_layer_ubo.hpp>
#include <mln/shaders/heatmap_texture_layer_ubo.hpp>
#include <mln/renderer/update_parameters.hpp>
#include <mln/renderer/property_evaluation_parameters.hpp>
#include <mln/shaders/shader_program_base.hpp>
#include <mln/gfx/drawable_builder.hpp>
#include <mln/gfx/shader_group.hpp>
#include <mln/gfx/shader_registry.hpp>
#include <mln/gfx/uniform_buffer.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <unordered_set>

namespace mln {

using namespace style;

namespace {

// The layer index, within the density texture's render target, of the layer group that adds the first
// polygon blur's coverage into it; each later blur has the next. The tiles' points and lines are in
// layer group 0.
constexpr int32_t PolygonCompositeLayerIndex = 1;

inline const HeatmapLayer::Impl& impl_cast(const Immutable<Layer::Impl>& impl) {
    assert(impl->getTypeInfo() == HeatmapLayer::Impl::staticTypeInfo());
    return static_cast<const HeatmapLayer::Impl&>(*impl);
}

} // namespace

RenderHeatmapLayer::RenderHeatmapLayer(Immutable<HeatmapLayer::Impl> _impl)
    : RenderLayer(makeMutable<HeatmapLayerProperties>(std::move(_impl))),
      unevaluated(impl_cast(baseImpl).paint.untransitioned()) {
    styleDependencies = unevaluated.getDependencies();
    colorRamp = std::make_shared<PremultipliedImage>(Size(256, 1));
}

RenderHeatmapLayer::~RenderHeatmapLayer() = default;

void RenderHeatmapLayer::transition(const TransitionParameters& parameters) {
    unevaluated = impl_cast(baseImpl).paint.transitioned(parameters, std::move(unevaluated));
    styleDependencies = unevaluated.getDependencies();
    updateColorRamp();
}

void RenderHeatmapLayer::layerChanged(const TransitionParameters& parameters,
                                      const Immutable<style::Layer::Impl>& impl,
                                      UniqueChangeRequestVec& changes) {
    RenderLayer::layerChanged(parameters, impl, changes);
    textureTweaker.reset();
    for (auto& blur : polygonBlurTargets) {
        blur.tweaker.reset();
    }
}

void RenderHeatmapLayer::layerRemoved(UniqueChangeRequestVec& changes) {
    RenderLayer::layerRemoved(changes);
    activateRenderTargets(false, changes);
}

void RenderHeatmapLayer::evaluate(const PropertyEvaluationParameters& parameters) {
    if (colorRampGlobalState != parameters.globalState) {
        const auto& rampValue = unevaluated.get<HeatmapColor>().getValue();
        const bool rampAffected = (rampValue.getDependencies() & expression::Dependency::GlobalState) &&
                                  expression::globalStateRefsIntersect(rampValue.getGlobalStateRefs(),
                                                                       parameters.changedGlobalStateKeys.get());
        colorRampGlobalState = parameters.globalState;
        if (rampAffected) {
            updateColorRamp();
        }
    }

    const auto previousProperties = staticImmutableCast<HeatmapLayerProperties>(evaluatedProperties);
    auto properties = makeMutable<HeatmapLayerProperties>(
        staticImmutableCast<HeatmapLayer::Impl>(baseImpl),
        unevaluated.evaluate(parameters, previousProperties->evaluated));

    passes = (properties->evaluated.get<style::HeatmapOpacity>() > 0) ? (RenderPass::Translucent | RenderPass::Pass3D)
                                                                      : RenderPass::None;
    properties->renderPasses = mln::underlying_type(passes);
    evaluatedProperties = std::move(properties);

    if (layerTweaker) {
        layerTweaker->updateProperties(evaluatedProperties);
    }
    if (textureTweaker) {
        textureTweaker->updateProperties(evaluatedProperties);
    }
    for (const auto& blur : polygonBlurTargets) {
        if (blur.tweaker) {
            blur.tweaker->updateProperties(evaluatedProperties);
        }
    }
}

bool RenderHeatmapLayer::hasTransition() const {
    return unevaluated.hasTransition();
}

bool RenderHeatmapLayer::hasCrossfade() const {
    return false;
}

void RenderHeatmapLayer::updateColorRamp() {
    if (colorRamp) {
        auto colorValue = unevaluated.get<HeatmapColor>().getValue();
        if (colorValue.isUndefined()) {
            colorValue = HeatmapLayer::getDefaultHeatmapColor();
        }

        applyColorRamp(colorValue, *colorRamp, colorRampGlobalState.get());
    }
}

// As in GL JS: with heatmap-geometry-mode polygon a polygon is hit anywhere inside it, with line or
// polygon a line or polygon outline anywhere within its radius, since its heat spreads that far, and
// otherwise a feature within the radius of a vertex.
bool RenderHeatmapLayer::queryIntersectsFeature(const GeometryCoordinates& queryGeometry,
                                                const GeometryTileFeature& feature,
                                                const float zoom,
                                                const TransformState&,
                                                const float pixelsToTileUnits,
                                                const TileProjector&,
                                                const FeatureState& featureState) const {
    const auto& evaluated = static_cast<const HeatmapLayerProperties&>(*evaluatedProperties).evaluated;
    const float radius = std::abs(evaluated.evaluate<style::HeatmapRadius>(zoom, feature, featureState)) *
                         pixelsToTileUnits;
    const auto mode = impl_cast(baseImpl).geometryMode();
    const auto type = feature.getType();
    const auto& geometry = feature.getGeometries();
    if (mode == HeatmapGeometryModeType::Polygon && type == FeatureType::Polygon &&
        util::polygonIntersectsMultiPolygon(queryGeometry, geometry)) {
        return true;
    }
    if (mode != HeatmapGeometryModeType::Point && type != FeatureType::Point) {
        return util::polygonIntersectsBufferedMultiLine(queryGeometry, geometry, radius);
    }
    for (const auto& ring : geometry) {
        for (const auto& point : ring) {
            if (util::polygonIntersectsBufferedPoint(queryGeometry, point, radius)) {
                return true;
            }
        }
    }
    return false;
}

namespace {
void activateRenderTarget(const RenderTargetPtr& renderTarget_, bool activate, UniqueChangeRequestVec& changes) {
    if (renderTarget_) {
        if (activate) {
            // The RenderTree has determined this render target should be included in the renderable set for a frame
            changes.emplace_back(std::make_unique<AddRenderTargetRequest>(renderTarget_));
        } else {
            // The RenderTree is informing us we should not render anything
            changes.emplace_back(std::make_unique<RemoveRenderTargetRequest>(renderTarget_));
        }
    }
}
} // namespace

void RenderHeatmapLayer::markLayerRenderable(bool willRender, UniqueChangeRequestVec& changes) {
    RenderLayer::markLayerRenderable(willRender, changes);
    if (!willRender) {
        // A hidden layer draws no polygons: free the blur textures, which update() makes again once it shows.
        releasePolygonTargets(changes);
    }
    activateRenderTargets(willRender, changes);
}

void RenderHeatmapLayer::releasePolygonTargets(UniqueChangeRequestVec& changes) {
    if (polygonBlurTargets.empty() && !groundScaleTarget) {
        return;
    }
    for (const auto& blur : polygonBlurTargets) {
        stats.drawablesRemoved += blur.polygonTarget()->getLayerGroup(0)->getDrawableCount();
        for (const auto* target : blur.targets()) {
            activateRenderTarget(*target, false, changes);
        }
    }
    polygonBlurTargets.clear();
    removePolygonCompositeGroups(0);
    if (groundScaleTarget) {
        stats.drawablesRemoved += groundScaleTarget->getLayerGroup(0)->getDrawableCount();
        activateRenderTarget(groundScaleTarget, false, changes);
        groundScaleTarget.reset();
        groundScaleTweaker.reset();
    }
    polygonPassesStale = true;
}

void RenderHeatmapLayer::removePolygonCompositeGroups(const std::size_t first) {
    for (auto index = PolygonCompositeLayerIndex + static_cast<int32_t>(first);
         renderTarget && renderTarget->getLayerGroup(index);
         ++index) {
        stats.drawablesRemoved += renderTarget->getLayerGroup(index)->getDrawableCount();
        renderTarget->removeLayerGroup(index);
    }
}

std::vector<RenderTargetPtr> RenderHeatmapLayer::orderedRenderTargets() const {
    std::vector<RenderTargetPtr> targets;
    if (groundScaleTarget) {
        targets.push_back(groundScaleTarget);
    }
    for (const auto& blur : polygonBlurTargets) {
        for (const auto* target : blur.targets()) {
            if (*target) {
                targets.push_back(*target);
            }
        }
    }
    if (renderTarget) {
        targets.push_back(renderTarget);
    }
    return targets;
}

void RenderHeatmapLayer::activateRenderTargets(bool activate, UniqueChangeRequestVec& changes) {
    // Render targets render in the order they were added. The ground scale goes first, which the
    // polygon blurs read. Each polygon blur's passes read the one before and the last adds into the
    // density texture, so they go next, in order, and the density texture's target last. Removing them all first puts
    // them back in that order.
    const auto targets = orderedRenderTargets();
    for (const auto& target : targets) {
        activateRenderTarget(target, false, changes);
    }
    if (activate) {
        for (const auto& target : targets) {
            activateRenderTarget(target, true, changes);
        }
    }
}

std::size_t RenderHeatmapLayer::removeTile(RenderPass renderPass, const OverscaledTileID& tileID) {
    std::size_t count = 0;
    const auto remove = [&](const RenderTargetPtr& target) {
        if (auto* tileLayerGroup = target ? static_cast<TileLayerGroup*>(target->getLayerGroup(0).get()) : nullptr) {
            count += tileLayerGroup->removeDrawables(renderPass, tileID).size();
        }
    };
    remove(renderTarget);
    remove(groundScaleTarget);
    for (const auto& blur : polygonBlurTargets) {
        remove(blur.polygonTarget());
    }
    stats.drawablesRemoved += count;
    return count;
}

std::size_t RenderHeatmapLayer::removeAllDrawables() {
    auto removed = RenderLayer::removeAllDrawables();
    const auto clear = [&](const RenderTargetPtr& target, const int32_t groupIndex) {
        if (const auto group = target ? target->getLayerGroup(groupIndex) : nullptr) {
            const auto count = group->getDrawableCount();
            removed += count;
            stats.drawablesRemoved += count;
            group->clearDrawables();
        }
    };
    clear(renderTarget, 0);
    clear(groundScaleTarget, 0);
    for (auto index = PolygonCompositeLayerIndex; renderTarget && renderTarget->getLayerGroup(index); ++index) {
        clear(renderTarget, index);
    }
    for (const auto& blur : polygonBlurTargets) {
        for (const auto* target : blur.targets()) {
            clear(*target, 0);
        }
    }
    polygonPassesStale = true;
    return removed;
}

namespace {

constexpr auto HeatmapShaderGroupName = "HeatmapShader";
constexpr auto HeatmapLineShaderGroupName = "HeatmapLineShader";
constexpr auto HeatmapFillShaderGroupName = "HeatmapFillShader";
constexpr auto HeatmapTextureShaderGroupName = "HeatmapTextureShader";
constexpr auto HeatmapBlurShaderGroupName = "HeatmapBlurShader";
constexpr auto HeatmapScaleShaderGroupName = "HeatmapScaleShader";

// How many times smaller than the screen, in physical pixels, the ground scale texture is, as in GL JS.
// The scale changes slowly across the screen, and the blur reads it with linear filtering.
constexpr int GroundScaleTextureScale = 4;

// The cells along each side of the grid that a tile's ground is drawn into the ground scale texture
// with. On 3D terrain the grid follows the ground, and the scale is that of the slope of each cell.
constexpr int GroundScaleGridCells = 32;

// The spread of the polygon blur in texels of its own textures. Their size is chosen from the radius
// so that the blur always spans about this many texels, which keeps its cost the same at every
// radius; the coverage is smooth enough at that point for a coarser texture to lose nothing.
constexpr float PolygonBlurTexels = 3.0f;

// How many times smaller than the screen, in physical pixels, the density texture is with
// heatmap-geometry-mode line or polygon, as in GL JS: fine enough that lines and polygon edges stay
// sharp when the radius is small. With point it is half the screen's size in logical pixels.
constexpr int GeometryDensityScale = 2;

// The finest the polygon textures get, as a fraction of the screen: that of the density texture.
constexpr int PolygonMinScale = GeometryDensityScale;

// The coarsest the polygon textures get, as a fraction of the screen, unless the blur needs coarser.
constexpr int PolygonMaxScale = 16;

// The largest ratio, across and down, between the texture polygons are drawn into and the blur's own
// texture. Polygons are drawn at GeometryDensityScale, or at most this many times finer than the blur's
// texture, and averaged down to it. A polygon narrower than one blur texel then adds the part of the
// texel it covers, rather than all of it or none depending on where the texels fall, which would make
// its heat change as the map moves.
constexpr int MaxPolygonAreaRatio = 8;

// The widest spread, in texels, that the blur shader reaches 3 sigma for: it reaches at most
// PolygonMaxBlurReach texels to each side. Past this the polygon textures get coarser rather than the
// blur getting cut short.
constexpr float PolygonMaxBlurTexels = 10.0f;

// The most texels to each side that the blur shader samples.
constexpr int PolygonMaxBlurReach = 32;

// The margin that the polygon textures have around the screen is a multiple of this many texels, as
// in GL JS, so that blurs of nearby radii share sizes and a changing pitch seldom calls for new ones.
constexpr int PolygonMarginStep = 8;

// The most blurs a layer's polygons are drawn with in a frame. Each one draws every polygon again and
// blurs the whole screen, so when the polygons use more levels than this at
// HeatmapRadiusLevelsPerDoubling, they are drawn at levels spaced further apart instead.
constexpr std::size_t MaxPolygonBlurs = 8;

// The most screen pixels that a pixel of ground is taken to span when the polygon textures are
// sized, which keeps a camera at a pitch near the horizon from making them as coarse as the screen.
constexpr float MaxGroundScale = 8.0f;

// The largest constant heatmap-radius, in pixels, that polygons are blurred at: far past any screen,
// where the blur is flat anyway, and small enough that the sizes worked out from it fit an int.
constexpr float MaxConstantPolygonRadius = 1.0e6f;

// Returns a ladder of the one blur at `radius`, which every polygon is drawn with in full.
HeatmapPolygonBlurLadder exactPolygonBlur(const float radius) {
    return {.levelsPerDoubling = HeatmapRadiusLevelsPerDoubling,
            .blurs = {{.level = heatmapRadiusLevel(radius), .radius = radius}}};
}

// Returns the ladder from level `first` to `last`, at `levelsPerDoubling`, with a blur at each level that
// a polygon recorded in `levels` (a HeatmapPolygonRadii bitmask) is drawn into. On a coarser ladder a
// recorded level `k` stands for any radius from level `k - 1` to `k + 1`.
HeatmapPolygonBlurLadder polygonBlurLadder(const uint32_t levels,
                                           const float levelsPerDoubling,
                                           const int first,
                                           const int last) {
    assert(0 <= first && first <= last && last < 64);
    const bool fine = levelsPerDoubling == HeatmapRadiusLevelsPerDoubling;
    const float scale = levelsPerDoubling / HeatmapRadiusLevelsPerDoubling;
    uint64_t used = 0;
    for (uint32_t rest = levels; rest != 0; rest &= rest - 1) {
        const int level = std::countr_zero(rest);
        const int lowest = fine ? level : static_cast<int>(std::floor(static_cast<float>(level - 1) * scale));
        const int highest = fine ? level : static_cast<int>(std::ceil(static_cast<float>(level + 1) * scale));
        for (int rung = lowest; rung <= highest; ++rung) {
            used |= uint64_t{1} << std::clamp(rung, first, last);
        }
    }
    HeatmapPolygonBlurLadder ladder{.levelsPerDoubling = levelsPerDoubling, .blurs = {}};
    for (uint64_t rest = used; rest != 0; rest &= rest - 1) {
        const auto level = static_cast<float>(std::countr_zero(rest));
        ladder.blurs.push_back({.level = level, .radius = std::exp2(level / levelsPerDoubling)});
    }
    return ladder;
}

// Returns about the most screen pixels that a pixel of ground spans anywhere on the screen, at most
// MaxGroundScale: 1 seen from straight above, and under pitch the ratio of the depth of the center to
// that of the bottom of the screen, which is nearer the camera.
float largestGroundScale(const TransformState& state) {
    const double pitch = state.getPitch();
    const double height = state.getSize().height;
    const auto insets = state.getEdgeInsets();
    const double centerY = height / 2.0 + 0.5 * (insets.top() - insets.bottom());
    const double below = std::atan((height - centerY) / state.getCameraToCenterDistance());
    const double scale = std::cos(pitch - below) / (std::cos(pitch) * std::cos(below));
    return std::clamp(static_cast<float>(scale), 1.0f, MaxGroundScale);
}

// Returns how many times smaller than the screen the polygon textures are for a blur of `sigma`
// physical pixels where a pixel of ground spans a pixel of screen: about PolygonBlurTexels texels per
// sigma, and never so fine that the blur shader falls short of 3 sigma where a pixel of ground spans
// `largestScale` pixels of screen. These are the same sizes as in GL JS.
int polygonTextureScale(const float sigma, const float largestScale) {
    const int scale = std::clamp(
        static_cast<int>(std::round(sigma / PolygonBlurTexels)), PolygonMinScale, PolygonMaxScale);
    return std::max(scale, static_cast<int>(std::ceil(sigma * largestScale / PolygonMaxBlurTexels)));
}

// Returns how many times smaller than the screen the texture is that polygons are drawn into before
// they are averaged down to a blur's textures `scale` times smaller than the screen.
int polygonAreaScale(const int scale) {
    return std::max(GeometryDensityScale, (scale + MaxPolygonAreaRatio - 1) / MaxPolygonAreaRatio);
}

// The polygon blur's spread in physical pixels where a pixel of ground spans a pixel of screen: a
// third of the radius, as for the point kernel.
float polygonBlurSigma(const float radius, const float pixelRatio) {
    return radius / 3.0f * pixelRatio;
}

// The size of `size` divided by `scale`, rounded up.
Size scaledSize(const Size& size, const int scale) {
    const auto s = static_cast<uint32_t>(scale);
    return {std::max((size.width + s - 1) / s, 1u), std::max((size.height + s - 1) / s, 1u)};
}

// The sizes of the textures of a blur with texels `scale` times larger than the screen's physical
// pixels, `screenSize`, that reaches `reach` texels to each side, as in GL JS: the screen in the
// middle, and around it a margin of a multiple of PolygonMarginStep texels, at most PolygonMaxBlurReach.
// A texture that polygons are drawn into at a finer scale spans the same part of the plane of the screen.
HeatmapPolygonTextureSizes polygonTextureSizes(const Size& screenSize, const int scale, const float reach) {
    const auto margin = static_cast<uint32_t>(
        std::min(std::ceil(reach / PolygonMarginStep) * PolygonMarginStep, static_cast<float>(PolygonMaxBlurReach)));
    const auto screen = scaledSize(screenSize, scale);
    HeatmapPolygonTextureSizes sizes;
    sizes.scale = scale;
    sizes.size = {screen.width + 2 * margin, screen.height + 2 * margin};
    sizes.screenShare = {static_cast<float>(screen.width) / static_cast<float>(sizes.size.width),
                         static_cast<float>(screen.height) / static_cast<float>(sizes.size.height)};
    if (const int areaScale = polygonAreaScale(scale); areaScale != scale) {
        const auto finer = [&](const uint32_t length, const float share) {
            return static_cast<uint32_t>(
                std::ceil(static_cast<double>(length) / areaScale / static_cast<double>(share)));
        };
        sizes.areaSize = {finer(screenSize.width, sizes.screenShare[0]),
                          finer(screenSize.height, sizes.screenShare[1])};
    }
    return sizes;
}

} // namespace

// As in GL JS: one blur at a constant radius, or at a radius every polygon shares; otherwise blurs at the
// used levels of a fixed ladder, each polygon drawn into the two levels around its radius, spaced
// further apart when more than MaxPolygonBlurs are used. Radii from feature data are held between 1 px
// and `screenLength`; a constant radius between 1 px and MaxConstantPolygonRadius, and NaN draws nothing.
HeatmapPolygonBlurLadder heatmapPolygonBlurs(const PossiblyEvaluatedPropertyValue<float>& radius,
                                             const std::vector<const HeatmapBucket*>& buckets,
                                             const std::string& layerID,
                                             const float screenLength) {
    if (const auto constant = radius.constant()) {
        if (std::isnan(*constant)) {
            return {};
        }
        return exactPolygonBlur(std::clamp(*constant, 1.0f, MaxConstantPolygonRadius));
    }

    float smallest = std::numeric_limits<float>::infinity();
    float largest = -std::numeric_limits<float>::infinity();
    uint32_t levels = 0;
    for (const auto* bucket : buckets) {
        if (const auto it = bucket->polygonRadii.find(layerID); it != bucket->polygonRadii.end()) {
            smallest = std::min(smallest, it->second.min);
            largest = std::max(largest, it->second.max);
            levels |= it->second.levels;
        }
    }
    if (!(smallest <= largest)) {
        return {};
    }

    smallest = std::clamp(smallest, 1.0f, screenLength);
    largest = std::clamp(largest, 1.0f, screenLength);
    if (smallest == largest) {
        return exactPolygonBlur(smallest);
    }

    const auto fineFirst = static_cast<int>(std::floor(heatmapRadiusLevel(smallest)));
    const auto fineLast = static_cast<int>(std::ceil(heatmapRadiusLevel(largest)));
    auto fine = polygonBlurLadder(levels, HeatmapRadiusLevelsPerDoubling, fineFirst, fineLast);
    if (fine.blurs.size() <= MaxPolygonBlurs) {
        return fine;
    }

    // Two fewer than the cap: flooring the first level and ceiling the last can each add one.
    const float levelsPerDoubling = static_cast<float>(MaxPolygonBlurs - 2) / std::log2(largest / smallest);
    const auto first = static_cast<int>(std::floor(levelsPerDoubling * std::log2(smallest)));
    const auto last = std::min(static_cast<int>(std::ceil(levelsPerDoubling * std::log2(largest))),
                               first + static_cast<int>(MaxPolygonBlurs) - 1);
    return polygonBlurLadder(levels, levelsPerDoubling, first, last);
}

using namespace shaders;

void RenderHeatmapLayer::update(gfx::ShaderRegistry& shaders,
                                gfx::Context& context,
                                const TransformState& state,
                                const std::shared_ptr<UpdateParameters>&,
                                const PaintParameters& paintParameters,
                                [[maybe_unused]] const RenderTree& renderTree,
                                UniqueChangeRequestVec& changes) {
    updateProjectionVariant(state);
    if (!renderTiles || renderTiles->empty()) {
        removeAllDrawables();
        // No polygons are drawn: free the blur textures, as when no tile has polygons.
        releasePolygonTargets(changes);
        return;
    }

    const auto& viewportSize = state.getSize();
    const auto pixelRatio = paintParameters.pixelRatio;
    const auto screenSize = Size{static_cast<uint32_t>(std::lround(viewportSize.width * pixelRatio)),
                                 static_cast<uint32_t>(std::lround(viewportSize.height * pixelRatio))};
    const auto size = impl_cast(baseImpl).geometryMode() == HeatmapGeometryModeType::Point
                          ? Size{viewportSize.width / 2, viewportSize.height / 2}
                          : scaledSize(screenSize, GeometryDensityScale);

    // Set up a render target
    if (!renderTarget) {
        renderTarget = context.createRenderTarget(size, gfx::TextureChannelDataType::HalfFloat);
        if (!renderTarget) {
            return;
        }
        activateRenderTarget(renderTarget, isRenderable, changes);

        // Set up tile layer group
        auto tileLayerGroup = context.createTileLayerGroup(0, /*initialCapacity=*/64, getID());
        if (!tileLayerGroup) {
            return;
        }
        renderTarget->addLayerGroup(tileLayerGroup, /*replace=*/true);
        textureTweaker.reset();
    }

    if (renderTarget->getTexture()->getSize() != size) {
        renderTarget->getTexture()->setSize(size);
    }

    auto* tileLayerGroup = static_cast<TileLayerGroup*>(renderTarget->getLayerGroup(0).get());

    if (!heatmapShaderGroup) {
        heatmapShaderGroup = shaders.getShaderGroup(HeatmapShaderGroupName);
    }
    if (!heatmapShaderGroup) {
        removeAllDrawables();
        return;
    }
    if (!heatmapLineShaderGroup) {
        heatmapLineShaderGroup = shaders.getShaderGroup(HeatmapLineShaderGroupName);
    }
    if (!heatmapFillShaderGroup) {
        heatmapFillShaderGroup = shaders.getShaderGroup(HeatmapFillShaderGroupName);
    }

    if (!layerTweaker) {
        layerTweaker = std::make_shared<HeatmapLayerTweaker>(getID(), evaluatedProperties);
        tileLayerGroup->addLayerTweaker(layerTweaker);
    }

    constexpr auto renderPass = RenderPass::Translucent;

    if (!(mln::underlying_type(renderPass) & evaluatedProperties->renderPasses)) {
        return;
    }

    const auto& evaluated = static_cast<const HeatmapLayerProperties&>(*evaluatedProperties).evaluated;

    // While a tile loads, the tile above it is drawn in its place, along with that tile's children
    // that have loaded. Heatmaps add up without a stencil, so as in GL JS, a tile whose parent is
    // drawn is left out until all the parent's children have loaded; otherwise both would count.
    // Here any ancestor counts, not only the direct parent. Only a parent with data for this layer
    // counts: one without draws nothing in their place.
    std::unordered_set<OverscaledTileID> drawnTiles;
    int lowestDrawnZ = std::numeric_limits<int>::max();
    for (const RenderTile& tile : *renderTiles) {
        if (getRenderDataForPass(tile, renderPass)) {
            drawnTiles.insert(tile.getOverscaledTileID());
            lowestDrawnZ = std::min(lowestDrawnZ, static_cast<int>(tile.getOverscaledTileID().overscaledZ));
        }
    }
    // For each render tile, in order, whether a tile above it is drawn in its place.
    std::vector<bool> parentDrawn;
    parentDrawn.reserve(renderTiles->size());
    for (const RenderTile& tile : *renderTiles) {
        const auto& tileID = tile.getOverscaledTileID();
        bool found = false;
        for (int z = tileID.overscaledZ - 1; z >= lowestDrawnZ && !found; --z) {
            found = drawnTiles.contains(tileID.scaledTo(static_cast<uint8_t>(z)));
        }
        parentDrawn.push_back(found);
    }

    // The blurs that polygons are drawn with, from the radii of the polygons of the tiles drawn.
    std::vector<const HeatmapBucket*> polygonBuckets;
    for (std::size_t t = 0; t < renderTiles->size(); ++t) {
        const LayerRenderData* renderData = getRenderDataForPass((*renderTiles)[t], renderPass);
        if (!renderData) {
            continue;
        }
        const auto& bucket = static_cast<const HeatmapBucket&>(*renderData->bucket);
        if (!bucket.fillSegments.empty() && !parentDrawn[t]) {
            polygonBuckets.push_back(&bucket);
        }
    }
    HeatmapPolygonBlurLadder ladder;
    if (!polygonBuckets.empty() && heatmapFillShaderGroup) {
        const auto screenLength = static_cast<float>(std::max(viewportSize.width, viewportSize.height));
        ladder = heatmapPolygonBlurs(evaluated.get<HeatmapRadius>(), polygonBuckets, getID(), screenLength);
    }
    const float largestScale = largestGroundScale(state);
    std::vector<HeatmapPolygonTextureSizes> blurSizes;
    for (const auto& blur : ladder.blurs) {
        const float sigma = polygonBlurSigma(blur.radius, pixelRatio);
        const int scale = polygonTextureScale(sigma, largestScale);
        // The blur reaches 3 sigma where a pixel of ground spans the most of the screen.
        blurSizes.push_back(
            polygonTextureSizes(screenSize, scale, 3.0f * sigma * largestScale / static_cast<float>(scale)));
    }
    updatePolygonTargets(context, blurSizes, screenSize, changes);

    for (const auto& blur : polygonBlurTargets) {
        auto* group = static_cast<TileLayerGroup*>(blur.polygonTarget()->getLayerGroup(0).get());
        stats.drawablesRemoved += group->removeDrawablesIf(
            [&](gfx::Drawable& drawable) { return drawable.getTileID() && !hasRenderTile(*drawable.getTileID()); });
    }
    stats.drawablesRemoved += tileLayerGroup->removeDrawablesIf(
        [&](gfx::Drawable& drawable) { return drawable.getTileID() && !hasRenderTile(*drawable.getTileID()); });

    gfx::ShaderPtr heatmapShader;
    gfx::ShaderPtr heatmapLineShader;
    gfx::ShaderPtr heatmapFillShader;

    // Every drawable adds its kernels into the density texture.
    const auto makeBuilder = [&](const char* name, const gfx::ShaderPtr& shader) {
        auto builder = context.createDrawableBuilder(name);
        builder->setShader(std::static_pointer_cast<gfx::ShaderProgramBase>(shader));
        builder->setEnableDepth(false);
        builder->setColorMode(gfx::ColorMode::additive());
        builder->setCullFaceMode(gfx::CullFaceMode::disabled());
        builder->setRenderPass(renderPass);
        return builder;
    };

    // Points, lines and polygons have binders of their own, and a data-driven property is an
    // attribute only where its binder holds values, so each picks its shader from the properties its
    // binders make uniforms. A tile may have any of them without the others.
    const auto readPaintAttributes = [&](HeatmapBinders& binders, StringIDSetsPair& propertiesAsUniforms) {
        auto vertexAttrs = context.createVertexAttributeArray();
        vertexAttrs->readDataDrivenPaintProperties<HeatmapWeight, HeatmapRadius>(
            binders, evaluated, propertiesAsUniforms, idHeatmapWeightVertexAttribute);
        return vertexAttrs;
    };

    // Whether the group holds drawables for the tile.
    const auto hasDrawables = [&](TileLayerGroup& group, const OverscaledTileID& tileID) {
        bool found = false;
        group.visitDrawables(renderPass, tileID, [&](gfx::Drawable&) { found = true; });
        return found;
    };

    const auto addDrawables = [&](gfx::DrawableBuilder& builder,
                                  const RenderTile& tile,
                                  const LayerRenderData& renderData,
                                  HeatmapBinders& binders,
                                  TileLayerGroup& group,
                                  const LayerTweakerPtr& tweaker) {
        const auto& tileID = tile.getOverscaledTileID();
        builder.flush(context);
        for (auto& drawable : builder.clearDrawables()) {
            drawable->setTileID(tileID);
            drawable->setLayerTweaker(tweaker);
            drawable->setBinders(renderData.bucket, &binders);
            drawable->setRenderTile(renderTilesOwner, &tile);
            group.addDrawable(renderPass, tileID, std::move(drawable));
            ++stats.drawablesAdded;
        }
    };

#if !defined(NDEBUG)
    // Each kind of drawable takes its shader from the first tile's binders, so every tile must agree.
    std::array<std::optional<StringIDSetsPair>, 3> firstUniforms; // points, lines, polygons
    const auto checkUniforms = [&](const std::size_t kind, const StringIDSetsPair& propertiesAsUniforms) {
        if (!firstUniforms[kind]) {
            firstUniforms[kind] = propertiesAsUniforms;
        }
        assert(*firstUniforms[kind] == propertiesAsUniforms);
    };
#endif

    for (const RenderTile& tile : *renderTiles) {
        const auto& tileID = tile.getOverscaledTileID();

        const LayerRenderData* renderData = getRenderDataForPass(tile, renderPass);
        if (!renderData) {
            removeTile(renderPass, tileID);
            continue;
        }

        auto& bucket = static_cast<HeatmapBucket&>(*renderData->bucket);
        const auto vertexCount = bucket.vertices.elements();
        auto& paintPropertyBinders = bucket.paintPropertyBinders.at(getID());

        const auto prevBucketID = getRenderTileBucketID(tileID);
        if (prevBucketID != util::SimpleIdentity::Empty && prevBucketID != bucket.getID()) {
            // This tile was previously set up from a different bucket, drop and re-create any drawables for it.
            removeTile(renderPass, tileID);
        }
        setRenderTileBucketID(tileID, bucket.getID());

        // A drawable produced on a previous style/bucket should not be updated. Points and lines go
        // into the density texture's group and polygons into each blur's own; a group that has
        // none for the tile, or only stale ones, gets them made again. A stale drawable in one group
        // removes the tile from every group, so whether a group still has drawables is checked after.
        const bool updated = updateTile(tileLayerGroup, renderPass, tileID, [&](gfx::Drawable& drawable) {
            return drawable.getLayerTweaker() == layerTweaker;
        });
        polygonsUpdated.clear();
        for (const auto& blur : polygonBlurTargets) {
            auto* group = static_cast<TileLayerGroup*>(blur.polygonTarget()->getLayerGroup(0).get());
            polygonsUpdated.push_back(updateTile(group, renderPass, tileID, [&](gfx::Drawable& drawable) {
                return drawable.getLayerTweaker() == blur.tweaker;
            }));
        }

        if (!(updated && hasDrawables(*tileLayerGroup, tileID))) {
            if (!bucket.segments.empty()) {
                StringIDSetsPair propertiesAsUniforms;
                auto heatmapVertexAttrs = readPaintAttributes(paintPropertyBinders, propertiesAsUniforms);
#if !defined(NDEBUG)
                checkUniforms(0, propertiesAsUniforms);
#endif

                if (!heatmapShader) {
                    heatmapShader = heatmapShaderGroup->getOrCreateShader(
                        context, propertiesAsUniforms, projectionVariant);
                }
                if (heatmapShader) {
                    if (const auto& attr = heatmapVertexAttrs->set(idHeatmapPosVertexAttribute)) {
                        attr->setSharedRawData(bucket.sharedVertices,
                                               offsetof(HeatmapLayoutVertex, a1),
                                               /*vertexOffset=*/0,
                                               sizeof(HeatmapLayoutVertex),
                                               gfx::AttributeDataType::Short2);
                    }

                    auto heatmapBuilder = makeBuilder("heatmap", heatmapShader);
                    heatmapBuilder->setVertexAttributes(std::move(heatmapVertexAttrs));
                    heatmapBuilder->setRawVertices({}, vertexCount, gfx::AttributeDataType::Short2);
                    heatmapBuilder->setSegments(
                        gfx::Triangles(), bucket.sharedTriangles, bucket.segments.data(), bucket.segments.size());
                    addDrawables(
                        *heatmapBuilder, tile, *renderData, paintPropertyBinders, *tileLayerGroup, layerTweaker);
                }
            }

            // Line segments, with heatmap-geometry-mode line or polygon: each one a quad whose shader
            // integrates the point kernel along the segment.
            if (!bucket.lineSegments.empty() && heatmapLineShaderGroup) {
                auto& linePaintPropertyBinders = bucket.linePaintPropertyBinders.at(getID());
                StringIDSetsPair propertiesAsUniforms;
                auto lineVertexAttrs = readPaintAttributes(linePaintPropertyBinders, propertiesAsUniforms);
#if !defined(NDEBUG)
                checkUniforms(1, propertiesAsUniforms);
#endif

                if (!heatmapLineShader) {
                    heatmapLineShader = heatmapLineShaderGroup->getOrCreateShader(
                        context, propertiesAsUniforms, projectionVariant);
                }
                if (heatmapLineShader) {
                    if (const auto& attr = lineVertexAttrs->set(idHeatmapSegmentVertexAttribute)) {
                        attr->setSharedRawData(bucket.sharedLineVertices,
                                               offsetof(HeatmapLineLayoutVertex, a1),
                                               /*vertexOffset=*/0,
                                               sizeof(HeatmapLineLayoutVertex),
                                               gfx::AttributeDataType::Short4);
                    }
                    if (const auto& attr = lineVertexAttrs->set(idHeatmapCornerVertexAttribute)) {
                        attr->setSharedRawData(bucket.sharedLineVertices,
                                               offsetof(HeatmapLineLayoutVertex, a2),
                                               /*vertexOffset=*/0,
                                               sizeof(HeatmapLineLayoutVertex),
                                               gfx::AttributeDataType::Short2);
                    }

                    auto lineBuilder = makeBuilder("heatmapLine", heatmapLineShader);
                    lineBuilder->setVertexAttributes(std::move(lineVertexAttrs));
                    lineBuilder->setRawVertices({}, bucket.lineVertices.elements(), gfx::AttributeDataType::Short4);
                    lineBuilder->setSegments(gfx::Triangles(),
                                             bucket.sharedLineTriangles,
                                             bucket.lineSegments.data(),
                                             bucket.lineSegments.size());
                    addDrawables(
                        *lineBuilder, tile, *renderData, linePaintPropertyBinders, *tileLayerGroup, layerTweaker);
                }
            }
        }

        // Polygon triangles, with heatmap-geometry-mode polygon, once for each blur: their coverage
        // goes into a texture of the blur's own, which is blurred before it is added into the
        // density texture. The fill shader draws each polygon with its share of the blur.
        if (bucket.fillSegments.empty()) {
            continue;
        }
        auto& fillPaintPropertyBinders = bucket.fillPaintPropertyBinders.at(getID());
        for (std::size_t i = 0; i < polygonBlurTargets.size(); ++i) {
            const auto& blur = polygonBlurTargets[i];
            auto& group = static_cast<TileLayerGroup&>(*blur.polygonTarget()->getLayerGroup(0));
            if (polygonsUpdated[i] && hasDrawables(group, tileID)) {
                continue;
            }

            StringIDSetsPair propertiesAsUniforms;
            auto fillVertexAttrs = readPaintAttributes(fillPaintPropertyBinders, propertiesAsUniforms);
#if !defined(NDEBUG)
            checkUniforms(2, propertiesAsUniforms);
#endif
            if (!heatmapFillShader) {
                heatmapFillShader = heatmapFillShaderGroup->getOrCreateShader(
                    context, propertiesAsUniforms, projectionVariant);
            }
            if (!heatmapFillShader) {
                break;
            }

            if (const auto& attr = fillVertexAttrs->set(idHeatmapPosVertexAttribute)) {
                attr->setSharedRawData(bucket.sharedFillVertices,
                                       offsetof(HeatmapFillLayoutVertex, a1),
                                       /*vertexOffset=*/0,
                                       sizeof(HeatmapFillLayoutVertex),
                                       gfx::AttributeDataType::Short2);
            }

            auto fillBuilder = makeBuilder("heatmapFill", heatmapFillShader);
            fillBuilder->setVertexAttributes(std::move(fillVertexAttrs));
            fillBuilder->setRawVertices({}, bucket.fillVertices.elements(), gfx::AttributeDataType::Short2);
            fillBuilder->setSegments(
                gfx::Triangles(), bucket.sharedFillTriangles, bucket.fillSegments.data(), bucket.fillSegments.size());
            addDrawables(*fillBuilder, tile, *renderData, fillPaintPropertyBinders, group, blur.tweaker);
        }
    }

    for (std::size_t t = 0; t < renderTiles->size(); ++t) {
        const auto& tileID = (*renderTiles)[t].get().getOverscaledTileID();
        const bool enabled = !parentDrawn[t];
        const auto enable = [&](gfx::Drawable& drawable) {
            drawable.setEnabled(enabled);
        };
        tileLayerGroup->visitDrawables(renderPass, tileID, enable);
        for (const auto& blur : polygonBlurTargets) {
            static_cast<TileLayerGroup&>(*blur.polygonTarget()->getLayerGroup(0))
                .visitDrawables(renderPass, tileID, enable);
        }
    }

    if (!polygonBlurTargets.empty()) {
        updateGroundScale(context, shaders);
        updatePolygonPasses(context, shaders, paintParameters, ladder);
    }

    // Set up texture layer group
    if (!layerGroup) {
        if (auto layerGroup_ = context.createLayerGroup(layerIndex, /*initialCapacity=*/1, getID())) {
            if (textureTweaker) {
                layerGroup_->addLayerTweaker(textureTweaker);
            }
            setLayerGroup(std::move(layerGroup_), changes);
        } else {
            return;
        }
    }
    if (!textureTweaker) {
        textureTweaker = std::make_shared<HeatmapTextureLayerTweaker>(getID(), evaluatedProperties);
        layerGroup->addLayerTweaker(textureTweaker);
    }

    if (!heatmapTextureShader) {
        heatmapTextureShader = context.getGenericShader(
            shaders, HeatmapTextureShaderGroupName, gfx::ProjectionVariant::Mercator);
    }
    if (!heatmapTextureShader) {
        removeAllDrawables();
        return;
    }

    auto* textureLayerGroup = static_cast<LayerGroup*>(layerGroup.get());
    // TODO: Don't rebuild drawables every time
    textureLayerGroup->clearDrawables();

    ensureTextureQuad();
    const auto textureVertexCount = sharedTextureVertices->elements();

    auto textureVertexAttrs = context.createVertexAttributeArray();
    if (const auto& attr = textureVertexAttrs->set(idHeatmapPosVertexAttribute)) {
        attr->setSharedRawData(sharedTextureVertices,
                               offsetof(HeatmapLayoutVertex, a1),
                               /*vertexOffset=*/0,
                               sizeof(HeatmapLayoutVertex),
                               gfx::AttributeDataType::Short2);
    }

    auto heatmapTextureBuilder = context.createDrawableBuilder("heatmapTexture");
    heatmapTextureBuilder->setShader(heatmapTextureShader);
    heatmapTextureBuilder->setEnableDepth(false);
    heatmapTextureBuilder->setColorMode(gfx::ColorMode::alphaBlended());
    heatmapTextureBuilder->setCullFaceMode(gfx::CullFaceMode::disabled());
    heatmapTextureBuilder->setRenderPass(renderPass);
    heatmapTextureBuilder->setVertexAttributes(std::move(textureVertexAttrs));
    heatmapTextureBuilder->setRawVertices({}, textureVertexCount, gfx::AttributeDataType::Short2);
    heatmapTextureBuilder->setSegments(gfx::Triangles(), quadIndices, segments.data(), segments.size());

    heatmapTextureBuilder->setTexture(renderTarget->getTexture(), idHeatmapImageTexture);

    std::shared_ptr<gfx::Texture2D> texture = context.createTexture2D();
    texture->setImage(colorRamp);
    texture->setSamplerConfiguration({.filter = gfx::TextureFilterType::Linear,
                                      .wrapU = gfx::TextureWrapType::Clamp,
                                      .wrapV = gfx::TextureWrapType::Clamp});
    heatmapTextureBuilder->setTexture(std::move(texture), idHeatmapColorRampTexture);

    heatmapTextureBuilder->flush(context);

    for (auto& drawable : heatmapTextureBuilder->clearDrawables()) {
        drawable->setLayerTweaker(textureTweaker);
        textureLayerGroup->addDrawable(std::move(drawable));
        ++stats.drawablesAdded;
    }
}

void RenderHeatmapLayer::ensureTextureQuad() {
    if (!sharedTextureVertices) {
        sharedTextureVertices = std::make_shared<TextureVertexVector>(RenderStaticData::heatmapTextureVertices());
    }
    if (segments.empty()) {
        segments = RenderStaticData::heatmapTextureSegments();
    }
    if (!quadIndices) {
        quadIndices = std::make_shared<gfx::IndexVector<gfx::Triangles>>(RenderStaticData::quadTriangleIndices());
    }
}

void RenderHeatmapLayer::updatePolygonTargets(gfx::Context& context,
                                              const std::vector<HeatmapPolygonTextureSizes>& sizes,
                                              const Size& screenSize,
                                              UniqueChangeRequestVec& changes) {
    if (sizes.empty()) {
        releasePolygonTargets(changes);
        return;
    }

    bool changed = false;
    const auto groundScaleSize = scaledSize(screenSize, GroundScaleTextureScale);
    if (!groundScaleTarget) {
        groundScaleTarget = context.createRenderTarget(groundScaleSize, gfx::TextureChannelDataType::HalfFloat);
        auto group = groundScaleTarget ? context.createTileLayerGroup(0, /*initialCapacity=*/64, getID()) : nullptr;
        if (!group) {
            groundScaleTarget.reset();
            return;
        }
        groundScaleTweaker = std::make_shared<HeatmapLayerTweaker>(getID(), evaluatedProperties);
        group->addLayerTweaker(groundScaleTweaker);
        groundScaleTarget->addLayerGroup(group, /*replace=*/true);
        groundScaleTarget->getTexture()->setSamplerConfiguration({.filter = gfx::TextureFilterType::Linear,
                                                                  .wrapU = gfx::TextureWrapType::Clamp,
                                                                  .wrapV = gfx::TextureWrapType::Clamp});
        changed = true;
    } else if (groundScaleTarget->getTexture()->getSize() != groundScaleSize) {
        groundScaleTarget->getTexture()->setSize(groundScaleSize);
        polygonPassesStale = true;
    }
    const auto release = [&](const PolygonBlurTargets& blur) {
        for (const auto* target : blur.targets()) {
            activateRenderTarget(*target, false, changes);
        }
        stats.drawablesRemoved += blur.polygonTarget()->getLayerGroup(0)->getDrawableCount();
        changed = true;
    };

    // A blur whose polygons are drawn at the blur's own size has no area texture, and polygons are
    // drawn straight into its coverage texture; one that gains or loses it is made again.
    for (std::size_t i = 0; i < polygonBlurTargets.size(); ++i) {
        if (i >= sizes.size() || !sizes[i].areaSize.isEmpty() != static_cast<bool>(polygonBlurTargets[i].area)) {
            std::for_each(
                polygonBlurTargets.begin() + static_cast<std::ptrdiff_t>(i), polygonBlurTargets.end(), release);
            polygonBlurTargets.resize(i);
            break;
        }
    }

    while (polygonBlurTargets.size() < sizes.size()) {
        const auto& sized = sizes[polygonBlurTargets.size()];

        PolygonBlurTargets blur;
        if (!sized.areaSize.isEmpty()) {
            blur.area = context.createRenderTarget(sized.areaSize, gfx::TextureChannelDataType::HalfFloat);
        }
        blur.coverage = context.createRenderTarget(sized.size, gfx::TextureChannelDataType::HalfFloat);
        blur.blur = context.createRenderTarget(sized.size, gfx::TextureChannelDataType::HalfFloat);
        blur.blurred = context.createRenderTarget(sized.size, gfx::TextureChannelDataType::HalfFloat);
        if ((!sized.areaSize.isEmpty() && !blur.area) || !blur.coverage || !blur.blur || !blur.blurred) {
            break;
        }

        // Polygons are drawn into a tile layer group; each later pass is one quad in a group of its own.
        bool created = true;
        for (const auto* targetPtr : blur.targets()) {
            const auto& target = *targetPtr;
            if (!target) {
                continue;
            }
            LayerGroupBasePtr group;
            if (target == blur.polygonTarget()) {
                group = context.createTileLayerGroup(0, /*initialCapacity=*/64, getID());
            } else {
                group = context.createLayerGroup(0, /*initialCapacity=*/1, getID());
            }
            if (!group) {
                created = false;
                break;
            }
            target->addLayerGroup(group, /*replace=*/true);

            // The passes sample past the edges of the textures and between their texels.
            target->getTexture()->setSamplerConfiguration({.filter = gfx::TextureFilterType::Linear,
                                                           .wrapU = gfx::TextureWrapType::Clamp,
                                                           .wrapV = gfx::TextureWrapType::Clamp});
        }
        if (!created) {
            break;
        }

        polygonBlurTargets.push_back(std::move(blur));
        changed = true;
    }

    for (std::size_t i = 0; i < polygonBlurTargets.size(); ++i) {
        auto& blur = polygonBlurTargets[i];
        const auto& sized = sizes[i];
        blur.scale = sized.scale;
        if (blur.screenShare != sized.screenShare) {
            blur.screenShare = sized.screenShare;
            polygonPassesStale = true;
        }
        if (blur.area && blur.area->getTexture()->getSize() != sized.areaSize) {
            blur.area->getTexture()->setSize(sized.areaSize);
            polygonPassesStale = true;
        }
        for (const auto& target : {blur.coverage, blur.blur, blur.blurred}) {
            if (target->getTexture()->getSize() != sized.size) {
                target->getTexture()->setSize(sized.size);
                polygonPassesStale = true;
            }
        }
        if (!blur.tweaker) {
            blur.tweaker = std::make_shared<HeatmapLayerTweaker>(getID(), evaluatedProperties);
            blur.polygonTarget()->getLayerGroup(0)->addLayerTweaker(blur.tweaker);
        }
    }

    // The groups that add each blur's result into the density texture, one to each blur, since each
    // reads the screen from the middle of its own textures.
    removePolygonCompositeGroups(polygonBlurTargets.size());
    for (std::size_t i = 0; i < polygonBlurTargets.size(); ++i) {
        const auto index = PolygonCompositeLayerIndex + static_cast<int32_t>(i);
        if (!renderTarget->getLayerGroup(index)) {
            if (auto group = context.createLayerGroup(index, /*initialCapacity=*/1, getID())) {
                renderTarget->addLayerGroup(group, /*replace=*/true);
            }
        }
    }

    if (changed) {
        // A pass's quad is made for its source's texture, which a backend may make again at a new size.
        polygonPassesStale = true;
        activateRenderTargets(isRenderable, changes);
    }
}

void RenderHeatmapLayer::ensureGroundScaleMeshes() {
    if (groundScaleMeshes[0].vertices) {
        return;
    }
    // Grids GroundScaleGridCells cells across and `rows` down, from tile coordinate `top` down to `bottom`. The
    // quads past the edges of the world span the part of the 16-bit range of tile coordinates that lies past
    // their edge, about four tiles, short of the two coordinates that mark a vertex at a pole.
    const auto makeGrid = [](const int top, const int bottom, const int rows) {
        constexpr int cells = GroundScaleGridCells;
        GroundScaleMesh mesh;
        mesh.vertices = std::make_shared<TextureVertexVector>();
        mesh.indices = std::make_shared<gfx::IndexVector<gfx::Triangles>>();
        for (int row = 0; row <= rows; ++row) {
            for (int column = 0; column <= cells; ++column) {
                mesh.vertices->emplace_back(
                    HeatmapBucket::textureVertex({static_cast<int16_t>(util::EXTENT * column / cells),
                                                  static_cast<int16_t>(top + (bottom - top) * row / rows)}));
            }
        }
        for (int row = 0; row < rows; ++row) {
            for (int column = 0; column < cells; ++column) {
                const auto corner = static_cast<uint16_t>(row * (cells + 1) + column);
                const auto below = static_cast<uint16_t>(corner + cells + 1);
                mesh.indices->emplace_back(corner, static_cast<uint16_t>(corner + 1), below);
                mesh.indices->emplace_back(static_cast<uint16_t>(corner + 1), below, static_cast<uint16_t>(below + 1));
            }
        }
        mesh.segments.emplace_back(0, 0, mesh.vertices->elements(), mesh.indices->elements());
        return mesh;
    };
    // On the globe the caps reach the poles instead, from the edge of the tile to vertices at the pole,
    // as the globe's polygons do.
    groundScaleMeshes = {makeGrid(0, static_cast<int>(util::EXTENT), GroundScaleGridCells),
                         makeGrid(-32767, 0, 1),
                         makeGrid(static_cast<int>(util::EXTENT), 32766, 1),
                         makeGrid(-32768, 0, 1),
                         makeGrid(static_cast<int>(util::EXTENT), 32767, 1)};
}

void RenderHeatmapLayer::updateGroundScale(gfx::Context& context, gfx::ShaderRegistry& shaders) {
    if (!groundScaleTarget) {
        return;
    }
    auto& group = static_cast<TileLayerGroup&>(*groundScaleTarget->getLayerGroup(0));
    stats.drawablesRemoved += group.removeDrawablesIf(
        [&](gfx::Drawable& drawable) { return drawable.getTileID() && !hasRenderTile(*drawable.getTileID()); });

    if (!heatmapScaleShaderGroup) {
        heatmapScaleShaderGroup = shaders.getShaderGroup(HeatmapScaleShaderGroupName);
    }
    const auto shader = heatmapScaleShaderGroup
                            ? heatmapScaleShaderGroup->getOrCreateShader(context, {}, projectionVariant)
                            : nullptr;
    if (!shader) {
        return;
    }
    ensureGroundScaleMeshes();

    // Each render tile draws its ground, and a tile on the top or bottom row of the world the ground past
    // that edge too. Where a tile and one above it are both drawn they draw the same ground.
    constexpr auto renderPass = RenderPass::Translucent;
    for (const RenderTile& tile : *renderTiles) {
        const auto& tileID = tile.getOverscaledTileID();
        bool found = false;
        group.visitDrawables(renderPass, tileID, [&](gfx::Drawable&) { found = true; });
        if (found) {
            continue;
        }
        // On the globe, the caps to the poles in place of the quads past the edges of the world.
        const auto lastRow = (1u << tileID.canonical.z) - 1;
        const std::size_t edges = projectionVariant == gfx::ProjectionVariant::Globe ? 3 : 1;
        for (const std::size_t m : {std::size_t{0}, edges, edges + 1}) {
            if ((m == edges && tileID.canonical.y != 0) || (m == edges + 1 && tileID.canonical.y != lastRow)) {
                continue;
            }
            const auto& mesh = groundScaleMeshes[m];
            auto vertexAttrs = context.createVertexAttributeArray();
            if (const auto& attr = vertexAttrs->set(idHeatmapPosVertexAttribute)) {
                attr->setSharedRawData(mesh.vertices,
                                       offsetof(HeatmapTextureLayoutVertex, a1),
                                       /*vertexOffset=*/0,
                                       sizeof(HeatmapTextureLayoutVertex),
                                       gfx::AttributeDataType::Short2);
            }
            auto builder = context.createDrawableBuilder("heatmapScale");
            builder->setShader(std::static_pointer_cast<gfx::ShaderProgramBase>(shader));
            builder->setEnableDepth(false);
            builder->setColorMode(gfx::ColorMode::unblended());
            builder->setCullFaceMode(gfx::CullFaceMode::disabled());
            builder->setRenderPass(renderPass);
            builder->setVertexAttributes(std::move(vertexAttrs));
            builder->setRawVertices({}, mesh.vertices->elements(), gfx::AttributeDataType::Short2);
            builder->setSegments(gfx::Triangles(), mesh.indices, mesh.segments.data(), mesh.segments.size());
            builder->flush(context);
            for (auto& drawable : builder->clearDrawables()) {
                drawable->setTileID(tileID);
                drawable->setLayerTweaker(groundScaleTweaker);
                drawable->setRenderTile(renderTilesOwner, &tile);
                group.addDrawable(renderPass, tileID, std::move(drawable));
                ++stats.drawablesAdded;
            }
        }
    }
}

void RenderHeatmapLayer::updatePolygonPasses(gfx::Context& context,
                                             gfx::ShaderRegistry& shaders,
                                             const PaintParameters& paintParameters,
                                             const HeatmapPolygonBlurLadder& ladder) {
    if (!heatmapBlurShader) {
        heatmapBlurShader = context.getGenericShader(
            shaders, HeatmapBlurShaderGroupName, gfx::ProjectionVariant::Mercator);
    }
    if (!heatmapBlurShader || ladder.blurs.size() != polygonBlurTargets.size()) {
        return;
    }

    ensureTextureQuad();

    if (!groundScaleTarget) {
        return;
    }
    const HeatmapBlurPropsUBO baseProps = {
        .step = {0.0f, 0.0f},
        .sigma = 0.0f,
        .pad1 = 0.0f,
        .axis = {0.0f, 0.0f},
        .ratio = {0.0f, 0.0f},
        .image_share = {1.0f, 1.0f},
        .screen_share = {1.0f, 1.0f},
    };

    // One quad over a pass's target, drawn from `source`.
    const auto addQuad = [&](const RenderTargetPtr& source, LayerGroup& group, const gfx::ColorMode& colorMode) {
        auto vertexAttrs = context.createVertexAttributeArray();
        if (const auto& attr = vertexAttrs->set(idHeatmapPosVertexAttribute)) {
            attr->setSharedRawData(sharedTextureVertices,
                                   offsetof(HeatmapTextureLayoutVertex, a1),
                                   /*vertexOffset=*/0,
                                   sizeof(HeatmapTextureLayoutVertex),
                                   gfx::AttributeDataType::Short2);
        }

        auto builder = context.createDrawableBuilder("heatmapBlur");
        builder->setShader(heatmapBlurShader);
        builder->setEnableDepth(false);
        builder->setColorMode(colorMode);
        builder->setCullFaceMode(gfx::CullFaceMode::disabled());
        builder->setRenderPass(RenderPass::Translucent);
        builder->setVertexAttributes(std::move(vertexAttrs));
        builder->setRawVertices({}, sharedTextureVertices->elements(), gfx::AttributeDataType::Short2);
        builder->setSegments(gfx::Triangles(), quadIndices, segments.data(), segments.size());
        builder->setTexture(source->getTexture(), idHeatmapImageTexture);
        builder->setTexture(groundScaleTarget->getTexture(), idHeatmapScaleTexture);
        builder->flush(context);

        for (auto& drawable : builder->clearDrawables()) {
            group.addDrawable(std::move(drawable));
            ++stats.drawablesAdded;
        }
    };
    // The quads stay from frame to frame, and only their uniforms change, until the targets change.
    const bool rebuild = polygonPassesStale;
    const auto pass = [&](const RenderTargetPtr& source,
                          const RenderTargetPtr& target,
                          const HeatmapBlurPropsUBO& props,
                          const gfx::ColorMode& colorMode) {
        auto& group = static_cast<LayerGroup&>(*target->getLayerGroup(0));
        group.mutableUniformBuffers().createOrUpdate(idHeatmapBlurPropsUBO, &props, context);
        if (rebuild || group.getDrawableCount() == 0) {
            stats.drawablesRemoved += group.getDrawableCount();
            group.clearDrawables();
            addQuad(source, group, colorMode);
        }
    };

    const float pixelRatio = paintParameters.pixelRatio;
    const std::array<float, 2> radiusRange = {ladder.blurs.front().radius, ladder.blurs.back().radius};
    const bool ladderChanged = rebuild || ladder != polygonPassesLadder;
    for (std::size_t i = 0; i < polygonBlurTargets.size(); ++i) {
        const auto& blur = polygonBlurTargets[i];

        // Each polygon is drawn with its share of this blur.
        if (ladderChanged) {
            const HeatmapFillPropsUBO fillProps = {.level = ladder.blurs[i].level,
                                                   .levels_per_doubling = ladder.levelsPerDoubling,
                                                   .radius_range = radiusRange,
                                                   .screen_share = blur.screenShare,
                                                   .pad1 = 0.0f,
                                                   .pad2 = 0.0f};
            blur.polygonTarget()->getLayerGroup(0)->mutableUniformBuffers().createOrUpdate(
                idHeatmapFillPropsUBO, &fillProps, context);
        }

        // Polygons drawn finer than the blur are averaged down to its coverage texture.
        const auto& size = blur.coverage->getTexture()->getSize();
        if (blur.area) {
            const auto& areaSize = blur.area->getTexture()->getSize();
            auto props = baseProps;
            props.ratio = {static_cast<float>(areaSize.width) / static_cast<float>(size.width),
                           static_cast<float>(areaSize.height) / static_cast<float>(size.height)};
            pass(blur.area, blur.coverage, props, gfx::ColorMode::unblended());
        }

        // The coverage is blurred across into the blur texture, then down into the blurred one,
        // with a spread of a third of the radius in pixels of ground. Both cover the screen and the
        // margin around it. The ground scale texture holds how many of its own texels a pixel of
        // ground spans, and each of its texels spans GroundScaleTextureScale physical pixels.
        auto props = baseProps;
        props.screen_share = {1.0f / blur.screenShare[0], 1.0f / blur.screenShare[1]};
        props.sigma = polygonBlurSigma(ladder.blurs[i].radius, pixelRatio) / static_cast<float>(blur.scale) *
                      static_cast<float>(GroundScaleTextureScale) / pixelRatio;
        props.step = {1.0f / static_cast<float>(size.width), 0.0f};
        props.axis = {1.0f, 0.0f};
        pass(blur.coverage, blur.blur, props, gfx::ColorMode::unblended());
        props.step = {0.0f, 1.0f / static_cast<float>(size.height)};
        props.axis = {0.0f, 1.0f};
        pass(blur.blur, blur.blurred, props, gfx::ColorMode::unblended());
    }

    // Each blur's result is added into the density texture with one filtered sample per texel, from
    // the middle of its textures, where the screen is.
    for (std::size_t i = 0; i < polygonBlurTargets.size(); ++i) {
        const auto& blur = polygonBlurTargets[i];
        auto* group = static_cast<LayerGroup*>(
            renderTarget->getLayerGroup(PolygonCompositeLayerIndex + static_cast<int32_t>(i)).get());
        if (!group) {
            continue;
        }
        auto props = baseProps;
        props.image_share = blur.screenShare;
        group->mutableUniformBuffers().createOrUpdate(idHeatmapBlurPropsUBO, &props, context);
        if (rebuild || group->getDrawableCount() == 0) {
            stats.drawablesRemoved += group->getDrawableCount();
            group->clearDrawables();
            addQuad(blur.blurred, *group, gfx::ColorMode::additive());
        }
    }
    polygonPassesStale = false;
    polygonPassesLadder = ladder;
}

} // namespace mln
