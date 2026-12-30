#include <mln/test/util.hpp>

#include <mln/map/transform.hpp>
#include <mln/map/transform_state.hpp>
#include <mln/renderer/layers/heatmap_layer_tweaker.hpp>
#include <mln/renderer/render_terrain.hpp>
#include <mln/util/mat4.hpp>
#include <mln/util/projection.hpp>

#include <algorithm>
#include <array>
#include <cmath>

using namespace mln;

namespace {

struct Camera {
    double zoom;
    double pitch;
    double bearing;
    EdgeInsets padding = {};
};

TransformState stateOf(const Camera& camera) {
    Transform transform;
    transform.resize({390, 844});
    transform.setMaxPitch(85);
    transform.jumpTo(CameraOptions()
                         .withCenter(LatLng{47.3, 11.5})
                         .withZoom(camera.zoom)
                         .withPitch(camera.pitch)
                         .withBearing(camera.bearing)
                         .withPadding(camera.padding));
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

// The ground at the edges of the screen, as far as the far plane, is in the flat view too, and nowhere does a pixel of
// ground span more of it than it tells.
TEST(HeatmapFlatView, HoldsTheGroundAtTheEdgesOfTheScreen) {
    constexpr double low = 0;
    constexpr double high = 1500;
    for (const Camera camera :
         {Camera{13, 45, 0}, {13, 60, 90}, {13, 80, 30}, {13, 65, 0, {500, 0, 0, 0}}, {12, 75, 200, {500, 0, 0, 0}}}) {
        const TransformState state = stateOf(camera);
        mat4 worldToClip;
        mat4 clipToWorld;
        state.getProjMatrix(worldToClip);
        ASSERT_FALSE(matrix::invert(clipToWorld, worldToClip));
        const auto view = heatmapFlatView(state, worldToClip, {low, high});
        ASSERT_TRUE(view);
        const auto world = [&](const vec4& clip) {
            const vec4 p = matrix::transformMat4(clip, clipToWorld);
            return vec3{p[0] / p[3], p[1] / p[3], p[2] / p[3]};
        };
        const vec3 eye = world({0, 0, 1, 0});
        double largest = 0;
        for (int i = -100; i <= 100; ++i) {
            const double t = i / 100.0;
            for (const vec4 edge : {vec4{t, -1, 1, 1}, vec4{t, 1, 1, 1}, vec4{-1, t, 1, 1}, vec4{1, t, 1, 1}}) {
                const vec3 farthest = world(edge);
                for (const double height : {low, high}) {
                    const double share = (eye[2] - height) / (eye[2] - farthest[2]);
                    if (share <= 0 || share > 1) {
                        continue; // above the eye, in the sky or past the far plane
                    }
                    const vec4 point = {
                        eye[0] + (farthest[0] - eye[0]) * share, eye[1] + (farthest[1] - eye[1]) * share, height, 1};
                    const auto flat = place(view->worldToFlat, point);
                    EXPECT_GT(flat[2], 0);
                    EXPECT_LE(std::abs(flat[0]), 1.0001);
                    EXPECT_LE(std::abs(flat[1]), 1.0001);
                    // Steps of a pixel of ground east and south, in pixels of the flat view
                    const auto east = place(view->worldToFlat, {point[0] + 1, point[1], height, 1});
                    const auto south = place(view->worldToFlat, {point[0], point[1] + 1, height, 1});
                    const auto& size = state.getSize();
                    largest = std::max({largest,
                                        std::hypot(east[0] - flat[0], south[0] - flat[0]) * size.width / 2,
                                        std::hypot(east[1] - flat[1], south[1] - flat[1]) * size.height / 2});
                }
            }
        }
        EXPECT_LE(largest, view->largestScale * 1.02);
        EXPECT_GE(largest, view->largestScale * 0.5);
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
