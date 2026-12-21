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
#include <cmath>
#include <limits>
#include <set>
#include <unordered_set>

namespace mln {

using namespace style;

namespace {

// The layer index, within the density texture's render target, of the layer group that adds the
// blurred polygon coverage into it. The tiles' points and lines are in layer group 0.
constexpr int32_t PolygonCompositeLayerIndex = 1;

inline const HeatmapLayer::Impl& impl_cast(const Immutable<Layer::Impl>& impl) {
    assert(impl->getTypeInfo() == HeatmapLayer::Impl::staticTypeInfo());
    return static_cast<const HeatmapLayer::Impl&>(*impl);
}

} // namespace

std::atomic<bool> RenderHeatmapLayer::pairedBlurTaps{false};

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

bool RenderHeatmapLayer::queryIntersectsFeature(const GeometryCoordinates& queryGeometry,
                                                const GeometryTileFeature& feature,
                                                const float zoom,
                                                const TransformState&,
                                                const float pixelsToTileUnits,
                                                const mat4&,
                                                const FeatureState&) const {
    (void)queryGeometry;
    (void)feature;
    (void)zoom;
    (void)pixelsToTileUnits;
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
    activateRenderTargets(willRender, changes);
}

std::vector<RenderTargetPtr> RenderHeatmapLayer::orderedRenderTargets() const {
    std::vector<RenderTargetPtr> targets;
    for (const auto& blur : polygonBlurTargets) {
        for (const auto& target : {blur.area, blur.coverage, blur.blur, blur.blurred}) {
            if (target) {
                targets.push_back(target);
            }
        }
    }
    if (renderTarget) {
        targets.push_back(renderTarget);
    }
    return targets;
}

void RenderHeatmapLayer::activateRenderTargets(bool activate, UniqueChangeRequestVec& changes) {
    // Render targets render in the order they were added. Each polygon blur's passes read the one
    // before and the last adds into the density texture, so they go first, in order, and the density
    // texture's target last. Removing them all first puts them back in that order.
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
    for (const auto& blur : polygonBlurTargets) {
        remove(blur.polygonTarget());
    }
    stats.drawablesRemoved += count;
    return count;
}

std::size_t RenderHeatmapLayer::removeAllDrawables() {
    auto removed = RenderLayer::removeAllDrawables();
    const auto clear = [&](const RenderTargetPtr& target, const int32_t layerIndex) {
        if (const auto& group = target ? target->getLayerGroup(layerIndex) : nullptr) {
            const auto count = group->getDrawableCount();
            removed += count;
            stats.drawablesRemoved += count;
            group->clearDrawables();
        }
    };
    clear(renderTarget, 0);
    clear(renderTarget, PolygonCompositeLayerIndex);
    for (const auto& blur : polygonBlurTargets) {
        for (const auto& target : {blur.area, blur.coverage, blur.blur, blur.blurred}) {
            clear(target, 0);
        }
    }
    return removed;
}

namespace {

constexpr auto HeatmapShaderGroupName = "HeatmapShader";
constexpr auto HeatmapLineShaderGroupName = "HeatmapLineShader";
constexpr auto HeatmapFillShaderGroupName = "HeatmapFillShader";
constexpr auto HeatmapTextureShaderGroupName = "HeatmapTextureShader";
constexpr auto HeatmapBlurShaderGroupName = "HeatmapBlurShader";

// The spread of the polygon blur in texels of its own textures. Their size is chosen from the radius
// so that the blur always spans about this many texels, which keeps its cost the same at every
// radius; the coverage is smooth enough at that point for a coarser texture to lose nothing.
constexpr float PolygonBlurTexels = 3.0f;

// How many times smaller than the screen, in physical pixels, the density texture is with
// heatmap-geometry-mode line or polygon, as in GL JS: fine enough that lines and polygon edges stay
// sharp when the radius is small. With point it is half the screen's size in logical pixels.
constexpr int LineDensityScale = 2;

// The finest the polygon textures get, as a fraction of the screen: that of the density texture.
constexpr int PolygonMinScale = LineDensityScale;

// The coarsest the polygon textures get, as a fraction of the screen, unless the blur needs coarser.
constexpr int PolygonMaxScale = 16;

// The most texels, across and down, of the texture polygons are drawn into that one texel of the
// texture they are blurred in spans. Polygons are drawn at LineDensityScale, or as much finer than
// the blur's texture as this allows, and averaged down to it, so that a polygon narrower than a
// texel of the blur's texture adds the part of the texel it covers. Drawn into that texture itself,
// it would add all of a texel or none, depending on where the texels fall, and as they are fixed to
// the screen, its heat would change from frame to frame as the map moved.
constexpr int MaxPolygonAreaRatio = 8;

// The widest spread, in texels, that the blur shader reaches 3 sigma for: it samples at most 32
// texels to each side. Past this the polygon textures get coarser rather than the blur getting cut short.
constexpr float PolygonMaxBlurTexels = 10.0f;

// The most blurs a layer's polygons are drawn with in a frame. Each one draws every polygon again and
// blurs the whole screen, so when the polygons use more levels than this at
// HeatmapRadiusLevelsPerDoubling, they are drawn at levels spaced further apart instead.
constexpr std::size_t MaxPolygonBlurs = 8;

// The most screen pixels that a pixel of ground is taken to span when the polygon textures are
// sized, which keeps a camera at a pitch near the horizon from making them as coarse as the screen.
constexpr float MaxGroundScale = 8.0f;

// Returns a ladder of the one blur at `radius`, which every polygon is drawn with in full.
HeatmapPolygonBlurLadder exactPolygonBlur(const float radius) {
    return {.levelsPerDoubling = HeatmapRadiusLevelsPerDoubling,
            .blurs = {{.level = HeatmapRadiusLevelsPerDoubling * std::log2(radius), .radius = radius}}};
}

// Returns the ladder of `levelsPerDoubling` levels to each doubling that runs from level `first` to
// level `last`, with a blur at each level that a polygon drawn at one of `levels` is drawn into.
// `levels` is a bitmask of the levels at HeatmapRadiusLevelsPerDoubling, as HeatmapPolygonRadii holds
// them, and a level outside the ladder is drawn at its nearer end.
//
// At HeatmapRadiusLevelsPerDoubling the levels are the ones in `levels`. On a coarser ladder, level
// `k` of `levels` stands for radii anywhere between level `k - 1` and level `k + 1`, so it calls for
// every level of the ladder that those radii are drawn into.
HeatmapPolygonBlurLadder polygonBlurLadder(const uint32_t levels,
                                           const float levelsPerDoubling,
                                           const int first,
                                           const int last) {
    const float scale = levelsPerDoubling / HeatmapRadiusLevelsPerDoubling;
    std::set<int> used;
    for (int level = 0; level < 32 && (levels >> level) != 0; ++level) {
        if (!(levels & (1u << level))) {
            continue;
        }
        const int lowest = scale == 1.0f ? level : static_cast<int>(std::floor(static_cast<float>(level - 1) * scale));
        const int highest = scale == 1.0f ? level : static_cast<int>(std::ceil(static_cast<float>(level + 1) * scale));
        for (int rung = lowest; rung <= highest; ++rung) {
            used.insert(std::clamp(rung, first, last));
        }
    }
    HeatmapPolygonBlurLadder ladder{.levelsPerDoubling = levelsPerDoubling, .blurs = {}};
    for (const int level : used) {
        ladder.blurs.push_back(
            {.level = static_cast<float>(level), .radius = std::exp2(static_cast<float>(level) / levelsPerDoubling)});
    }
    return ladder;
}

// Returns the blurs that polygons are drawn with, as in GL JS.
//
// A radius that does not depend on feature properties is a single blur at exactly that radius, as is
// one that does when every polygon in `buckets` has the same radius. Otherwise the polygons are drawn
// at a ladder of fixed radii, HeatmapRadiusLevelsPerDoubling to each doubling from 1 px, and each
// polygon into the two levels around its own radius, so how it looks depends on its radius alone,
// and not on which other polygons are loaded. Only the levels some polygon is drawn into are blurred,
// and if there are more of those than MaxPolygonBlurs, the ladder is spaced further apart, so that the
// smallest radius to the largest spans no more than that many levels.
//
// A radius that depends on feature properties is held between 1 px and the longer side of the screen,
// `screenSize` logical pixels, which keeps an infinite radius from calling for infinitely many levels,
// and a polygon with a radius outside them is blurred as though its radius were the nearer of the
// two. A constant radius is held only at 1 px or more.
HeatmapPolygonBlurLadder polygonBlurs(const PossiblyEvaluatedPropertyValue<float>& radius,
                                      const std::vector<const HeatmapBucket*>& buckets,
                                      const std::string& layerID,
                                      const float screenSize) {
    if (const auto constant = radius.constant()) {
        return exactPolygonBlur(std::max(*constant, 1.0f));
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

    smallest = std::clamp(smallest, 1.0f, screenSize);
    largest = std::clamp(largest, 1.0f, screenSize);
    if (smallest == largest) {
        return exactPolygonBlur(smallest);
    }

    const auto fineFirst = static_cast<int>(std::floor(HeatmapRadiusLevelsPerDoubling * std::log2(smallest)));
    const auto fineLast = static_cast<int>(std::ceil(HeatmapRadiusLevelsPerDoubling * std::log2(largest)));
    auto fine = polygonBlurLadder(levels, HeatmapRadiusLevelsPerDoubling, fineFirst, fineLast);
    if (fine.blurs.size() <= MaxPolygonBlurs) {
        return fine;
    }

    const float levelsPerDoubling = static_cast<float>(MaxPolygonBlurs - 2) / std::log2(largest / smallest);
    const auto first = static_cast<int>(std::floor(levelsPerDoubling * std::log2(smallest)));
    const auto last = std::min(static_cast<int>(std::ceil(levelsPerDoubling * std::log2(largest))),
                               first + static_cast<int>(MaxPolygonBlurs) - 1);
    return polygonBlurLadder(levels, levelsPerDoubling, first, last);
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
// `largestScale` pixels of screen. These are the same sizes as in MapLibre GL JS.
int polygonTextureScale(const float sigma, const float largestScale) {
    const int scale = std::clamp(
        static_cast<int>(std::round(sigma / PolygonBlurTexels)), PolygonMinScale, PolygonMaxScale);
    return std::max(scale, static_cast<int>(std::ceil(sigma * largestScale / PolygonMaxBlurTexels)));
}

// Returns how many times smaller than the screen the texture is that polygons are drawn into before
// they are averaged down to a blur's textures `scale` times smaller than the screen.
int polygonAreaScale(const int scale) {
    return std::max(LineDensityScale, (scale + MaxPolygonAreaRatio - 1) / MaxPolygonAreaRatio);
}

// The polygon blur's spread in physical pixels where a pixel of ground spans a pixel of screen: a
// third of the radius, as for the point kernel.
float polygonBlurSigma(const float radius, const float pixelRatio) {
    return radius / 3.0f * pixelRatio;
}

// The size of `size` divided by `scale`, rounded up.
Size scaledSize(const Size& size, uint32_t scale) {
    return {std::max((size.width + scale - 1) / scale, 1u), std::max((size.height + scale - 1) / scale, 1u)};
}

} // namespace

using namespace shaders;

void RenderHeatmapLayer::update(gfx::ShaderRegistry& shaders,
                                gfx::Context& context,
                                const TransformState& state,
                                const std::shared_ptr<UpdateParameters>&,
                                const PaintParameters& paintParameters,
                                [[maybe_unused]] const RenderTree& renderTree,
                                UniqueChangeRequestVec& changes) {
    if (!renderTiles || renderTiles->empty()) {
        removeAllDrawables();
        return;
    }

    const auto& viewportSize = state.getSize();
    const auto pixelRatio = paintParameters.pixelRatio;
    const auto screenSize = Size{static_cast<uint32_t>(std::lround(viewportSize.width * pixelRatio)),
                                 static_cast<uint32_t>(std::lround(viewportSize.height * pixelRatio))};
    const auto geometryMode = impl_cast(baseImpl)
                                  .layout.evaluate(PropertyEvaluationParameters(static_cast<float>(state.getZoom())))
                                  .get<HeatmapGeometryMode>();
    const auto size = geometryMode == HeatmapGeometryModeType::Point
                          ? Size{viewportSize.width / 2, viewportSize.height / 2}
                          : scaledSize(screenSize, LineDensityScale);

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
    // Only a parent with data for this layer counts: one without draws nothing in their place.
    std::unordered_set<OverscaledTileID> drawnTiles;
    for (const RenderTile& tile : *renderTiles) {
        if (getRenderDataForPass(tile, renderPass)) {
            drawnTiles.insert(tile.getOverscaledTileID());
        }
    }
    const auto parentIsDrawn = [&](const OverscaledTileID& tileID) {
        for (int z = tileID.overscaledZ - 1; z >= 0; --z) {
            if (drawnTiles.contains(tileID.scaledTo(static_cast<uint8_t>(z)))) {
                return true;
            }
        }
        return false;
    };

    // The blurs that polygons are drawn with, from the radii of the polygons of the tiles drawn.
    std::vector<const HeatmapBucket*> polygonBuckets;
    for (const RenderTile& tile : *renderTiles) {
        const LayerRenderData* renderData = getRenderDataForPass(tile, renderPass);
        if (!renderData) {
            continue;
        }
        const auto& bucket = static_cast<const HeatmapBucket&>(*renderData->bucket);
        if (!bucket.fillSegments.empty() && !bucket.buildsEdges && !parentIsDrawn(tile.getOverscaledTileID())) {
            polygonBuckets.push_back(&bucket);
        }
    }
    HeatmapPolygonBlurLadder ladder;
    if (!polygonBuckets.empty() && heatmapFillShaderGroup) {
        const auto screenLength = static_cast<float>(std::max(viewportSize.width, viewportSize.height));
        ladder = polygonBlurs(evaluated.get<HeatmapRadius>(), polygonBuckets, getID(), screenLength);
    }
    const float largestScale = largestGroundScale(state);
    std::vector<int> blurScales;
    for (const auto& blur : ladder.blurs) {
        blurScales.push_back(polygonTextureScale(polygonBlurSigma(blur.radius, pixelRatio), largestScale));
    }
    updatePolygonTargets(context, screenSize, blurScales, changes);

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
    gfx::ShaderPtr heatmapEdgeShader;

    // PROTOTYPE: with the exact polygon algorithm, polygons are drawn solid straight into the density
    // texture: every polygon's share of the one "blur" is all of its weight.
    {
        const HeatmapFillPropsUBO solidFill = {
            .level = 0.0f, .levels_per_doubling = 0.0f, .radius_range = {1.0f, 1.0f}};
        tileLayerGroup->mutableUniformBuffers().createOrUpdate(idHeatmapFillPropsUBO, &solidFill, context);
    }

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
        std::vector<bool> polygonsUpdated;
        for (const auto& blur : polygonBlurTargets) {
            auto* group = static_cast<TileLayerGroup*>(blur.polygonTarget()->getLayerGroup(0).get());
            polygonsUpdated.push_back(updateTile(group, renderPass, tileID, [&](gfx::Drawable& drawable) {
                return drawable.getLayerTweaker() == blur.tweaker;
            }));
        }

        const auto addDrawables = [&](gfx::DrawableBuilder& builder,
                                      HeatmapBinders& binders,
                                      TileLayerGroup& group,
                                      const LayerTweakerPtr& tweaker) {
            builder.flush(context);
            for (auto& drawable : builder.clearDrawables()) {
                drawable->setTileID(tileID);
                drawable->setLayerTweaker(tweaker);
                drawable->setBinders(renderData->bucket, &binders);
                drawable->setRenderTile(renderTilesOwner, &tile);
                group.addDrawable(renderPass, tileID, std::move(drawable));
                ++stats.drawablesAdded;
            }
        };

        if (!(updated && hasDrawables(*tileLayerGroup, tileID))) {
            if (!bucket.segments.empty()) {
                StringIDSetsPair propertiesAsUniforms;
                auto heatmapVertexAttrs = readPaintAttributes(paintPropertyBinders, propertiesAsUniforms);

                if (!heatmapShader) {
                    heatmapShader = heatmapShaderGroup->getOrCreateShader(context, propertiesAsUniforms);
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
                    addDrawables(*heatmapBuilder, paintPropertyBinders, *tileLayerGroup, layerTweaker);
                }
            }

            // Line segments, with heatmap-geometry-mode line or polygon: each one a quad whose shader
            // integrates the point kernel along the segment.
            if (!bucket.lineSegments.empty() && heatmapLineShaderGroup) {
                auto& linePaintPropertyBinders = bucket.linePaintPropertyBinders.at(getID());
                StringIDSetsPair propertiesAsUniforms;
                auto lineVertexAttrs = readPaintAttributes(linePaintPropertyBinders, propertiesAsUniforms);

                if (!heatmapLineShader) {
                    heatmapLineShader = heatmapLineShaderGroup->getOrCreateShader(context, propertiesAsUniforms);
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
                    addDrawables(*lineBuilder, linePaintPropertyBinders, *tileLayerGroup, layerTweaker);
                }
            }

            // PROTOTYPE: the exact polygon algorithm, solid fills and edge strips.
            if (bucket.buildsEdges && !bucket.fillSegments.empty() && heatmapFillShaderGroup &&
                heatmapLineShaderGroup) {
                auto& fillBinders = bucket.fillPaintPropertyBinders.at(getID());
                StringIDSetsPair fillUniforms;
                auto fillVertexAttrs = readPaintAttributes(fillBinders, fillUniforms);
                if (!heatmapFillShader) {
                    heatmapFillShader = heatmapFillShaderGroup->getOrCreateShader(context, fillUniforms);
                }
                if (heatmapFillShader) {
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
                    fillBuilder->setSegments(gfx::Triangles(),
                                             bucket.sharedFillTriangles,
                                             bucket.fillSegments.data(),
                                             bucket.fillSegments.size());
                    addDrawables(*fillBuilder, fillBinders, *tileLayerGroup, layerTweaker);
                }

                auto& edgeBinders = bucket.edgePaintPropertyBinders.at(getID());
                StringIDSetsPair edgeUniforms;
                auto edgeVertexAttrs = readPaintAttributes(edgeBinders, edgeUniforms);
                edgeUniforms.first.insert(std::string_view{"exact_edge"});
                // Shader variants are keyed by the attributes they read alone: an id no attribute has
                // keeps this variant apart from the line shader's.
                edgeUniforms.second.insert(0x7fff);
                if (!heatmapEdgeShader) {
                    heatmapEdgeShader = heatmapLineShaderGroup->getOrCreateShader(context, edgeUniforms);
                }
                if (heatmapEdgeShader && !bucket.edgeSegments.empty()) {
                    if (const auto& attr = edgeVertexAttrs->set(idHeatmapSegmentVertexAttribute)) {
                        attr->setSharedRawData(bucket.sharedEdgeVertices,
                                               offsetof(HeatmapLineLayoutVertex, a1),
                                               /*vertexOffset=*/0,
                                               sizeof(HeatmapLineLayoutVertex),
                                               gfx::AttributeDataType::Short4);
                    }
                    if (const auto& attr = edgeVertexAttrs->set(idHeatmapCornerVertexAttribute)) {
                        attr->setSharedRawData(bucket.sharedEdgeVertices,
                                               offsetof(HeatmapLineLayoutVertex, a2),
                                               /*vertexOffset=*/0,
                                               sizeof(HeatmapLineLayoutVertex),
                                               gfx::AttributeDataType::Short2);
                    }
                    auto edgeBuilder = makeBuilder("heatmapEdge", heatmapEdgeShader);
                    edgeBuilder->setVertexAttributes(std::move(edgeVertexAttrs));
                    edgeBuilder->setRawVertices({}, bucket.edgeVertices.elements(), gfx::AttributeDataType::Short4);
                    edgeBuilder->setSegments(gfx::Triangles(),
                                             bucket.sharedEdgeTriangles,
                                             bucket.edgeSegments.data(),
                                             bucket.edgeSegments.size());
                    addDrawables(*edgeBuilder, edgeBinders, *tileLayerGroup, layerTweaker);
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
            if (!heatmapFillShader) {
                heatmapFillShader = heatmapFillShaderGroup->getOrCreateShader(context, propertiesAsUniforms);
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
            addDrawables(*fillBuilder, fillPaintPropertyBinders, group, blur.tweaker);
        }
    }

    for (const RenderTile& tile : *renderTiles) {
        const auto& tileID = tile.getOverscaledTileID();
        const bool enabled = !parentIsDrawn(tileID);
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
        updatePolygonPasses(context, shaders, state, paintParameters, ladder);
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
        heatmapTextureShader = context.getGenericShader(shaders, HeatmapTextureShaderGroupName);
    }
    if (!heatmapTextureShader) {
        removeAllDrawables();
        return;
    }

    auto* textureLayerGroup = static_cast<LayerGroup*>(layerGroup.get());
    // TODO: Don't rebuild drawables every time
    textureLayerGroup->clearDrawables();

    if (!sharedTextureVertices) {
        sharedTextureVertices = std::make_shared<TextureVertexVector>(RenderStaticData::heatmapTextureVertices());
    }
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
    if (segments.empty()) {
        segments = RenderStaticData::heatmapTextureSegments();
    }
    heatmapTextureBuilder->setSegments(
        gfx::Triangles(), RenderStaticData::quadTriangleIndices().vector(), segments.data(), segments.size());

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

void RenderHeatmapLayer::updatePolygonTargets(gfx::Context& context,
                                              const Size& screenSize,
                                              const std::vector<int>& scales,
                                              UniqueChangeRequestVec& changes) {
    bool changed = false;
    const auto release = [&](const PolygonBlurTargets& blur) {
        for (const auto& target : {blur.area, blur.coverage, blur.blur, blur.blurred}) {
            activateRenderTarget(target, false, changes);
        }
        stats.drawablesRemoved += blur.polygonTarget()->getLayerGroup(0)->getDrawableCount();
        changed = true;
    };

    // A blur whose polygons are drawn at the blur's own size has no area texture, and polygons are
    // drawn straight into its coverage texture; one that gains or loses it is made again.
    for (std::size_t i = 0; i < polygonBlurTargets.size(); ++i) {
        if (i >= scales.size() ||
            (polygonAreaScale(scales[i]) != scales[i]) != static_cast<bool>(polygonBlurTargets[i].area)) {
            std::for_each(
                polygonBlurTargets.begin() + static_cast<std::ptrdiff_t>(i), polygonBlurTargets.end(), release);
            polygonBlurTargets.resize(i);
            break;
        }
    }

    while (polygonBlurTargets.size() < scales.size()) {
        const int scale = scales[polygonBlurTargets.size()];
        const int areaScale = polygonAreaScale(scale);
        const auto size = scaledSize(screenSize, static_cast<uint32_t>(scale));

        PolygonBlurTargets blur;
        if (areaScale != scale) {
            blur.area = context.createRenderTarget(scaledSize(screenSize, static_cast<uint32_t>(areaScale)),
                                                   gfx::TextureChannelDataType::HalfFloat);
        }
        blur.coverage = context.createRenderTarget(size, gfx::TextureChannelDataType::HalfFloat);
        blur.blur = context.createRenderTarget(size, gfx::TextureChannelDataType::HalfFloat);
        blur.blurred = context.createRenderTarget(size, gfx::TextureChannelDataType::HalfFloat);
        if ((areaScale != scale && !blur.area) || !blur.coverage || !blur.blur || !blur.blurred) {
            break;
        }

        // Polygons are drawn into a tile layer group; each later pass is one quad in a group of its own.
        bool created = true;
        for (const auto& target : {blur.area, blur.coverage, blur.blur, blur.blurred}) {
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
        blur.scale = scales[i];
        const auto size = scaledSize(screenSize, static_cast<uint32_t>(blur.scale));
        if (blur.area) {
            const auto areaSize = scaledSize(screenSize, static_cast<uint32_t>(polygonAreaScale(blur.scale)));
            if (blur.area->getTexture()->getSize() != areaSize) {
                blur.area->getTexture()->setSize(areaSize);
            }
        }
        for (const auto& target : {blur.coverage, blur.blur, blur.blurred}) {
            if (target->getTexture()->getSize() != size) {
                target->getTexture()->setSize(size);
            }
        }
        if (!blur.tweaker) {
            blur.tweaker = std::make_shared<HeatmapLayerTweaker>(getID(), evaluatedProperties);
            blur.polygonTarget()->getLayerGroup(0)->addLayerTweaker(blur.tweaker);
        }
    }

    // The group that adds each blur's result into the density texture.
    if (polygonBlurTargets.empty()) {
        if (renderTarget->getLayerGroup(PolygonCompositeLayerIndex)) {
            stats.drawablesRemoved += renderTarget->getLayerGroup(PolygonCompositeLayerIndex)->getDrawableCount();
            renderTarget->removeLayerGroup(PolygonCompositeLayerIndex);
        }
    } else if (!renderTarget->getLayerGroup(PolygonCompositeLayerIndex)) {
        if (auto group = context.createLayerGroup(PolygonCompositeLayerIndex, /*initialCapacity=*/1, getID())) {
            renderTarget->addLayerGroup(group, /*replace=*/true);
        }
    }

    if (changed) {
        activateRenderTargets(isRenderable, changes);
    }
}

void RenderHeatmapLayer::updatePolygonPasses(gfx::Context& context,
                                             gfx::ShaderRegistry& shaders,
                                             const TransformState& state,
                                             const PaintParameters& paintParameters,
                                             const HeatmapPolygonBlurLadder& ladder) {
    if (!heatmapBlurShader) {
        heatmapBlurShader = context.getGenericShader(shaders, HeatmapBlurShaderGroupName);
    }
    auto* compositeGroup = static_cast<LayerGroup*>(renderTarget->getLayerGroup(PolygonCompositeLayerIndex).get());
    if (!heatmapBlurShader || !compositeGroup || ladder.blurs.size() != polygonBlurTargets.size()) {
        return;
    }

    if (!sharedTextureVertices) {
        sharedTextureVertices = std::make_shared<TextureVertexVector>(RenderStaticData::heatmapTextureVertices());
    }
    if (segments.empty()) {
        segments = RenderStaticData::heatmapTextureSegments();
    }

    // The ground, as the blur follows it: the map's plane, in pixels at the camera's zoom from the
    // center of the map, projected as the tiles are. A point (x, y) of it lands at clip coordinates
    // H (x, y, 1), with rows for clip x, y and w, and H's inverse takes a point of the screen back.
    const auto center = Projection::project(state.getLatLng(LatLng::Unwrapped), state.getScale());
    const auto& projMatrix = paintParameters.transformParams.projMatrix;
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
    if (det == 0.0) {
        return;
    }
    // The last row of H's inverse, which gives the reciprocal of clip w at a point of the screen.
    const std::array<float, 4> clipToGroundW = {static_cast<float>((h[1][0] * h[2][1] - h[1][1] * h[2][0]) / det),
                                                static_cast<float>((h[0][1] * h[2][0] - h[0][0] * h[2][1]) / det),
                                                static_cast<float>((h[0][0] * h[1][1] - h[0][1] * h[1][0]) / det),
                                                0.0f};
    const auto& viewportSize = state.getSize();
    HeatmapBlurPropsUBO groundProps = {
        .step = {0.0f, 0.0f},
        .sigma = 0.0f,
        .pad1 = 0.0f,
        .axis = {0.0f, 0.0f},
        .ratio = {0.0f, 0.0f},
        .ground_to_clip = {static_cast<float>(h[0][0]),
                           static_cast<float>(h[0][1]),
                           static_cast<float>(h[1][0]),
                           static_cast<float>(h[1][1])},
        .ground_to_clip_w = {static_cast<float>(h[2][0]), static_cast<float>(h[2][1])},
        .half_size = {static_cast<float>(viewportSize.width) / 2.0f, static_cast<float>(viewportSize.height) / 2.0f},
        .clip_to_ground_w = clipToGroundW,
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
        builder->setSegments(
            gfx::Triangles(), RenderStaticData::quadTriangleIndices().vector(), segments.data(), segments.size());
        builder->setTexture(source->getTexture(), idHeatmapImageTexture);
        builder->flush(context);

        for (auto& drawable : builder->clearDrawables()) {
            group.addDrawable(std::move(drawable));
            ++stats.drawablesAdded;
        }
    };
    const auto pass = [&](const RenderTargetPtr& source,
                          const RenderTargetPtr& target,
                          const HeatmapBlurPropsUBO& props,
                          const gfx::ColorMode& colorMode) {
        auto& group = static_cast<LayerGroup&>(*target->getLayerGroup(0));
        stats.drawablesRemoved += group.getDrawableCount();
        group.clearDrawables();
        group.mutableUniformBuffers().createOrUpdate(idHeatmapBlurPropsUBO, &props, context);
        addQuad(source, group, colorMode);
    };

    const float pixelRatio = paintParameters.pixelRatio;
    const std::array<float, 2> radiusRange = {ladder.blurs.front().radius, ladder.blurs.back().radius};
    for (std::size_t i = 0; i < polygonBlurTargets.size(); ++i) {
        const auto& blur = polygonBlurTargets[i];

        // Each polygon is drawn with its share of this blur.
        const HeatmapFillPropsUBO fillProps = {.level = ladder.blurs[i].level,
                                               .levels_per_doubling = ladder.levelsPerDoubling,
                                               .radius_range = radiusRange};
        blur.polygonTarget()->getLayerGroup(0)->mutableUniformBuffers().createOrUpdate(
            idHeatmapFillPropsUBO, &fillProps, context);

        // Polygons drawn finer than the blur are averaged down to its coverage texture.
        const auto& size = blur.coverage->getTexture()->getSize();
        if (blur.area) {
            const auto& areaSize = blur.area->getTexture()->getSize();
            auto props = groundProps;
            props.ratio = {static_cast<float>(areaSize.width) / static_cast<float>(size.width),
                           static_cast<float>(areaSize.height) / static_cast<float>(size.height)};
            pass(blur.area, blur.coverage, props, gfx::ColorMode::unblended());
        }

        // The coverage is blurred across into the blur texture, then down into the blurred one,
        // with a spread of a third of the radius in pixels of ground.
        auto props = groundProps;
        props.sigma = polygonBlurSigma(ladder.blurs[i].radius, pixelRatio) / static_cast<float>(blur.scale);
        props.pad1 = pairedBlurTaps.load() ? 1.0f : 0.0f;
        props.step = {1.0f / static_cast<float>(size.width), 0.0f};
        props.axis = {1.0f, 0.0f};
        pass(blur.coverage, blur.blur, props, gfx::ColorMode::unblended());
        props.step = {0.0f, 1.0f / static_cast<float>(size.height)};
        props.axis = {0.0f, 1.0f};
        pass(blur.blur, blur.blurred, props, gfx::ColorMode::unblended());
    }

    // Each blur's result is added into the density texture with one filtered sample per texel.
    stats.drawablesRemoved += compositeGroup->getDrawableCount();
    compositeGroup->clearDrawables();
    compositeGroup->mutableUniformBuffers().createOrUpdate(idHeatmapBlurPropsUBO, &groundProps, context);
    for (const auto& blur : polygonBlurTargets) {
        addQuad(blur.blurred, *compositeGroup, gfx::ColorMode::additive());
    }
}

} // namespace mln
