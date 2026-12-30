#include <mln/shaders/webgpu/heatmap_texture.hpp>
#include <mln/shaders/shader_defines.hpp>
#include <mln/shaders/heatmap_texture_layer_ubo.hpp>

namespace mln {
namespace shaders {

using HeatmapTextureShaderSource = ShaderSource<BuiltIn::HeatmapTextureShader, gfx::Backend::Type::WebGPU>;

const std::array<AttributeInfo, 1> HeatmapTextureShaderSource::attributes = {
    AttributeInfo{5, gfx::AttributeDataType::Short2, idHeatmapPosVertexAttribute},
};
const std::array<TextureInfo, 3> HeatmapTextureShaderSource::textures = {
    TextureInfo{0, idHeatmapImageTexture},
    TextureInfo{1, idHeatmapColorRampTexture},
    TextureInfo{3, idHeatmapDepthTexture},
};

using HeatmapBlurShaderSource = ShaderSource<BuiltIn::HeatmapBlurShader, gfx::Backend::Type::WebGPU>;

const std::array<AttributeInfo, 1> HeatmapBlurShaderSource::attributes = {
    AttributeInfo{5, gfx::AttributeDataType::Short2, idHeatmapPosVertexAttribute},
};
const std::array<TextureInfo, 2> HeatmapBlurShaderSource::textures = {TextureInfo{0, idHeatmapImageTexture},
                                                                      TextureInfo{2, idHeatmapScaleTexture}};

using HeatmapBlurShaderSource = ShaderSource<BuiltIn::HeatmapBlurShader, gfx::Backend::Type::WebGPU>;

const std::array<AttributeInfo, 1> HeatmapBlurShaderSource::attributes = {
    AttributeInfo{5, gfx::AttributeDataType::Short2, idHeatmapPosVertexAttribute},
};
const std::array<TextureInfo, 1> HeatmapBlurShaderSource::textures = {TextureInfo{0, idHeatmapImageTexture}};

} // namespace shaders
} // namespace mln
