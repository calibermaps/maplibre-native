#include <mln/gl/offscreen_texture.hpp>
#include <mln/gl/renderable_resource.hpp>
#include <mln/gl/context.hpp>
#include <mln/gl/framebuffer.hpp>

namespace mln {
namespace gl {

class OffscreenTextureResource final : public gl::RenderableResource {
public:
    OffscreenTextureResource(gl::Context& context_,
                             const Size size_,
                             const gfx::TextureChannelDataType type_,
                             const uint32_t samples_)
        : context(context_),
          size(size_),
          type(type_),
          samples(samples_) {
        assert(!size.isEmpty());
        texture = context.createTexture2D();
        texture->setSize(size);
        texture->setFormat(gfx::TexturePixelType::RGBA, type);
        texture->setSamplerConfiguration({.filter = gfx::TextureFilterType::Linear,
                                          .wrapU = gfx::TextureWrapType::Clamp,
                                          .wrapV = gfx::TextureWrapType::Clamp});
    }

    ~OffscreenTextureResource() noexcept override = default;

    void bind() override {
        assert(texture);
        // The texture may have been given a new size since it was made: make it and its framebuffer again
        // at that size, as the Metal, Vulkan and WebGPU offscreen textures do.
        if (framebuffer && framebuffer->size != texture->getSize()) {
            multisampled.reset();
            framebuffer.reset();
        }
        if (!framebuffer) {
            size = texture->getSize();
            texture->create();
            // Where the device can draw into the texture with several samples itself, it needs no other buffer.
            if (samples > 1) {
                framebuffer = context.createMultisampledToTextureFramebuffer(*texture, type, samples);
            }
            if (!framebuffer) {
                framebuffer = context.createFramebuffer(*texture);
                if (samples > 1) {
                    multisampled = context.createMultisampledFramebuffer(size, type, samples);
                }
            }
        }
        // Draw into the multisampled framebuffer, if there is one, and average it into the texture on `swap`.
        context.bindFramebuffer = multisampled ? multisampled->framebuffer : framebuffer->framebuffer;

        context.activeTextureUnit = 0;
        context.scissorTest = {.x = 0, .y = 0, .width = 0, .height = 0};
        context.viewport = {.x = 0, .y = 0, .size = size};
    }

    void swap() override {
        if (multisampled && framebuffer) {
            context.resolveFramebuffer(*multisampled, *framebuffer);
        }
    }

    PremultipliedImage readStillImage() {
        assert(framebuffer);
        context.bindFramebuffer = framebuffer->framebuffer;
        return context.readFramebuffer<PremultipliedImage>(size);
    }

    gfx::Texture2DPtr& getTexture() {
        assert(texture);
        return texture;
    }

private:
    gl::Context& context;
    Size size;
    gfx::Texture2DPtr texture;
    const gfx::TextureChannelDataType type;
    const uint32_t samples;
    std::optional<gl::Framebuffer> framebuffer;
    std::optional<gl::MultisampledFramebuffer> multisampled;
};

OffscreenTexture::OffscreenTexture(gl::Context& context,
                                   const Size size_,
                                   const gfx::TextureChannelDataType type,
                                   const uint32_t samples)
    : gfx::OffscreenTexture(size_, std::make_unique<OffscreenTextureResource>(context, size_, type, samples)) {}

bool OffscreenTexture::isRenderable() {
    try {
        getResource<OffscreenTextureResource>().bind();
        return true;
    } catch (const std::runtime_error&) {
        return false;
    }
}

PremultipliedImage OffscreenTexture::readStillImage() {
    return getResource<OffscreenTextureResource>().readStillImage();
}

const gfx::Texture2DPtr& OffscreenTexture::getTexture() {
    return getResource<OffscreenTextureResource>().getTexture();
}

} // namespace gl
} // namespace mln
