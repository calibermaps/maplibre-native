#pragma once

#include <mln/gl/object.hpp>
#include <mln/util/size.hpp>

namespace mln {
namespace gl {

class Framebuffer {
public:
    Size size;
    gl::UniqueFramebuffer framebuffer;
};

/// A framebuffer drawn into with several samples to each pixel, which `Context::resolveFramebuffer` averages into
/// a framebuffer of the same size.
class MultisampledFramebuffer {
public:
    Size size;
    gl::UniqueFramebuffer framebuffer;
    gl::UniqueRenderbuffer renderbuffer;
};

} // namespace gl
} // namespace mln
