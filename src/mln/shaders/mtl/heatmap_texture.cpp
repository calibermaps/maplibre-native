#include <mln/shaders/mtl/heatmap_texture.hpp>
#include <mln/shaders/shader_defines.hpp>

namespace mln {
namespace shaders {

using HeatmapTextureShaderSource = ShaderSource<BuiltIn::HeatmapTextureShader, gfx::Backend::Type::Metal>;

const std::array<AttributeInfo, 1> HeatmapTextureShaderSource::attributes = {
    AttributeInfo{0, gfx::AttributeDataType::Short2, heatmapTextureUBOCount + 0, idHeatmapPosVertexAttribute},
};
const std::array<TextureInfo, 3> HeatmapTextureShaderSource::textures = {
    TextureInfo{0, idHeatmapImageTexture},
    TextureInfo{1, idHeatmapColorRampTexture},
    TextureInfo{2, idHeatmapDepthTexture},
};

using HeatmapBlurShaderSource = ShaderSource<BuiltIn::HeatmapBlurShader, gfx::Backend::Type::Metal>;

const std::array<AttributeInfo, 1> HeatmapBlurShaderSource::attributes = {
    AttributeInfo{0, gfx::AttributeDataType::Short2, heatmapBlurUBOCount + 0, idHeatmapPosVertexAttribute},
};
const std::array<TextureInfo, 2> HeatmapBlurShaderSource::textures = {
    TextureInfo{0, idHeatmapImageTexture},
    TextureInfo{1, idHeatmapScaleTexture},
};

using HeatmapBlurShaderSource = ShaderSource<BuiltIn::HeatmapBlurShader, gfx::Backend::Type::Metal>;

const std::array<AttributeInfo, 1> HeatmapBlurShaderSource::attributes = {
    AttributeInfo{0, gfx::AttributeDataType::Short2, heatmapBlurUBOCount + 0, idHeatmapPosVertexAttribute},
};
const std::array<TextureInfo, 1> HeatmapBlurShaderSource::textures = {
    TextureInfo{0, idHeatmapImageTexture},
};

} // namespace shaders
} // namespace mln
