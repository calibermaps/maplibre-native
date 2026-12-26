#include <mln/shaders/mtl/heatmap.hpp>
#include <mln/shaders/shader_defines.hpp>

namespace mln {
namespace shaders {

using HeatmapShaderSource = ShaderSource<BuiltIn::HeatmapShader, gfx::Backend::Type::Metal>;

const std::array<AttributeInfo, 3> HeatmapShaderSource::attributes = {
    AttributeInfo{0, gfx::AttributeDataType::Short2, heatmapUBOCount + 0, idHeatmapPosVertexAttribute},

    // Data driven
    AttributeInfo{1, gfx::AttributeDataType::Float2, heatmapUBOCount + 1, idHeatmapWeightVertexAttribute},
    AttributeInfo{2, gfx::AttributeDataType::Float2, heatmapUBOCount + 1, idHeatmapRadiusVertexAttribute},
};
const std::array<TextureInfo, 2> HeatmapShaderSource::textures = {
    TextureInfo{0, idHeatmapDEMTexture},
    TextureInfo{1, idHeatmapDepthTexture},
};

using HeatmapLineShaderSource = ShaderSource<BuiltIn::HeatmapLineShader, gfx::Backend::Type::Metal>;

const std::array<AttributeInfo, 4> HeatmapLineShaderSource::attributes = {
    AttributeInfo{0, gfx::AttributeDataType::Short4, heatmapUBOCount + 0, idHeatmapSegmentVertexAttribute},
    AttributeInfo{1, gfx::AttributeDataType::Short2, heatmapUBOCount + 0, idHeatmapCornerVertexAttribute},

    // Data driven
    AttributeInfo{2, gfx::AttributeDataType::Float2, heatmapUBOCount + 1, idHeatmapWeightVertexAttribute},
    AttributeInfo{3, gfx::AttributeDataType::Float2, heatmapUBOCount + 1, idHeatmapRadiusVertexAttribute},
};
const std::array<TextureInfo, 1> HeatmapLineShaderSource::textures = {
    TextureInfo{0, idHeatmapDEMTexture},
};

using HeatmapFillShaderSource = ShaderSource<BuiltIn::HeatmapFillShader, gfx::Backend::Type::Metal>;

const std::array<AttributeInfo, 3> HeatmapFillShaderSource::attributes = {
    AttributeInfo{0, gfx::AttributeDataType::Short2, heatmapUBOCount + 0, idHeatmapPosVertexAttribute},

    // Data driven
    AttributeInfo{1, gfx::AttributeDataType::Float2, heatmapUBOCount + 1, idHeatmapWeightVertexAttribute},
    AttributeInfo{2, gfx::AttributeDataType::Float2, heatmapUBOCount + 1, idHeatmapRadiusVertexAttribute},
};
const std::array<TextureInfo, 1> HeatmapFillShaderSource::textures = {
    TextureInfo{0, idHeatmapDEMTexture},
};

using HeatmapScaleShaderSource = ShaderSource<BuiltIn::HeatmapScaleShader, gfx::Backend::Type::Metal>;

const std::array<AttributeInfo, 1> HeatmapScaleShaderSource::attributes = {
    AttributeInfo{0, gfx::AttributeDataType::Short2, heatmapUBOCount + 0, idHeatmapPosVertexAttribute},
};
const std::array<TextureInfo, 1> HeatmapScaleShaderSource::textures = {
    TextureInfo{0, idHeatmapDEMTexture},
};

} // namespace shaders
} // namespace mln
