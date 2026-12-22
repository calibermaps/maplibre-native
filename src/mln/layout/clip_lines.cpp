#include <mln/layout/clip_lines.hpp>

#include <algorithm>
#include <cmath>

namespace mln {
namespace util {

namespace {

enum class Axis : bool {
    X,
    Y
};

// Returns the part of a closed ring between `start` and `end` on one axis, closed again, as GL JS's
// clipGeometry clips polygons.
GeometryCoordinates clipRingOnAxis(const GeometryCoordinates& ring,
                                   const int16_t start,
                                   const int16_t end,
                                   const Axis axis) {
    GeometryCoordinates clipped;
    if (ring.empty()) {
        return clipped;
    }

    const auto position = [&](const GeometryCoordinate& p) {
        return axis == Axis::X ? p.x : p.y;
    };
    const auto intersection = [&](const GeometryCoordinate& a, const GeometryCoordinate& b, const int16_t edge) {
        const double t = static_cast<double>(edge - position(a)) / (position(b) - position(a));
        if (axis == Axis::X) {
            return GeometryCoordinate{edge, static_cast<int16_t>(std::round(a.y + (b.y - a.y) * t))};
        }
        return GeometryCoordinate{static_cast<int16_t>(std::round(a.x + (b.x - a.x) * t)), edge};
    };

    for (std::size_t i = 0; i + 1 < ring.size(); ++i) {
        const auto& a = ring[i];
        const auto& b = ring[i + 1];
        const auto pa = position(a);
        const auto pb = position(b);

        if (pa < start) {
            if (pb >= start) {
                clipped.push_back(intersection(a, b, start));
            }
        } else if (pa > end) {
            if (pb <= end) {
                clipped.push_back(intersection(a, b, end));
            }
        } else {
            clipped.push_back(a);
        }
        if (pb < start && pa >= start) {
            clipped.push_back(intersection(a, b, start));
        }
        if (pb > end && pa <= end) {
            clipped.push_back(intersection(a, b, end));
        }
    }

    const auto last = position(ring.back());
    if (last >= start && last <= end) {
        clipped.push_back(ring.back());
    }
    if (!clipped.empty() && clipped.front() != clipped.back()) {
        clipped.push_back(clipped.front());
    }
    return clipped;
}

} // namespace

GeometryCoordinates closeRing(GeometryCoordinates ring) {
    if (ring.size() >= 2 && ring.front() != ring.back()) {
        ring.push_back(ring.front());
    }
    return ring;
}

GeometryCoordinates clipRing(
    const GeometryCoordinates& ring, const int16_t x1, const int16_t y1, const int16_t x2, const int16_t y2) {
    const auto inside = [&](const GeometryCoordinate& p) {
        return p.x >= x1 && p.x <= x2 && p.y >= y1 && p.y <= y2;
    };
    // Clipping a ring that lies inside the box gives back the ring itself.
    if (std::all_of(ring.begin(), ring.end(), inside)) {
        return closeRing(ring);
    }
    return clipRingOnAxis(clipRingOnAxis(closeRing(ring), x1, x2, Axis::X), y1, y2, Axis::Y);
}

GeometryCollection clipLines(
    const GeometryCollection& lines, const int16_t x1, const int16_t y1, const int16_t x2, const int16_t y2) {
    GeometryCollection clippedLines;

    for (auto& line : lines) {
        if (line.empty()) continue;

        auto end = line.end() - 1;
        for (auto it = line.begin(); it != end; it++) {
            GeometryCoordinate p0 = *it;
            GeometryCoordinate p1 = *(it + 1);

            if (p0.x < x1 && p1.x < x1) {
                continue;
            } else if (p0.x < x1) {
                p0 = {x1,
                      static_cast<int16_t>(
                          std::round(p0.y + (p1.y - p0.y) * (static_cast<float>(x1 - p0.x) / (p1.x - p0.x))))};
            } else if (p1.x < x1) {
                p1 = {x1,
                      static_cast<int16_t>(
                          std::round(p0.y + (p1.y - p0.y) * (static_cast<float>(x1 - p0.x) / (p1.x - p0.x))))};
            }

            if (p0.y < y1 && p1.y < y1) {
                continue;
            } else if (p0.y < y1) {
                p0 = {static_cast<int16_t>(
                          std::round(p0.x + (p1.x - p0.x) * (static_cast<float>(y1 - p0.y) / (p1.y - p0.y)))),
                      y1};
            } else if (p1.y < y1) {
                p1 = {static_cast<int16_t>(
                          std::round(p0.x + (p1.x - p0.x) * (static_cast<float>(y1 - p0.y) / (p1.y - p0.y)))),
                      y1};
            }

            if (p0.x >= x2 && p1.x >= x2) {
                continue;
            } else if (p0.x >= x2) {
                p0 = {x2,
                      static_cast<int16_t>(
                          std::round(p0.y + (p1.y - p0.y) * (static_cast<float>(x2 - p0.x) / (p1.x - p0.x))))};
            } else if (p1.x >= x2) {
                p1 = {x2,
                      static_cast<int16_t>(
                          std::round(p0.y + (p1.y - p0.y) * (static_cast<float>(x2 - p0.x) / (p1.x - p0.x))))};
            }

            if (p0.y >= y2 && p1.y >= y2) {
                continue;
            } else if (p0.y >= y2) {
                p0 = {static_cast<int16_t>(
                          std::round(p0.x + (p1.x - p0.x) * (static_cast<float>(y2 - p0.y) / (p1.y - p0.y)))),
                      y2};
            } else if (p1.y >= y2) {
                p1 = {static_cast<int16_t>(
                          std::round(p0.x + (p1.x - p0.x) * (static_cast<float>(y2 - p0.y) / (p1.y - p0.y)))),
                      y2};
            }

            if (clippedLines.empty() || (!clippedLines.back().empty() && !(p0 == clippedLines.back().back()))) {
                clippedLines.emplace_back();
                clippedLines.back().push_back(p0);
            }

            clippedLines.back().push_back(p1);
        }
    }

    return clippedLines;
}

} // end namespace util
} // end namespace mln
