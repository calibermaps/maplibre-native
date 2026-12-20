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
    coverageTweaker.reset();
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
    if (coverageTweaker) {
        coverageTweaker->updateProperties(evaluatedProperties);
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

void RenderHeatmapLayer::activateRenderTargets(bool activate, UniqueChangeRequestVec& changes) {
    // Render targets render in the order they were added. The polygon passes add into the density
    // texture, so they go first, and the density texture's target is added again after them.
    if (activate && coverageTarget) {
        activateRenderTarget(renderTarget, false, changes);
    }
    for (const auto& target : {coverageTarget, blurTarget, blurredTarget, renderTarget}) {
        activateRenderTarget(target, activate, changes);
    }
}

std::size_t RenderHeatmapLayer::removeTile(RenderPass renderPass, const OverscaledTileID& tileID) {
    std::size_t count = 0;
    for (const auto& target : {renderTarget, coverageTarget}) {
        if (auto* tileLayerGroup = target ? static_cast<TileLayerGroup*>(target->getLayerGroup(0).get()) : nullptr) {
            count += tileLayerGroup->removeDrawables(renderPass, tileID).size();
        }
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
    clear(coverageTarget, 0);
    clear(blurTarget, 0);
    clear(blurredTarget, 0);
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

// The widest spread, in texels, that the blur shader reaches 3 sigma for: it samples at most 32
// texels to each side. Past this the polygon textures get coarser rather than the blur getting cut short.
constexpr float PolygonMaxBlurTexels = 10.0f;

// Returns how many times smaller than the screen the polygon textures are for a blur of `sigma`
// physical pixels: about PolygonBlurTexels texels per sigma, and never so fine that the blur falls
// short of 3 sigma. These are the same sizes as in MapLibre GL JS.
int polygonTextureScale(float sigma) {
    const int scale = std::clamp(
        static_cast<int>(std::round(sigma / PolygonBlurTexels)), PolygonMinScale, PolygonMaxScale);
    return std::max(scale, static_cast<int>(std::ceil(sigma / PolygonMaxBlurTexels)));
}

// The polygon blur's spread in physical pixels: a third of the radius, as for the point kernel. It
// is the same everywhere on the screen, whereas a line or point kernel is sized in tile units, so
// under pitch a polygon's edge fades over more of the map towards the horizon than a line's does.
float polygonBlurSigma(float radius, float pixelRatio) {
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

    // Polygons are blurred once for the whole layer, so with a heatmap-radius that depends on the
    // feature they take the largest radius among them. With a radius that also depends on zoom, that
    // is the larger of its values at the tile's zoom and one zoom above, as the binders hold it.
    std::optional<float> polygonRadius;
    for (const RenderTile& tile : *renderTiles) {
        const LayerRenderData* renderData = getRenderDataForPass(tile, renderPass);
        if (!renderData) {
            continue;
        }
        const auto& bucket = static_cast<const HeatmapBucket&>(*renderData->bucket);
        if (bucket.fillSegments.empty() || parentIsDrawn(tile.getOverscaledTileID())) {
            continue;
        }
        const auto& radius = evaluated.get<HeatmapRadius>();
        float largest = radius.constantOr(HeatmapRadius::defaultValue());
        if (!radius.isConstant()) {
            const auto max = bucket.fillPaintPropertyBinders.at(getID()).statistics<HeatmapRadius>().max();
            largest = std::max(max.value_or(0.0f), 1.0f);
        }
        polygonRadius = std::max(polygonRadius.value_or(0.0f), largest);
    }
    if (!heatmapFillShaderGroup) {
        polygonRadius.reset();
    }
    updatePolygonTargets(context, screenSize, pixelRatio, polygonRadius, changes);

    auto* coverageLayerGroup = coverageTarget ? static_cast<TileLayerGroup*>(coverageTarget->getLayerGroup(0).get())
                                              : nullptr;
    if (coverageLayerGroup && !coverageTweaker) {
        coverageTweaker = std::make_shared<HeatmapLayerTweaker>(getID(), evaluatedProperties);
        coverageLayerGroup->addLayerTweaker(coverageTweaker);
    }

    for (auto* group : {tileLayerGroup, coverageLayerGroup}) {
        if (group) {
            stats.drawablesRemoved += group->removeDrawablesIf(
                [&](gfx::Drawable& drawable) { return drawable.getTileID() && !hasRenderTile(*drawable.getTileID()); });
        }
    }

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

        // A drawable produced on a previous style/bucket should not be updated.
        const auto updateExisting = [&](gfx::Drawable& drawable) {
            return drawable.getLayerTweaker() == layerTweaker;
        };
        const auto updateExistingCoverage = [&](gfx::Drawable& drawable) {
            return drawable.getLayerTweaker() == coverageTweaker;
        };

        const bool updated = updateTile(tileLayerGroup, renderPass, tileID, updateExisting);
        const bool updatedCoverage = updateTile(coverageLayerGroup, renderPass, tileID, updateExistingCoverage);
        if (updated || updatedCoverage) {
            continue;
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

        if (!bucket.segments.empty()) {
            StringIDSetsPair propertiesAsUniforms;
            auto heatmapVertexAttrs = readPaintAttributes(paintPropertyBinders, propertiesAsUniforms);

            if (!heatmapShader) {
                heatmapShader = heatmapShaderGroup->getOrCreateShader(context, propertiesAsUniforms);
                if (!heatmapShader) {
                    continue;
                }
            }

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

        // Line segments, with heatmap-geometry-mode line or polygon: each one a quad whose shader
        // integrates the point kernel along the segment.
        if (!bucket.lineSegments.empty() && heatmapLineShaderGroup) {
            auto& linePaintPropertyBinders = bucket.linePaintPropertyBinders.at(getID());
            StringIDSetsPair propertiesAsUniforms;
            auto lineVertexAttrs = readPaintAttributes(linePaintPropertyBinders, propertiesAsUniforms);

            if (!heatmapLineShader) {
                heatmapLineShader = heatmapLineShaderGroup->getOrCreateShader(context, propertiesAsUniforms);
                if (!heatmapLineShader) {
                    continue;
                }
            }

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
            lineBuilder->setSegments(
                gfx::Triangles(), bucket.sharedLineTriangles, bucket.lineSegments.data(), bucket.lineSegments.size());
            addDrawables(*lineBuilder, linePaintPropertyBinders, *tileLayerGroup, layerTweaker);
        }

        // Polygon triangles, with heatmap-geometry-mode polygon: their coverage goes into a texture of
        // its own, which is blurred before it is added into the density texture.
        if (!bucket.fillSegments.empty() && coverageLayerGroup) {
            auto& fillPaintPropertyBinders = bucket.fillPaintPropertyBinders.at(getID());
            // The fill shader reads heatmap-weight only: the blur spreads the coverage by the radius.
            StringIDSetsPair propertiesAsUniforms;
            auto fillVertexAttrs = context.createVertexAttributeArray();
            fillVertexAttrs->readDataDrivenPaintProperties<HeatmapWeight>(
                fillPaintPropertyBinders, evaluated, propertiesAsUniforms, idHeatmapWeightVertexAttribute);

            if (!heatmapFillShader) {
                heatmapFillShader = heatmapFillShaderGroup->getOrCreateShader(context, propertiesAsUniforms);
                if (!heatmapFillShader) {
                    continue;
                }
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
            addDrawables(*fillBuilder, fillPaintPropertyBinders, *coverageLayerGroup, coverageTweaker);
        }
    }

    for (const RenderTile& tile : *renderTiles) {
        const auto& tileID = tile.getOverscaledTileID();
        const bool enabled = !parentIsDrawn(tileID);
        for (auto* group : {tileLayerGroup, coverageLayerGroup}) {
            if (group) {
                group->visitDrawables(
                    renderPass, tileID, [&](gfx::Drawable& drawable) { drawable.setEnabled(enabled); });
            }
        }
    }

    if (polygonRadius && coverageTarget) {
        updatePolygonPasses(context, shaders, pixelRatio, *polygonRadius);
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
                                              const float pixelRatio,
                                              const std::optional<float> polygonRadius,
                                              UniqueChangeRequestVec& changes) {
    if (!polygonRadius) {
        // No tile has polygons: free the textures, which can be large.
        if (coverageTarget) {
            for (const auto& target : {coverageTarget, blurTarget, blurredTarget}) {
                activateRenderTarget(target, false, changes);
            }
            stats.drawablesRemoved += coverageTarget->getLayerGroup(0)->getDrawableCount();
            coverageTarget.reset();
            blurTarget.reset();
            blurredTarget.reset();
            coverageTweaker.reset();
            renderTarget->removeLayerGroup(PolygonCompositeLayerIndex);
        }
        return;
    }

    const auto scale = polygonTextureScale(polygonBlurSigma(*polygonRadius, pixelRatio));
    const auto size = scaledSize(screenSize, static_cast<uint32_t>(scale));

    if (!coverageTarget) {
        coverageTarget = context.createRenderTarget(size, gfx::TextureChannelDataType::HalfFloat);
        blurTarget = context.createRenderTarget(size, gfx::TextureChannelDataType::HalfFloat);
        blurredTarget = context.createRenderTarget(size, gfx::TextureChannelDataType::HalfFloat);
        auto coverageLayerGroup = context.createTileLayerGroup(0, /*initialCapacity=*/64, getID());
        auto blurLayerGroup = context.createLayerGroup(0, /*initialCapacity=*/1, getID());
        auto blurredLayerGroup = context.createLayerGroup(0, /*initialCapacity=*/1, getID());
        auto compositeLayerGroup = context.createLayerGroup(PolygonCompositeLayerIndex, /*initialCapacity=*/1, getID());
        if (!coverageTarget || !blurTarget || !blurredTarget || !coverageLayerGroup || !blurLayerGroup ||
            !blurredLayerGroup || !compositeLayerGroup) {
            coverageTarget.reset();
            blurTarget.reset();
            blurredTarget.reset();
            return;
        }
        coverageTarget->addLayerGroup(coverageLayerGroup, /*replace=*/true);
        blurTarget->addLayerGroup(blurLayerGroup, /*replace=*/true);
        blurredTarget->addLayerGroup(blurredLayerGroup, /*replace=*/true);
        renderTarget->addLayerGroup(compositeLayerGroup, /*replace=*/true);

        // The blur samples past the edges of the textures and between their texels.
        for (const auto& target : {coverageTarget, blurTarget, blurredTarget}) {
            target->getTexture()->setSamplerConfiguration({.filter = gfx::TextureFilterType::Linear,
                                                           .wrapU = gfx::TextureWrapType::Clamp,
                                                           .wrapV = gfx::TextureWrapType::Clamp});
        }

        // The tiles' drawables were made without polygons: make them again, with them.
        stats.drawablesRemoved += renderTarget->getLayerGroup(0)->getDrawableCount();
        renderTarget->getLayerGroup(0)->clearDrawables();

        activateRenderTargets(isRenderable, changes);
    }

    for (const auto& target : {coverageTarget, blurTarget, blurredTarget}) {
        if (target->getTexture()->getSize() != size) {
            target->getTexture()->setSize(size);
        }
    }
}

void RenderHeatmapLayer::updatePolygonPasses(gfx::Context& context,
                                             gfx::ShaderRegistry& shaders,
                                             const float pixelRatio,
                                             const float polygonRadius) {
    if (!heatmapBlurShader) {
        heatmapBlurShader = context.getGenericShader(shaders, HeatmapBlurShaderGroupName);
    }
    if (!heatmapBlurShader) {
        return;
    }

    if (!sharedTextureVertices) {
        sharedTextureVertices = std::make_shared<TextureVertexVector>(RenderStaticData::heatmapTextureVertices());
    }
    if (segments.empty()) {
        segments = RenderStaticData::heatmapTextureSegments();
    }

    const auto& size = coverageTarget->getTexture()->getSize();
    const float screenSigma = polygonBlurSigma(polygonRadius, pixelRatio);
    const float sigma = screenSigma / static_cast<float>(polygonTextureScale(screenSigma));

    // Each pass draws one quad over its target from the texture of the one before: coverage is
    // blurred across into blurTarget, then down into blurredTarget, and the result is added into
    // the density texture with one filtered sample per texel.
    const auto pass = [&](const RenderTargetPtr& source,
                          LayerGroupBase& group,
                          const std::array<float, 2> step,
                          const float passSigma,
                          const gfx::ColorMode& colorMode) {
        auto& layerGroup = static_cast<LayerGroup&>(group);
        layerGroup.clearDrawables();

        const HeatmapBlurPropsUBO propsUBO = {.step = step, .sigma = passSigma, .pad1 = 0};
        layerGroup.mutableUniformBuffers().createOrUpdate(idHeatmapBlurPropsUBO, &propsUBO, context);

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
            layerGroup.addDrawable(std::move(drawable));
            ++stats.drawablesAdded;
        }
    };

    pass(coverageTarget,
         *blurTarget->getLayerGroup(0),
         {1.0f / static_cast<float>(size.width), 0.0f},
         sigma,
         gfx::ColorMode::unblended());
    pass(blurTarget,
         *blurredTarget->getLayerGroup(0),
         {0.0f, 1.0f / static_cast<float>(size.height)},
         sigma,
         gfx::ColorMode::unblended());
    pass(blurredTarget,
         *renderTarget->getLayerGroup(PolygonCompositeLayerIndex),
         {0.0f, 0.0f},
         0.0f,
         gfx::ColorMode::additive());
}

} // namespace mln
