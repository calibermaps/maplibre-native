#include <mln/test/util.hpp>

#include <mln/map/transform.hpp>
#include <mln/map/transform_state.hpp>
#include <mln/renderer/layers/heatmap_layer_tweaker.hpp>
#include <mln/renderer/render_terrain.hpp>
#include <mln/util/mat4.hpp>
#include <mln/util/projection.hpp>

#include <array>
#include <cmath>

using namespace mln;

namespace {

struct Camera {
    double zoom;
    double pitch;
    double bearing;
};

TransformState stateOf(const Camera& camera) {
    Transform transform;
    transform.resize({390, 844});
    transform.setMaxPitch(85);
    transform.jumpTo(CameraOptions()
                         .withCenter(LatLng{47.3, 11.5})
                         .withZoom(camera.zoom)
                         .withPitch(camera.pitch)
                         .withBearing(camera.bearing));
    return transform.getState();
}

// x / w and y / w of a point in world pixels and meters up, and w
std::array<double, 3> place(const mat4& matrix, const vec4& point) {
    const vec4 clip = matrix::transformMat4(point, matrix);
    return {clip[0] / clip[3], clip[1] / clip[3], clip[3]};
}

} // namespace

// Whatever its height, ground seen on the screen is in the flat view, at the same place whether it comes from the
// world, as the shapes do, or from the screen, as the lookup does.
TEST(HeatmapFlatView, HoldsTheGroundSeenAtItsPlace) {
    constexpr double low = -300;
    constexpr double high = 900;
    for (const Camera camera : {Camera{13, 0, 0}, {13, 45, 30}, {13, 60, 135}, {14.5, 75, 200}, {12, 30, 300}}) {
        const TransformState state = stateOf(camera);
        mat4 worldToClip;
        state.getProjMatrix(worldToClip);
        const auto view = heatmapFlatView(state, worldToClip, {low, high});
        ASSERT_TRUE(view);
        const Point<double> center = Projection::project(state.getLatLng(), state.getScale());
        int seen = 0;
        for (int x = -12; x <= 12; ++x) {
            for (int y = -12; y <= 12; ++y) {
                for (const double height : {low, 0.0, 350.0, high}) {
                    const vec4 point = {center.x + x * 60, center.y + y * 60, height, 1};
                    const vec4 clip = matrix::transformMat4(point, worldToClip);
                    if (clip[2] > clip[3]) {
                        continue; // past the far plane, where no ground is drawn
                    }
                    const auto onScreen = place(worldToClip, point);
                    if (onScreen[2] <= 1 || std::abs(onScreen[0]) > 1 || std::abs(onScreen[1]) > 1) {
                        continue;
                    }
                    ++seen;
                    const auto fromWorld = place(view->worldToFlat, point);
                    EXPECT_GT(fromWorld[2], 0);
                    EXPECT_LE(std::abs(fromWorld[0]), 1.0001);
                    EXPECT_LE(std::abs(fromWorld[1]), 1.0001);
                    const auto fromScreen = place(view->screenToFlat, matrix::transformMat4(point, worldToClip));
                    EXPECT_NEAR(fromWorld[0], fromScreen[0], 1e-6);
                    EXPECT_NEAR(fromWorld[1], fromScreen[1], 1e-6);
                }
            }
        }
        EXPECT_GT(seen, 100);
    }
}

// Close to the ground, heights just around it leave the flat view about as large as the screen's
TEST(HeatmapFlatView, StaysSharpCloseToTheGround) {
    const TransformState state = stateOf({18, 45, 0});
    mat4 worldToClip;
    state.getProjMatrix(worldToClip);
    const Point<double> center = Projection::project(state.getLatLng(), state.getScale());
    const auto across = [&](const mat4& matrix) {
        return std::abs(place(matrix, {center.x + 20, center.y, 0, 1})[0] -
                        place(matrix, {center.x, center.y, 0, 1})[0]);
    };
    const auto closeRange = heatmapFlatView(state, worldToClip, {-10, 10});
    const auto wideRange = heatmapFlatView(state, worldToClip, {-900, 900});
    ASSERT_TRUE(closeRange && wideRange);
    EXPECT_GT(across(closeRange->worldToFlat), 0.7 * across(worldToClip));
    EXPECT_LT(across(wideRange->worldToFlat), 0.5 * across(worldToClip));
}

// The depth that the terrain's depth pass tells from w alone is the depth of the point
TEST(HeatmapFlatView, DepthFollowsFromTheDistance) {
    for (const Camera camera : {Camera{4, 0, 0}, {13, 60, 45}, {18, 75, 200}}) {
        const TransformState state = stateOf(camera);
        mat4 worldToClip;
        state.getProjMatrix(worldToClip);
        const auto depth = RenderTerrain::depthOfDistance(worldToClip);
        const Point<double> center = Projection::project(state.getLatLng(), state.getScale());
        for (const double offset : {-90.0, 0.0, 240.0}) {
            const vec4 clip = matrix::transformMat4({center.x + offset, center.y - offset, offset, 1}, worldToClip);
            ASSERT_GT(clip[3], 1);
            EXPECT_NEAR(depth[0] - depth[1] / clip[3], (clip[2] / clip[3] + 1) / 2, 1e-6);
        }
    }
}
