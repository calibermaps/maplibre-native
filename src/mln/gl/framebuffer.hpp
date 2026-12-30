#pragma once

#include <mln/gfx/types.hpp>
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
/// one no larger.
class MultisampledFramebuffer {
public:
    Size size;
    gfx::TextureChannelDataType type;
    uint32_t maxSamples;
    gl::UniqueFramebuffer framebuffer;
    gl::UniqueRenderbuffer renderbuffer;
};

} // namespace gl
} // namespace mln
