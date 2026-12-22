#pragma once

#include <mln/tile/geometry_tile_data.hpp>

namespace mln {
namespace util {

GeometryCollection clipLines(const GeometryCollection &lines, int16_t x1, int16_t y1, int16_t x2, int16_t y2);

/// Returns the ring ending at its first point, so that drawn as a line it goes all the way around.
GeometryCoordinates closeRing(GeometryCoordinates ring);

} // end namespace util
} // end namespace mln
