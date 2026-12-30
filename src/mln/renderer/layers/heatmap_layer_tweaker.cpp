#include <mln/renderer/layers/heatmap_layer_tweaker.hpp>

#include <mln/gfx/context.hpp>
#include <mln/gfx/drawable.hpp>
#include <mln/renderer/layer_group.hpp>
#include <mln/renderer/paint_parameters.hpp>
#include <mln/renderer/render_static_data.hpp>
#include <mln/renderer/render_terrain.hpp>
#include <mln/renderer/render_tree.hpp>
#include <mln/shaders/heatmap_layer_ubo.hpp>
#include <mln/style/layers/heatmap_layer_impl.hpp>
#include <mln/style/layers/heatmap_layer_properties.hpp>
#include <mln/util/convert.hpp>
#include <mln/util/projection.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <vector>

#if MLN_RENDER_BACKEND_METAL
#include <mln/shaders/mtl/heatmap.hpp>
#endif

namespace mln {

using namespace style;
using namespace shaders;

namespace {

vec3 worldPoint(const mat4& clipToWorld, const vec4& clip) {
    const vec4 p = matrix::transformMat4(clip, clipToWorld);
    return {p[0] / p[3], p[1] / p[3], p[2] / p[3]};
}

} // namespace

std::optional<HeatmapFlatView> heatmapFlatView(const LayerProperties& properties, const PaintParameters& parameters) {
    if (!parameters.terrain || !parameters.terrain->isEnabled() ||
        static_cast<const HeatmapLayerProperties&>(properties).layerImpl().geometryMode() ==
            HeatmapGeometryModeType::Point) {
        return std::nullopt;
    }
    const auto& heights = parameters.terrain->getElevationIndex();
    const auto range = heights ? heights->getDrawnRange() : std::nullopt;
    if (!range) {
        // No elevation has loaded under the ground drawn: it is flat, or stands on placeholders for a moment.
        return std::nullopt;
    }
    return heatmapFlatView(parameters.state, parameters.transformParams.projMatrix, *range);
}

std::optional<HeatmapFlatView> heatmapFlatView(const TransformState& state,
                                               const mat4& worldToClip,
                                               const std::pair<double, double>& heights) {
    mat4 clipToWorld;
    if (matrix::invert(clipToWorld, worldToClip)) {
        return std::nullopt;
    }

    // World points are in pixels across and meters up.
    const double pixelsPerMeter = 1.0 / Projection::getMetersPerPixelAtLatitude(state.getLatLng().latitude(),
                                                                                state.getZoom());
    const vec3 eye = worldPoint(clipToWorld, {0, 0, 1, 0});
    const double lowest = std::min(heights.first, eye[2] - 1.0);
    const double highest = heights.second;

    // The directions, across the ground, that are up and to the right on the screen.
    const auto ray = [&](const double x, const double y) {
        const vec3 distant = worldPoint(clipToWorld, {x, y, 1, 1});
        vec3 d = {distant[0] - eye[0], distant[1] - eye[1], (distant[2] - eye[2]) * pixelsPerMeter};
        const double length = std::hypot(d[0], d[1], d[2]);
        return vec3{d[0] / length, d[1] / length, d[2] / length};
    };
    const vec3 center = ray(0, 0);
    const vec3 top = ray(0, 1);
    const vec3 bottom = ray(0, -1);
    double aheadX = center[0] + top[0] - bottom[0];
    double aheadY = center[1] + top[1] - bottom[1];
    const double aheadLength = std::hypot(aheadX, aheadY);
    if (!(aheadLength > 0)) {
        return std::nullopt;
    }
    aheadX /= aheadLength;
    aheadY /= aheadLength;

    // Where the ground that the screen can show lies, as distances to the right of the eye and ahead of it: along
    // the ray of each corner, from where it can first meet ground to where it leaves the lowest.
    const double height = (eye[2] - lowest) * pixelsPerMeter;
    // And where the edges of the farthest that the screen shows meet the lowest ground.
    std::vector<std::array<double, 2>> ground;
    const auto addOffset = [&](const double dx, const double dy) {
        ground.push_back({dy * aheadX - dx * aheadY, dx * aheadX + dy * aheadY});
    };
    const std::array<vec3, 4> farCorners = {worldPoint(clipToWorld, {-1, -1, 1, 1}),
                                            worldPoint(clipToWorld, {1, -1, 1, 1}),
                                            worldPoint(clipToWorld, {1, 1, 1, 1}),
                                            worldPoint(clipToWorld, {-1, 1, 1, 1})};
    for (std::size_t i = 0; i < farCorners.size(); ++i) {
        const vec3& distant = farCorners[i];
        const vec3& next = farCorners[(i + 1) % farCorners.size()];
        if ((distant[2] < lowest) != (next[2] < lowest)) {
            const double share = (lowest - distant[2]) / (next[2] - distant[2]);
            addOffset(distant[0] + (next[0] - distant[0]) * share - eye[0],
                      distant[1] + (next[1] - distant[1]) * share - eye[1]);
        }
        const auto add = [&](const double share) {
            addOffset((distant[0] - eye[0]) * share, (distant[1] - eye[1]) * share);
        };
        const double drop = eye[2] - distant[2];
        add(drop > eye[2] - lowest ? (eye[2] - lowest) / drop : 1.0);
        if (highest >= eye[2]) {
            add(0.0);
        } else if (drop > eye[2] - highest) {
            add((eye[2] - highest) / drop);
        }
    }

    // The view is turned down from the camera's as far as makes that ground fill it best, and never made larger
    // than on the screen.
    const auto lens = [&](const double x, const double y) {
        const vec3 d = ray(x, y);
        return std::tan(std::acos(std::clamp(d[0] * center[0] + d[1] * center[1] + d[2] * center[2], -1.0, 1.0)));
    };
    const double minHalfWidth = lens(1, 0);
    const double minHalfHeight = lens(0, 1);
    struct Fit {
        double cost = std::numeric_limits<double>::infinity();
        double angle = 0, x = 0, y = 0, halfWidth = 1, halfHeight = 1;
    } best;
    constexpr int steps = 45;
    for (int i = 0; i <= steps; ++i) {
        const double angle = std::numbers::pi / 2 * i / steps;
        double left = std::numeric_limits<double>::infinity();
        double low = left, right = -left, high = -left;
        bool inFront = true;
        for (const auto& [across, ahead] : ground) {
            const double depth = height * std::cos(angle) + ahead * std::sin(angle);
            if (depth < 0.1 * std::hypot(across, ahead, height)) {
                inFront = false;
                break;
            }
            const double x = across / depth;
            const double y = (ahead * std::cos(angle) - height * std::sin(angle)) / depth;
            left = std::min(left, x);
            right = std::max(right, x);
            low = std::min(low, y);
            high = std::max(high, y);
        }
        if (!inFront) {
            continue;
        }
        const Fit fit = {.cost = (right - left) * (high - low),
                         .angle = angle,
                         .x = (left + right) / 2,
                         .y = (low + high) / 2,
                         .halfWidth = std::max((right - left) / 2, minHalfWidth),
                         .halfHeight = std::max((high - low) / 2, minHalfHeight)};
        if (fit.cost < best.cost) {
            best = fit;
        }
    }
    if (!std::isfinite(best.cost)) {
        return std::nullopt;
    }

    // Rows of the flat view's matrix, over world x, y and 1; the height plays no part.
    const auto row = [&](const double across, const double ahead, const double down) {
        const std::array<double, 2> xy = {across * -aheadY + ahead * aheadX, across * aheadX + ahead * aheadY};
        return std::array<double, 3>{xy[0], xy[1], down * height - xy[0] * eye[0] - xy[1] * eye[1]};
    };
    const double sin = std::sin(best.angle);
    const double cos = std::cos(best.angle);
    const auto x = row(1.0 / best.halfWidth, -best.x * sin / best.halfWidth, -best.x * cos / best.halfWidth);
    const auto y = row(0.0, (cos - best.y * sin) / best.halfHeight, (-sin - best.y * cos) / best.halfHeight);
    const auto w = row(0.0, sin, cos);

    HeatmapFlatView view;
    for (std::size_t column = 0; column < 4; ++column) {
        const auto at = [&](const std::array<double, 3>& r) {
            return column == 2 ? 0.0 : r[column == 3 ? 2 : column];
        };
        view.worldToFlat[column * 4 + 0] = at(x);
        view.worldToFlat[column * 4 + 1] = at(y);
        view.worldToFlat[column * 4 + 2] = at(w) / 2; // between the clip planes, as nothing is hidden here
        view.worldToFlat[column * 4 + 3] = at(w);
    }
    matrix::multiply(view.screenToFlat, view.worldToFlat, clipToWorld);
    const auto& size = state.getSize();
    for (const auto& [across, ahead] : ground) {
        const double depth = height * cos + ahead * sin;
        view.largestScale = std::max({view.largestScale,
                                      std::hypot(1.0, across * sin / depth) / (depth * best.halfWidth) * size.width / 2,
                                      height / (depth * depth * best.halfHeight) * size.height / 2});
    }
    return view;
}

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
#endif

