#include <mln/gl/offscreen_texture.hpp>
#include <mln/gl/renderable_resource.hpp>
#include <mln/gl/context.hpp>
#include <mln/gl/framebuffer.hpp>
#include <mln/gfx/renderbuffer.hpp>
#include <mln/gl/texture2d.hpp>

namespace mln {
namespace gl {

class OffscreenTextureResource final : public gl::RenderableResource {
public:
    OffscreenTextureResource(gl::Context& context_,
                             const Size size_,
                             const gfx::TextureChannelDataType type_,
                             const bool depth_,
                             const bool stencil_)
        : context(context_),
          size(size_),
          type(type_),
          depth(depth_),
          stencil(stencil_) {
        assert(!size.isEmpty());
        texture = context.createTexture2D();
        texture->setSize(size);
        texture->setFormat(gfx::TexturePixelType::RGBA, type);
        texture->setSamplerConfiguration({.filter = gfx::TextureFilterType::Linear,
                                          .wrapU = gfx::TextureWrapType::Clamp,
                                          .wrapV = gfx::TextureWrapType::Clamp});
    }

    ~OffscreenTextureResource() noexcept override = default;

    void setMipmapped(bool mipmapped_, uint8_t maxAnisotropy) {
        mipmapped = mipmapped_;
        texture->setSamplerConfiguration({.filter = gfx::TextureFilterType::Linear,
                                          .wrapU = gfx::TextureWrapType::Clamp,
                                          .wrapV = gfx::TextureWrapType::Clamp,
                                          .maxAnisotropy = mipmapped ? maxAnisotropy : uint8_t{1},
                                          .mipmapped = mipmapped});
    }

    void swap() override {
        // Presented once the render pass that drew into the texture is over, so once per render
        if (multisampled && framebuffer) {
            context.resolveFramebuffer(*multisampled, *framebuffer);
        }
        if (mipmapped && framebuffer) {
            static_cast<gl::Texture2D*>(texture.get())->generateMipmaps();
            context.renderingStats().numMipmapChainsBuilt++;
        }
    }

    void bind() override {
        assert(texture);
        // The texture may have been given a new size since it was made: make it and its framebuffer again
        // at that size, as the Metal, Vulkan and WebGPU offscreen textures do.
        if (framebuffer && framebuffer->size != texture->getSize()) {
            framebuffer.reset();
        }
        if (samples > 1) {
            multisampled = context.getMultisampledFramebuffer(texture->getSize(), type, samples);
            if (!multisampled) {
                samples = 1;
            }
        }
        if (!framebuffer) {
            size = texture->getSize();
            texture->create();
            // With several samples to each pixel there is no depth or stencil, which would need as many.
            if (stencil && !multisampled) {
                // Combined depth/stencil, as maplibre-gl-js attaches to its render-to-texture
                // framebuffer (createFramebuffer(w, h, /*depth*/ true, /*stencil*/ true)). The
                // stencil clips overlapping draped tiles against each other.
                depthStencilBuffer = context.createRenderbuffer<gfx::RenderbufferPixelType::DepthStencil>(size);
                framebuffer = context.createFramebuffer(*texture, *depthStencilBuffer);
            } else if (depth && !multisampled) {
                depthBuffer = context.createRenderbuffer<gfx::RenderbufferPixelType::Depth>(size);
                framebuffer = context.createFramebuffer(*texture, *depthBuffer);
            } else {
                framebuffer = context.createFramebuffer(*texture);
            }
        }
        // Draw into the multisampled framebuffer, if there is one, and average it into the texture on `swap`.
        context.bindFramebuffer = multisampled ? multisampled->framebuffer : framebuffer->framebuffer;

        context.activeTextureUnit = 0;
        context.scissorTest = {.x = 0, .y = 0, .width = 0, .height = 0};
        context.viewport = {.x = 0, .y = 0, .size = size};
    }

    void setSamples(const uint32_t samples_) { samples = samples_; }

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
    bool mipmapped = false;
    const bool depth;
    const bool stencil;
    std::optional<gfx::Renderbuffer<gfx::RenderbufferPixelType::Depth>> depthBuffer;
    std::optional<gfx::Renderbuffer<gfx::RenderbufferPixelType::DepthStencil>> depthStencilBuffer;
    uint32_t samples = 1;
    std::optional<gl::Framebuffer> framebuffer;
    std::shared_ptr<gl::MultisampledFramebuffer> multisampled;
};

OffscreenTexture::OffscreenTexture(gl::Context& context,
                                   const Size size_,
                                   const gfx::TextureChannelDataType type,
                                   const bool depth,
                                   const bool stencil)
    : gfx::OffscreenTexture(size_, std::make_unique<OffscreenTextureResource>(context, size_, type, depth, stencil)) {}

void OffscreenTexture::setSamples(const uint32_t samples) {
    getResource<OffscreenTextureResource>().setSamples(samples);
}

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

void OffscreenTexture::setMipmapped(bool mipmapped, uint8_t maxAnisotropy) {
    getResource<OffscreenTextureResource>().setMipmapped(mipmapped, maxAnisotropy);
}

const gfx::Texture2DPtr& OffscreenTexture::getTexture() {
    return getResource<OffscreenTextureResource>().getTexture();
}

} // namespace gl
} // namespace mln
