#pragma once

#include <mln/gfx/renderable.hpp>
#include <mln/util/image.hpp>

namespace mln {
namespace gfx {

class Texture;
class Texture2D;
using Texture2DPtr = std::shared_ptr<Texture2D>;

class OffscreenTexture : public gfx::Renderable {
protected:
    OffscreenTexture(const Size size_, std::unique_ptr<RenderableResource> resource_)
        : gfx::Renderable(size_, std::move(resource_)) {}

public:
    ~OffscreenTexture() override = default;

    /// Draw with up to `samples` samples to each pixel, as many as the device can. Each pixel of the texture is
    /// then the mean of them. To be called before the texture is first drawn into.
    virtual void setSamples(uint32_t samples) = 0;

    virtual bool isRenderable() = 0;

    virtual PremultipliedImage readStillImage() = 0;

    virtual const gfx::Texture2DPtr& getTexture() = 0;
};

} // namespace gfx
} // namespace mln