    const auto flatView = heatmapFlatView(*evaluatedProperties, parameters);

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
        // Heatmap tile drawables render into the heatmap layer's own render
        // target, never into the terrain drape targets (gl-js does not drape it)
        mat4 matrix = getTileMatrix(tileID,
                                    parameters,
                                    {0.f, 0.f},
                                    TranslateAnchorType::Viewport,
                                    nearClipped,
                                    inViewportPixelUnits,
                                    drawable,
                                    /*aligned=*/false,
                                    /*renderToTerrain=*/false);
        if (flatView) {
            mat4 tileToWorld;
            parameters.state.matrixFor(tileToWorld, tileID);
            matrix::multiply(matrix, flatView->worldToFlat, tileToWorld);
        }

        // When terrain is enabled and the heatmap is not drawn into a flat view, bind the covering DEM
        // tile so the vertex shader can lift each point's kernel to the terrain height at its centre
        const bool terrainEnabled = !flatView && parameters.terrain && parameters.terrain->isEnabled();
        std::optional<RenderTerrain::TerrainData> terrainData;
        if (terrainEnabled) {
            terrainData = parameters.terrain->getTerrainData(tileID, context);
        }
        if (parameters.terrain) {
            drawable.setTexture(
                terrainData ? terrainData->demTexture : parameters.terrain->getPlaceholderDEMTexture(context),
                idHeatmapDEMTexture);
        }

