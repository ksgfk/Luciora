#include "spirv_dxil.h"
#include <luciora/shader/spirv_dxil_translator.h>
#include <spirv-tools/libspirv.hpp>
#include <cstdio>
#include <exception>
#include <fstream>

namespace luciora::test {

int RunSpirvDxilTests(int argc, char** argv) try {
    namespace compiler = luciora::compiler;
    spvtools::SpirvTools tools(SPV_ENV_VULKAN_1_2);
    std::vector<uint32_t> words;
    for (int k = 1; k < argc; k++) {
        std::ifstream file(argv[k], std::ios::binary | std::ios::ate);
        if (!file || file.tellg() <= 0 || file.tellg() > 16777216 || file.tellg() % 4) return 5;
        words.resize(size_t(file.tellg()) / 4);
        file.seekg(0);
        file.read(reinterpret_cast<char*>(words.data()), words.size() * 4);
        if (!compiler::ValidateDxil(compiler::TranslateDxil(words))) {
            std::string assembly;
            tools.Disassemble(words, &assembly);
            std::fprintf(stderr, "%s\n%s\n", argv[k], assembly.c_str());
            return 6;
        }
    }
    words.clear();
    const char* source = R"(
OpCapability Shader
OpMemoryModel Logical GLSL450
OpEntryPoint Vertex %main "VSMain" %in %out
OpDecorate %in Location 0
OpDecorate %out BuiltIn Position
%void = OpTypeVoid
%func = OpTypeFunction %void
%float = OpTypeFloat 32
%vec = OpTypeVector %float 4
%pi = OpTypePointer Input %vec
%po = OpTypePointer Output %vec
%in = OpVariable %pi Input
%out = OpVariable %po Output
%main = OpFunction %void None %func
%entry = OpLabel
%v = OpLoad %vec %in
OpStore %out %v
OpReturn
OpFunctionEnd
)";
    if (!tools.Assemble(source, &words)) return 1;
    auto iface = compiler::ReflectSpirv(words);
    if (!iface || iface->Vertices.size() != 1 || iface->Vertices[0].Width != 4) return 2;
    auto code = compiler::TranslateDxil(words);
    if (!compiler::ValidateDxil(code)) return 3;
    words[5] = 0;
    if (compiler::ReflectSpirv(words) || !compiler::TranslateDxil(words).empty()) return 4;
    // The point wrapper and Sodium fetch packed data from texel and storage buffers.
    const char* packed = R"(
OpCapability Shader
OpCapability SampledBuffer
OpMemoryModel Logical GLSL450
OpEntryPoint Vertex %main "main" %vertex %out %tex %draw %raw
OpName %params "LcDrawBases"
OpName %data "Heap"
OpDecorate %vertex BuiltIn VertexIndex
OpDecorate %out BuiltIn Position
OpDecorate %tex DescriptorSet 2
OpDecorate %tex Binding 1
OpDecorate %draw DescriptorSet 3
OpDecorate %draw Binding 0
OpDecorate %params Block
OpMemberDecorate %params 0 Offset 0
OpDecorate %raw DescriptorSet 1
OpDecorate %raw Binding 0
OpDecorate %data Block
OpMemberDecorate %data 0 Offset 0
OpMemberDecorate %data 0 NonWritable
OpDecorate %array ArrayStride 4
%void = OpTypeVoid
%fn = OpTypeFunction %void
%f = OpTypeFloat 32
%u = OpTypeInt 32 0
%i = OpTypeInt 32 1
%zero = OpConstant %u 0
%eight = OpConstant %u 8
%one = OpConstant %f 1
%float4 = OpTypeVector %f 4
%uint4 = OpTypeVector %u 4
%image = OpTypeImage %u Buffer 0 0 0 1 Unknown
%params = OpTypeStruct %uint4
%array = OpTypeRuntimeArray %u
%data = OpTypeStruct %array
%pi = OpTypePointer Input %i
%po = OpTypePointer Output %float4
%pt = OpTypePointer UniformConstant %image
%pc = OpTypePointer Uniform %params
%pu = OpTypePointer Uniform %u
%pr = OpTypePointer StorageBuffer %data
%pb = OpTypePointer StorageBuffer %u
%vertex = OpVariable %pi Input
%out = OpVariable %po Output
%tex = OpVariable %pt UniformConstant
%draw = OpVariable %pc Uniform
%raw = OpVariable %pr StorageBuffer
%main = OpFunction %void None %fn
%entry = OpLabel
%id = OpLoad %i %vertex
%bits = OpBitcast %u %id
%ptr = OpAccessChain %pu %draw %zero %zero
%base = OpLoad %u %ptr
%index = OpIAdd %u %bits %base
%handle = OpLoad %image %tex
%quads = OpImageFetch %uint4 %handle %index
%word = OpCompositeExtract %u %quads 0
%p = OpAccessChain %pb %raw %zero %index
%tag = OpLoad %u %p
%byte = OpBitFieldUExtract %u %word %eight %eight
%signed = OpBitcast %i %tag
%normal = OpBitFieldSExtract %i %signed %zero %eight
%x = OpConvertUToF %f %byte
%y = OpConvertSToF %f %normal
%v = OpCompositeConstruct %float4 %x %y %one %one
OpStore %out %v
OpReturn
OpFunctionEnd
)";
    words.clear();
    if (!tools.Assemble(packed, &words)) return 7;
    iface = compiler::ReflectSpirv(words);
    if (!iface || iface->Bindings.size() != 3 || !compiler::ValidateDxil(compiler::TranslateDxil(words))) return 8;
    // OIT writes to multiple render targets after divergent control flow.
    const char* oit = R"(
