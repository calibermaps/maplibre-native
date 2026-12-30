#include <mln/vulkan/offscreen_texture.hpp>
#include <mln/vulkan/context.hpp>
#include <mln/vulkan/renderable_resource.hpp>
#include <mln/vulkan/renderer_backend.hpp>
#include <mln/vulkan/texture2d.hpp>

namespace mln {
namespace vulkan {

class OffscreenTextureResource final : public RenderableResource {
public:
    OffscreenTextureResource(RendererBackend& backend_, const Size size, const gfx::TextureChannelDataType type_)
        : RenderableResource(backend_),
          type(type_) {
        assert(!size.isEmpty());

        extent.width = size.width;
        extent.height = size.height;

        colorTexture = backend.getContext().createTexture2D();
        auto& texture = static_cast<Texture2D&>(*colorTexture);

        texture.setSize(size);
        texture.setFormat(gfx::TexturePixelType::RGBA, type);
        texture.setSamplerConfiguration({.filter = gfx::TextureFilterType::Linear,
                                         .wrapU = gfx::TextureWrapType::Clamp,
                                         .wrapV = gfx::TextureWrapType::Clamp});
        texture.setUsage(Texture2DUsage::Attachment);

        backend.getContext().renderingStats().numFrameBuffers++;
    }

    ~OffscreenTextureResource() noexcept override {
        // An earlier frame may still be drawing with them.
        backend.getContext<Context>().enqueueDeletion(
            [oldFramebuffer = framebuffer.release(), oldRenderPass = renderPass.release()](auto& context_) {
                const auto& device = context_.getBackend().getDevice();
                const auto& dispatcher = context_.getBackend().getDispatcher();
                device->destroyFramebuffer(oldFramebuffer, nullptr, dispatcher);
                device->destroyRenderPass(oldRenderPass, nullptr, dispatcher);
            });
        multisampledTexture.reset();
        colorTexture.reset();

        backend.getContext().renderingStats().numFrameBuffers--;
    }

    void bind() override {
        auto& texture = static_cast<Texture2D&>(*colorTexture);
        const bool dirty = texture.isDirty();

        colorTexture->create();
        if (multisampledTexture) {
            // Follow the color texture to a new size.
            auto& multisampled = static_cast<Texture2D&>(*multisampledTexture);
            if (multisampled.getSize() != texture.getSize()) {
                multisampled.setSize(texture.getSize());
            }
            multisampledTexture->create();
        }
        createRenderPass();

        if (dirty) {
            createFramebuffer();
        }
    }

    const vk::UniqueFramebuffer& getFramebuffer() const override { return framebuffer; };

    /// Draw with as many samples to each pixel as the device can, up to `maxSamples`, into a texture that the
    /// render pass resolves into the color texture.
    void setSamples(const uint32_t maxSamples) {
        assert(!renderPass);
        const auto supported = backend.getDeviceProperties().limits.framebufferColorSampleCounts;
        for (uint32_t n = 2; n <= maxSamples; n *= 2) {
            if (supported & static_cast<vk::SampleCountFlagBits>(n)) {
                samples = static_cast<vk::SampleCountFlagBits>(n);
            }
        }
        if (samples == vk::SampleCountFlagBits::e1) {
            return;
        }
        multisampledTexture = backend.getContext().createTexture2D();
        auto& multisampled = static_cast<Texture2D&>(*multisampledTexture);
        multisampled.setSize(colorTexture->getSize());
        multisampled.setFormat(gfx::TexturePixelType::RGBA, type);
        multisampled.setUsage(Texture2DUsage::MultisampledAttachment);
        multisampled.setSamples(samples);
    }

    PremultipliedImage readStillImage() {
        if (!colorTexture) {
            return {};
        }

        const auto& image = static_cast<Texture2D&>(*colorTexture).readImage();
        return image ? image->clone() : PremultipliedImage();
    }

    gfx::Texture2DPtr& getTexture() {
        assert(colorTexture);
        return colorTexture;
    }

