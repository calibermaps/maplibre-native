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
#include <mln/renderer/update_parameters.hpp>
#include <mln/shaders/shader_program_base.hpp>
#include <mln/gfx/drawable_builder.hpp>
#include <mln/gfx/shader_group.hpp>
#include <mln/gfx/shader_registry.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <unordered_set>

namespace mln {

using namespace style;

namespace {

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

// As in GL JS: a feature within the radius of a vertex.
bool RenderHeatmapLayer::queryIntersectsFeature(const GeometryCoordinates& queryGeometry,
                                                const GeometryTileFeature& feature,
                                                const float zoom,
                                                const TransformState&,
                                                const float pixelsToTileUnits,
                                                const mat4&,
                                                const FeatureState& featureState) const {
    const auto& evaluated = static_cast<const HeatmapLayerProperties&>(*evaluatedProperties).evaluated;
    const float radius = std::abs(evaluated.evaluate<style::HeatmapRadius>(zoom, feature, featureState)) *
                         pixelsToTileUnits;
    for (const auto& ring : feature.getGeometries()) {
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
    activateRenderTarget(renderTarget, willRender, changes);
}

void RenderHeatmapLayer::layerRemoved(UniqueChangeRequestVec& changes) {
    RenderLayer::layerRemoved(changes);
    activateRenderTarget(renderTarget, false, changes);
}

std::size_t RenderHeatmapLayer::removeTile(RenderPass renderPass, const OverscaledTileID& tileID) {
    if (auto* tileLayerGroup = static_cast<TileLayerGroup*>(renderTarget->getLayerGroup(0).get())) {
        const auto count = tileLayerGroup->removeDrawables(renderPass, tileID).size();
        stats.drawablesRemoved += count;
        return count;
    }
    return 0;
}

std::size_t RenderHeatmapLayer::removeAllDrawables() {
    auto removed = RenderLayer::removeAllDrawables();
    if (renderTarget) {
        const auto count = renderTarget->getLayerGroup(0)->getDrawableCount();
        removed += count;
        stats.drawablesRemoved += count;
        renderTarget->getLayerGroup(0)->clearDrawables();
    }
    return removed;
}

namespace {

constexpr auto HeatmapShaderGroupName = "HeatmapShader";
constexpr auto HeatmapLineShaderGroupName = "HeatmapLineShader";
constexpr auto HeatmapTextureShaderGroupName = "HeatmapTextureShader";

// How many times smaller than the screen, in physical pixels, the density texture is with
// heatmap-geometry-mode line or polygon, as in GL JS: fine enough that lines and polygon edges stay
// sharp when the radius is small. With point it is half the screen's size in logical pixels.
constexpr int GeometryDensityScale = 2;

// The size of `size` divided by `scale`, rounded up.
Size scaledSize(const Size& size, const int scale) {
    const auto s = static_cast<uint32_t>(scale);
    return {std::max((size.width + s - 1) / s, 1u), std::max((size.height + s - 1) / s, 1u)};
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

    if (!layerTweaker) {
        layerTweaker = std::make_shared<HeatmapLayerTweaker>(getID(), evaluatedProperties);
        tileLayerGroup->addLayerTweaker(layerTweaker);
    }

    constexpr auto renderPass = RenderPass::Translucent;

    if (!(mln::underlying_type(renderPass) & evaluatedProperties->renderPasses)) {
        return;
    }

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

    stats.drawablesRemoved += tileLayerGroup->removeDrawablesIf(
        [&](gfx::Drawable& drawable) { return drawable.getTileID() && !hasRenderTile(*drawable.getTileID()); });

    const auto& evaluated = static_cast<const HeatmapLayerProperties&>(*evaluatedProperties).evaluated;

    gfx::ShaderPtr heatmapShader;
    gfx::ShaderPtr heatmapLineShader;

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

    // Points and lines have binders of their own, and a data-driven property is an attribute only
    // where its binder holds values, so each picks its shader from the properties its binders make
    // uniforms. A tile may have either without the other.
    const auto readPaintAttributes = [&](HeatmapBinders& binders, StringIDSetsPair& propertiesAsUniforms) {
        auto vertexAttrs = context.createVertexAttributeArray();
        vertexAttrs->readDataDrivenPaintProperties<HeatmapWeight, HeatmapRadius>(
            binders, evaluated, propertiesAsUniforms, idHeatmapWeightVertexAttribute);
        return vertexAttrs;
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
    std::array<std::optional<StringIDSetsPair>, 2> firstUniforms; // points, lines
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

        auto updateExisting = [&](gfx::Drawable& drawable) {
            // A drawable produced on a previous style/bucket should not be updated.
            return drawable.getLayerTweaker() == layerTweaker;
        };

        if (updateTile(tileLayerGroup, renderPass, tileID, std::move(updateExisting))) {
            continue;
        }

        if (!bucket.segments.empty()) {
            StringIDSetsPair propertiesAsUniforms;
            auto heatmapVertexAttrs = readPaintAttributes(paintPropertyBinders, propertiesAsUniforms);
#if !defined(NDEBUG)
            checkUniforms(0, propertiesAsUniforms);
#endif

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
                addDrawables(*heatmapBuilder, tile, *renderData, paintPropertyBinders, *tileLayerGroup, layerTweaker);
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
                addDrawables(*lineBuilder, tile, *renderData, linePaintPropertyBinders, *tileLayerGroup, layerTweaker);
            }
        }
    }

    for (std::size_t t = 0; t < renderTiles->size(); ++t) {
        const auto& tileID = (*renderTiles)[t].get().getOverscaledTileID();
        const bool enabled = !parentDrawn[t];
        tileLayerGroup->visitDrawables(
            renderPass, tileID, [&](gfx::Drawable& drawable) { drawable.setEnabled(enabled); });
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

} // namespace mln