OpCapability Shader
OpMemoryModel Logical GLSL450
OpEntryPoint Fragment %main "PSMain" %coord %bins
OpExecutionMode %main OriginUpperLeft
OpDecorate %coord BuiltIn FragCoord
OpDecorate %bins Location 0
%void = OpTypeVoid
%fn = OpTypeFunction %void
%f = OpTypeFloat 32
%u = OpTypeInt 32 0
%bool = OpTypeBool
%zero = OpConstant %u 0
%one = OpConstant %u 1
%two = OpConstant %u 2
%four = OpTypeVector %f 4
%targets = OpTypeArray %four %two
%pi = OpTypePointer Input %four
%po = OpTypePointer Output %targets
%pv = OpTypePointer Output %four
%coord = OpVariable %pi Input
%bins = OpVariable %po Output
%main = OpFunction %void None %fn
%entry = OpLabel
%position = OpLoad %four %coord
%x = OpCompositeExtract %f %position 0
%value = OpConvertFToU %u %x
OpSelectionMerge %merge None
OpSwitch %value %b 0 %drop 1 %a
%drop = OpLabel
OpKill
%a = OpLabel
%a1 = OpFNegate %four %position
OpBranch %merge
%b = OpLabel
%b1 = OpVectorShuffle %four %position %position 1 2 3 0
OpBranch %merge
%merge = OpLabel
%color = OpPhi %four %a1 %a %b1 %b
%p0 = OpAccessChain %pv %bins %zero
%p1 = OpAccessChain %pv %bins %one
OpStore %p0 %color
OpStore %p1 %position
OpReturn
OpFunctionEnd
)";
    words.clear();
    if (!tools.Assemble(oit, &words) || !compiler::ValidateDxil(compiler::TranslateDxil(words))) return 9;
    auto partial = words;
    partial.pop_back();
    if (compiler::ReflectSpirv(partial) || !compiler::TranslateDxil(partial).empty()) return 10;
    words[0] = 0;
    if (compiler::ReflectSpirv(words) || !compiler::TranslateDxil(words).empty()) return 11;
    return 0;
} catch (const std::exception& failure) {
    std::fprintf(stderr, "%s\n", failure.what());
    return 12;
}

}  // namespace luciora::test

int main(int argc, char** argv) {
    return luciora::test::RunSpirvDxilTests(argc, argv);
}