        // Kernels hidden behind terrain: packed terrain depth, read by calculate_visibility in the
        // vertex shader as symbols and circles do.
        float depthEnabled = 0.0f;
        if (terrainEnabled) {
            drawable.setTexture(parameters.terrain->getDepthTexture(context), idHeatmapDepthTexture);
            depthEnabled = 1.0f;
        }

#if MLN_UBO_CONSOLIDATION
        drawableUBOVector[i] = {
#else
        const HeatmapDrawableUBO drawableUBO = {
#endif
            .matrix = util::cast<float>(matrix),
            .extrude_scale = tileID.pixelsToTileUnits(1.0f, zoom),

            .weight_t = std::get<0>(binders->get<HeatmapWeight>()->interpolationFactor(zoom)),
            .radius_t = std::get<0>(binders->get<HeatmapRadius>()->interpolationFactor(zoom)),
            .depth_enabled = depthEnabled,

            .dem_coords = terrainData ? terrainData->demCoords : std::array<float, 4>{{0, 0, 0, 0}},
            .dem_unpack = terrainEnabled ? parameters.terrain->getDEMUnpackVector()
                                         : std::array<float, 4>{{0, 0, 0, 0}},
            .dem_dim = terrainData ? terrainData->demDim : 0.0f,
            .dem_exaggeration = terrainEnabled ? parameters.terrain->getExaggeration() : 0.0f,
            .dem_enabled = terrainData ? 1.0f : 0.0f,
            .units_to_pixels_y = parameters.pixelsToGLUnits[1] != 0.0f ? 1.0f / parameters.pixelsToGLUnits[1] : 0.0f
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
#endif
}

void HeatmapBlurTweaker::execute(LayerGroupBase& layerGroup, const PaintParameters& parameters) {
    // The ground, as the blur follows it: the map's plane, in pixels at the camera's zoom from the
    // center of the map, projected as the tiles are. A point (x, y) of it lands at clip coordinates
    // H (x, y, 1), with rows for clip x, y and w, and H's inverse takes a point of the screen back.
    const auto& state = parameters.state;
    const auto center = Projection::project(state.getLatLng(LatLng::Unwrapped), state.getScale());
    // Over terrain it is drawn into a flat view, which is of that plane too.
    const auto flatView = heatmapFlatView(*evaluatedProperties, parameters);
    const mat4& projMatrix = flatView ? flatView->worldToFlat : parameters.transformParams.projMatrix;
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
    layerGroup.mutableUniformBuffers().createOrUpdate(idHeatmapBlurPropsUBO, &props, parameters.context);
}

} // namespace mln
