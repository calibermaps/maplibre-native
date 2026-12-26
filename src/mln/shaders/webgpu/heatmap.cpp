#include <mln/shaders/webgpu/heatmap.hpp>
#include <mln/shaders/shader_defines.hpp>
#include <mln/shaders/heatmap_layer_ubo.hpp>

namespace mln {
namespace shaders {

using HeatmapShaderSource = ShaderSource<BuiltIn::HeatmapShader, gfx::Backend::Type::WebGPU>;

const std::array<AttributeInfo, 3> HeatmapShaderSource::attributes = {
    AttributeInfo{0, gfx::AttributeDataType::Short2, idHeatmapPosVertexAttribute},
    AttributeInfo{1, gfx::AttributeDataType::Float2, idHeatmapWeightVertexAttribute},
    AttributeInfo{2, gfx::AttributeDataType::Float2, idHeatmapRadiusVertexAttribute},
};
const std::array<TextureInfo, 2> HeatmapShaderSource::textures = {
    TextureInfo{0, idHeatmapDEMTexture},
    TextureInfo{2, idHeatmapDepthTexture},
};

using HeatmapLineShaderSource = ShaderSource<BuiltIn::HeatmapLineShader, gfx::Backend::Type::WebGPU>;

const std::array<AttributeInfo, 4> HeatmapLineShaderSource::attributes = {
    AttributeInfo{0, gfx::AttributeDataType::Short4, idHeatmapSegmentVertexAttribute},
    AttributeInfo{1, gfx::AttributeDataType::Short2, idHeatmapCornerVertexAttribute},
    AttributeInfo{2, gfx::AttributeDataType::Float2, idHeatmapWeightVertexAttribute},
    AttributeInfo{3, gfx::AttributeDataType::Float2, idHeatmapRadiusVertexAttribute},
};
const std::array<TextureInfo, 1> HeatmapLineShaderSource::textures = {
    TextureInfo{0, idHeatmapDEMTexture},
};

using HeatmapFillShaderSource = ShaderSource<BuiltIn::HeatmapFillShader, gfx::Backend::Type::WebGPU>;

const std::array<AttributeInfo, 3> HeatmapFillShaderSource::attributes = {
    AttributeInfo{0, gfx::AttributeDataType::Short2, idHeatmapPosVertexAttribute},
    AttributeInfo{1, gfx::AttributeDataType::Float2, idHeatmapWeightVertexAttribute},
    AttributeInfo{2, gfx::AttributeDataType::Float2, idHeatmapRadiusVertexAttribute},
};
const std::array<TextureInfo, 1> HeatmapFillShaderSource::textures = {
    TextureInfo{0, idHeatmapDEMTexture},
};

using HeatmapScaleShaderSource = ShaderSource<BuiltIn::HeatmapScaleShader, gfx::Backend::Type::WebGPU>;

const std::array<AttributeInfo, 1> HeatmapScaleShaderSource::attributes = {
    AttributeInfo{0, gfx::AttributeDataType::Short2, idHeatmapPosVertexAttribute},
};
const std::array<TextureInfo, 1> HeatmapScaleShaderSource::textures = {
    TextureInfo{0, idHeatmapDEMTexture},
};

} // namespace shaders
} // namespace mln
