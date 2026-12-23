#pragma once

#include <mln/gfx/renderable.hpp>
#include <mln/webgpu/wgpu_cpp_compat.hpp>

#include <cstdlib>
#include <optional>

namespace mln {
namespace webgpu {

class RendererBackend;

class RenderableResource : public gfx::RenderableResource {
protected:
    explicit RenderableResource() = default;

public:
    void bind() override {
        // WebGPU binding happens at the command encoder level
        // This is a no-op for now
    }

    virtual void swap() {
        // Renderable resources that require a swap function to be called
        // explicitly can override this method.
    }

    virtual const mln::webgpu::RendererBackend& getBackend() const = 0;
    virtual const WGPUCommandEncoder& getCommandEncoder() const = 0;
    virtual WGPURenderPassEncoder getRenderPassEncoder() const = 0;

    /**
     * Obtain a texture view that should be bound as the color attachment for
     * the render pass targeting this resource. Implementations should return a
     * valid `WGPUTextureView` or `nullptr` if the resource relies on the
     * backend to supply the swapchain view (e.g. default framebuffer).
     */
    virtual WGPUTextureView getColorTextureView() { return nullptr; }

    virtual std::optional<wgpu::TextureFormat> getColorTextureFormat() const { return std::nullopt; }

    /// The view that the color attachment is resolved into at the end of the render pass, when it is drawn with
    /// several samples to each pixel, or `nullptr`.
    virtual WGPUTextureView getResolveTextureView() { return nullptr; }

    /// The samples to each pixel of the color and depth/stencil attachments
    virtual uint32_t getSampleCount() const { return 1; }

    /**
     * Obtain a depth/stencil texture view for the render pass if the resource
     * manages one. Returning `nullptr` indicates that the backend-provided
     * depth/stencil view (if any) should be used instead.
     */
    virtual WGPUTextureView getDepthStencilTextureView() { return nullptr; }

    virtual std::optional<wgpu::TextureFormat> getDepthStencilTextureFormat() const { return std::nullopt; }
};

} // namespace webgpu
} // namespace mln