    void createRenderPass() {
        if (renderPass) return;

        assert(colorTexture);
        auto& texture = static_cast<Texture2D&>(*colorTexture);

        const auto colorAttachment = vk::AttachmentDescription(vk::AttachmentDescriptionFlags())
                                         .setFormat(texture.getVulkanFormat())
                                         .setSamples(vk::SampleCountFlagBits::e1)
                                         .setLoadOp(vk::AttachmentLoadOp::eClear)
                                         .setStoreOp(vk::AttachmentStoreOp::eStore)
                                         .setStencilLoadOp(vk::AttachmentLoadOp::eDontCare)
                                         .setStencilStoreOp(vk::AttachmentStoreOp::eDontCare)
                                         .setInitialLayout(vk::ImageLayout::eUndefined)
                                         .setFinalLayout(vk::ImageLayout::eShaderReadOnlyOptimal);

        const vk::AttachmentReference colorAttachmentRef(0, vk::ImageLayout::eColorAttachmentOptimal);

        auto subpass = vk::SubpassDescription(vk::SubpassDescriptionFlags())
                           .setPipelineBindPoint(vk::PipelineBindPoint::eGraphics)
                           .setColorAttachments(colorAttachmentRef);

        // With several samples to each pixel, attachment 0 is drawn into, and its mean resolved into attachment 1,
        // the color texture, at the end of the pass.
        std::vector<vk::AttachmentDescription> attachments{colorAttachment};
        const vk::AttachmentReference resolveAttachmentRef(1, vk::ImageLayout::eColorAttachmentOptimal);
        if (multisampledTexture) {
            attachments[0]
                .setSamples(samples)
                .setStoreOp(vk::AttachmentStoreOp::eDontCare)
                .setFinalLayout(vk::ImageLayout::eColorAttachmentOptimal);
            attachments.push_back(
                vk::AttachmentDescription(colorAttachment).setLoadOp(vk::AttachmentLoadOp::eDontCare));
            subpass.setPResolveAttachments(&resolveAttachmentRef);
        }

        const auto subpassSrcStageMask = vk::PipelineStageFlags() | vk::PipelineStageFlagBits::eColorAttachmentOutput |
                                         vk::PipelineStageFlagBits::eLateFragmentTests;

        const auto subpassDstStageMask = vk::PipelineStageFlags() | vk::PipelineStageFlagBits::eColorAttachmentOutput |
                                         vk::PipelineStageFlagBits::eEarlyFragmentTests;

        const auto subpassSrcAccessMask = vk::AccessFlags() | vk::AccessFlagBits::eDepthStencilAttachmentWrite;

        const auto subpassDstAccessMask = vk::AccessFlags() | vk::AccessFlagBits::eColorAttachmentWrite |
                                          vk::AccessFlagBits::eDepthStencilAttachmentWrite;

        const auto subpassDependency = vk::SubpassDependency()
                                           .setSrcSubpass(VK_SUBPASS_EXTERNAL)
                                           .setDstSubpass(0)
                                           .setSrcStageMask(subpassSrcStageMask)
                                           .setDstStageMask(subpassDstStageMask)
                                           .setSrcAccessMask(subpassSrcAccessMask)
                                           .setDstAccessMask(subpassDstAccessMask);

        const auto renderPassCreateInfo = vk::RenderPassCreateInfo()
                                              .setAttachments(attachments)
                                              .setSubpasses(subpass)
                                              .setDependencies(subpassDependency);

        renderPass = backend.getDevice()->createRenderPassUnique(
            renderPassCreateInfo, nullptr, backend.getDispatcher());
    }

    void createFramebuffer() {
        if (framebuffer) {
            backend.getContext<Context>().enqueueDeletion([oldFramebuffer = framebuffer.release()](auto& context_) {
                context_.getBackend().getDevice()->destroyFramebuffer(
                    oldFramebuffer, nullptr, context_.getBackend().getDispatcher());
            });
        }

        auto& texture = static_cast<Texture2D&>(*colorTexture);
        const auto& textureSize = texture.getSize();
        extent.width = textureSize.width;
        extent.height = textureSize.height;

        std::vector<vk::ImageView> views;
        if (multisampledTexture) {
            views.push_back(static_cast<Texture2D&>(*multisampledTexture).getVulkanImageView().get());
        }
        views.push_back(texture.getVulkanImageView().get());

        const auto framebufferCreateInfo = vk::FramebufferCreateInfo()
                                               .setRenderPass(renderPass.get())
                                               .setAttachments(views)
                                               .setWidth(extent.width)
                                               .setHeight(extent.height)
                                               .setLayers(1);

        framebuffer = backend.getDevice()->createFramebufferUnique(
            framebufferCreateInfo, nullptr, backend.getDispatcher());
    }

private:
    const gfx::TextureChannelDataType type;

    gfx::Texture2DPtr colorTexture;
    gfx::Texture2DPtr multisampledTexture;
    vk::UniqueFramebuffer framebuffer;
};

OffscreenTexture::OffscreenTexture(Context& context,
                                   const Size size_,
                                   const gfx::TextureChannelDataType type,
                                   [[maybe_unused]] bool depth,
                                   [[maybe_unused]] bool stencil)
    : gfx::OffscreenTexture(size_, std::make_unique<OffscreenTextureResource>(context.getBackend(), size_, type)) {
    assert(!depth);
    assert(!stencil);
}

void OffscreenTexture::setSamples(const uint32_t samples) {
    getResource<OffscreenTextureResource>().setSamples(samples);
}

bool OffscreenTexture::isRenderable() {
    return true;
}

PremultipliedImage OffscreenTexture::readStillImage() {
    return getResource<OffscreenTextureResource>().readStillImage(); // NOLINT(clang-analyzer-cplusplus.NewDeleteLeaks)
}

const gfx::Texture2DPtr& OffscreenTexture::getTexture() {
    return getResource<OffscreenTextureResource>().getTexture();
}

} // namespace vulkan
} // namespace mln
