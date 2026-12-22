#include "gfx/maxwell_shader.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <unordered_map>

namespace b2::gfx {

namespace {

// =============================================================================
// Minimal, Self-Contained SPIR-V 1.5 Binary Builder (Zero External Dependencies)
// =============================================================================

namespace spv {
constexpr u32 kMagic = 0x07230203u;
constexpr u32 kVersion15 = 0x00010500u;

// Opcodes
[[maybe_unused]] constexpr u32 OpNop = 0;
constexpr u32 OpExtInstImport = 11;
constexpr u32 OpExtInst = 12;
constexpr u32 OpMemoryModel = 14;
constexpr u32 OpEntryPoint = 15;
constexpr u32 OpExecutionMode = 16;
constexpr u32 OpCapability = 17;
constexpr u32 OpTypeVoid = 19;
constexpr u32 OpTypeBool = 20;
constexpr u32 OpTypeInt = 21;
constexpr u32 OpTypeFloat = 22;
constexpr u32 OpTypeVector = 23;
constexpr u32 OpTypeImage = 25;
constexpr u32 OpTypeSampler = 26;
constexpr u32 OpTypeSampledImage = 27;
constexpr u32 OpTypeArray = 28;
constexpr u32 OpTypeStruct = 30;
constexpr u32 OpTypePointer = 32;
constexpr u32 OpTypeFunction = 33;
constexpr u32 OpConstantTrue = 41;
constexpr u32 OpConstantFalse = 42;
constexpr u32 OpConstant = 43;
[[maybe_unused]] constexpr u32 OpConstantComposite = 44;
constexpr u32 OpFunction = 54;
constexpr u32 OpFunctionEnd = 56;
constexpr u32 OpVariable = 59;
constexpr u32 OpLoad = 61;
constexpr u32 OpStore = 62;
constexpr u32 OpAccessChain = 65;
constexpr u32 OpDecorate = 71;
constexpr u32 OpMemberDecorate = 72;
constexpr u32 OpCompositeConstruct = 80;
constexpr u32 OpCompositeExtract = 81;
constexpr u32 OpSampledImage = 86;
constexpr u32 OpImageSampleImplicitLod = 87;
constexpr u32 OpImageSampleExplicitLod = 88;
constexpr u32 OpImageSampleDrefImplicitLod = 90;
constexpr u32 OpImageSampleDrefExplicitLod = 91;
constexpr u32 OpConvertFToU = 109;
constexpr u32 OpConvertFToS = 110;
constexpr u32 OpConvertSToF = 111;
constexpr u32 OpConvertUToF = 112;
constexpr u32 OpBitcast = 124;
[[maybe_unused]] constexpr u32 OpSNegate = 126;
constexpr u32 OpFNegate = 127;
constexpr u32 OpIAdd = 128;
constexpr u32 OpFAdd = 129;
constexpr u32 OpISub = 130;
[[maybe_unused]] constexpr u32 OpFSub = 131;
[[maybe_unused]] constexpr u32 OpIMul = 132;
constexpr u32 OpFMul = 133;
constexpr u32 OpFDiv = 136;
[[maybe_unused]] constexpr u32 OpLogicalEqual = 164;
constexpr u32 OpLogicalNotEqual = 165;
constexpr u32 OpLogicalOr = 166;
constexpr u32 OpLogicalAnd = 167;
constexpr u32 OpLogicalNot = 168;
constexpr u32 OpSelect = 169;
constexpr u32 OpIEqual = 170;
constexpr u32 OpINotEqual = 171;
constexpr u32 OpUGreaterThan = 172;
constexpr u32 OpSGreaterThan = 173;
constexpr u32 OpUGreaterThanEqual = 174;
constexpr u32 OpSGreaterThanEqual = 175;
constexpr u32 OpULessThan = 176;
constexpr u32 OpSLessThan = 177;
constexpr u32 OpULessThanEqual = 178;
constexpr u32 OpSLessThanEqual = 179;
constexpr u32 OpFOrdEqual = 180;
constexpr u32 OpFUnordEqual = 181;
constexpr u32 OpFOrdNotEqual = 182;
constexpr u32 OpFUnordNotEqual = 183;
constexpr u32 OpFOrdLessThan = 184;
constexpr u32 OpFUnordLessThan = 185;
constexpr u32 OpFOrdGreaterThan = 186;
constexpr u32 OpFUnordGreaterThan = 187;
constexpr u32 OpFOrdLessThanEqual = 188;
constexpr u32 OpFUnordLessThanEqual = 189;
constexpr u32 OpFOrdGreaterThanEqual = 190;
constexpr u32 OpFUnordGreaterThanEqual = 191;
constexpr u32 OpShiftRightLogical = 194;
constexpr u32 OpShiftRightArithmetic = 195;
constexpr u32 OpShiftLeftLogical = 196;
constexpr u32 OpBitwiseOr = 197;
constexpr u32 OpBitwiseXor = 198;
constexpr u32 OpBitwiseAnd = 199;
constexpr u32 OpNot = 200;
[[maybe_unused]] constexpr u32 OpBitFieldInsert = 201;
[[maybe_unused]] constexpr u32 OpBitFieldSExtract = 202;
[[maybe_unused]] constexpr u32 OpBitFieldUExtract = 203;
constexpr u32 OpLoopMerge = 246;
constexpr u32 OpSelectionMerge = 247;
constexpr u32 OpLabel = 248;
constexpr u32 OpBranch = 249;
constexpr u32 OpBranchConditional = 250;
constexpr u32 OpSwitch = 251;
constexpr u32 OpKill = 252;
constexpr u32 OpReturn = 253;
constexpr u32 OpIsNan = 156;
constexpr u32 OpExtension = 10;

// Capabilities
constexpr u32 CapShader = 1;
[[maybe_unused]] constexpr u32 CapImageQuery = 50;
constexpr u32 CapShaderNonUniform = 5301;
constexpr u32 CapSampledImageArrayNonUniformIndexing = 5307;

// Execution Models
constexpr u32 ExecModelVertex = 0;
constexpr u32 ExecModelFragment = 4;

// Execution Modes
constexpr u32 ExecModeOriginUpperLeft = 7;

// Storage Classes
constexpr u32 SCInput = 1;
constexpr u32 SCUniform = 2;
constexpr u32 SCOutput = 3;
constexpr u32 SCUniformConstant = 0;
constexpr u32 SCFunction = 7;
constexpr u32 SCPushConstant = 9;

// Decorations
constexpr u32 DecBlock = 2;
constexpr u32 DecArrayStride = 6;
constexpr u32 DecBuiltIn = 11;
constexpr u32 DecNoPerspective = 13;
constexpr u32 DecFlat = 14;
constexpr u32 DecLocation = 30;
constexpr u32 DecBinding = 33;
constexpr u32 DecDescriptorSet = 34;
constexpr u32 DecOffset = 35;
constexpr u32 DecNonUniform = 5300;

// BuiltIns
constexpr u32 BuiltInPosition = 0;
constexpr u32 BuiltInPointSize = 1;
constexpr u32 BuiltInFragCoord = 15;
constexpr u32 BuiltInPointCoord = 16;
constexpr u32 BuiltInFrontFacing = 17;
constexpr u32 BuiltInVertexIndex = 42;
constexpr u32 BuiltInInstanceIndex = 43;

// GLSL.std.450 ExtInst IDs
constexpr u32 GLSL_RoundEven = 2;
constexpr u32 GLSL_Trunc = 3;
constexpr u32 GLSL_FAbs = 4;
[[maybe_unused]] constexpr u32 GLSL_SAbs = 5;
constexpr u32 GLSL_Floor = 8;
constexpr u32 GLSL_Ceil = 9;
[[maybe_unused]] constexpr u32 GLSL_Fract = 10;
constexpr u32 GLSL_Sin = 13;
constexpr u32 GLSL_Cos = 14;
constexpr u32 GLSL_Exp2 = 29;
constexpr u32 GLSL_Log2 = 30;
constexpr u32 GLSL_Sqrt = 31;
constexpr u32 GLSL_InverseSqrt = 32;
constexpr u32 GLSL_FMin = 37;
[[maybe_unused]] constexpr u32 GLSL_UMin = 38;
[[maybe_unused]] constexpr u32 GLSL_SMin = 39;
constexpr u32 GLSL_FMax = 40;
[[maybe_unused]] constexpr u32 GLSL_UMax = 41;
[[maybe_unused]] constexpr u32 GLSL_SMax = 42;
constexpr u32 GLSL_FClamp = 43;
constexpr u32 GLSL_Fma = 50;

// Image Dim
constexpr u32 Dim2D = 1;
[[maybe_unused]] constexpr u32 Dim3D = 2;
[[maybe_unused]] constexpr u32 DimCube = 3;

}  // namespace spv

class SpirvBuilder {
public:
    u32 alloc_id() { return next_id_++; }

    static void emit_op(std::vector<u32>& buf, u32 op, std::initializer_list<u32> args) {
        buf.push_back((static_cast<u32>(args.size() + 1) << 16) | op);
        for (u32 a : args) buf.push_back(a);
    }

    static void emit_op_vec(std::vector<u32>& buf, u32 op, const std::vector<u32>& args) {
        buf.push_back((static_cast<u32>(args.size() + 1) << 16) | op);
        for (u32 a : args) buf.push_back(a);
    }

    static void append_string(std::vector<u32>& args, const char* s) {
        const std::size_t len = std::strlen(s) + 1;
        const std::size_t words = (len + 3) / 4;
        const std::size_t base = args.size();
        args.resize(base + words, 0);
        std::memcpy(&args[base], s, len);
    }

    void add_capability(u32 cap) {
        if (caps_set_.insert(cap).second) emit_op(caps_, spv::OpCapability, {cap});
    }
    void add_extension(const char* ext) {
        if (exts_set_.insert(ext).second) {
            std::vector<u32> a;
            append_string(a, ext);
            emit_op_vec(exts_, spv::OpExtension, a);
        }
    }

    void decorate(u32 id, u32 dec, std::initializer_list<u32> extra = {}) {
        std::vector<u32> a = {id, dec};
        for (u32 e : extra) a.push_back(e);
        emit_op_vec(annots_, spv::OpDecorate, a);
    }
    void member_decorate(u32 st, u32 member, u32 dec, std::initializer_list<u32> extra = {}) {
        std::vector<u32> a = {st, member, dec};
        for (u32 e : extra) a.push_back(e);
        emit_op_vec(annots_, spv::OpMemberDecorate, a);
    }

    void init_base_types() {
        add_capability(spv::CapShader);
        glsl_ext_ = alloc_id();
        {
            std::vector<u32> a = {glsl_ext_};
            append_string(a, "GLSL.std.450");
            emit_op_vec(ext_imports_, spv::OpExtInstImport, a);
        }

        t_void_ = alloc_id();  emit_op(types_, spv::OpTypeVoid, {t_void_});
        t_fn_ = alloc_id();    emit_op(types_, spv::OpTypeFunction, {t_fn_, t_void_});
        t_bool_ = alloc_id();  emit_op(types_, spv::OpTypeBool, {t_bool_});
        t_u32_ = alloc_id();   emit_op(types_, spv::OpTypeInt, {t_u32_, 32, 0});
        t_i32_ = alloc_id();   emit_op(types_, spv::OpTypeInt, {t_i32_, 32, 1});
        t_f32_ = alloc_id();   emit_op(types_, spv::OpTypeFloat, {t_f32_, 32});
        t_v2f_ = alloc_id();   emit_op(types_, spv::OpTypeVector, {t_v2f_, t_f32_, 2});
        t_v3f_ = alloc_id();   emit_op(types_, spv::OpTypeVector, {t_v3f_, t_f32_, 3});
        t_v4f_ = alloc_id();   emit_op(types_, spv::OpTypeVector, {t_v4f_, t_f32_, 4});
        t_v4u_ = alloc_id();   emit_op(types_, spv::OpTypeVector, {t_v4u_, t_u32_, 4});
        t_v4i_ = alloc_id();   emit_op(types_, spv::OpTypeVector, {t_v4i_, t_i32_, 4});

        t_ptr_fn_u32_ = alloc_id();   emit_op(types_, spv::OpTypePointer, {t_ptr_fn_u32_, spv::SCFunction, t_u32_});
        t_ptr_fn_bool_ = alloc_id();  emit_op(types_, spv::OpTypePointer, {t_ptr_fn_bool_, spv::SCFunction, t_bool_});
        t_ptr_in_v2f_ = alloc_id();   emit_op(types_, spv::OpTypePointer, {t_ptr_in_v2f_, spv::SCInput, t_v2f_});
        t_ptr_in_v4f_ = alloc_id();   emit_op(types_, spv::OpTypePointer, {t_ptr_in_v4f_, spv::SCInput, t_v4f_});
        t_ptr_in_v4u_ = alloc_id();   emit_op(types_, spv::OpTypePointer, {t_ptr_in_v4u_, spv::SCInput, t_v4u_});
        t_ptr_in_v4i_ = alloc_id();   emit_op(types_, spv::OpTypePointer, {t_ptr_in_v4i_, spv::SCInput, t_v4i_});
        t_ptr_in_bool_ = alloc_id();  emit_op(types_, spv::OpTypePointer, {t_ptr_in_bool_, spv::SCInput, t_bool_});
        t_ptr_out_f32_ = alloc_id();  emit_op(types_, spv::OpTypePointer, {t_ptr_out_f32_, spv::SCOutput, t_f32_});
        t_ptr_out_v4f_ = alloc_id();  emit_op(types_, spv::OpTypePointer, {t_ptr_out_v4f_, spv::SCOutput, t_v4f_});
        t_ptr_in_i32_ = alloc_id();   emit_op(types_, spv::OpTypePointer, {t_ptr_in_i32_, spv::SCInput, t_i32_});
        t_ptr_uni_u32_ = alloc_id(); emit_op(types_, spv::OpTypePointer, {t_ptr_uni_u32_, spv::SCUniform, t_u32_});
        t_ptr_pc_f32_ = alloc_id();  emit_op(types_, spv::OpTypePointer, {t_ptr_pc_f32_, spv::SCPushConstant, t_f32_});
        t_ptr_pc_u32_ = alloc_id();  emit_op(types_, spv::OpTypePointer, {t_ptr_pc_u32_, spv::SCPushConstant, t_u32_});

        c_true_ = alloc_id();  emit_op(types_, spv::OpConstantTrue, {t_bool_, c_true_});
        c_false_ = alloc_id(); emit_op(types_, spv::OpConstantFalse, {t_bool_, c_false_});
        c_u0_ = const_u32(0);
        c_u1_ = const_u32(1);
        c_f0_ = const_f32(0.0f);
        c_f1_ = const_f32(1.0f);
    }

    u32 const_u32(u32 v) {
        auto it = u32_consts_.find(v);
        if (it != u32_consts_.end()) return it->second;
        const u32 id = alloc_id();
        emit_op(types_, spv::OpConstant, {t_u32_, id, v});
        u32_consts_[v] = id;
        return id;
    }

    u32 const_i32(i32 v) {
        const u32 bits = static_cast<u32>(v);
        auto it = i32_consts_.find(bits);
        if (it != i32_consts_.end()) return it->second;
        const u32 id = alloc_id();
        emit_op(types_, spv::OpConstant, {t_i32_, id, bits});
        i32_consts_[bits] = id;
        return id;
    }

    u32 const_f32(float v) {
        u32 bits = 0;
        std::memcpy(&bits, &v, 4);
        auto it = f32_consts_.find(bits);
        if (it != f32_consts_.end()) return it->second;
        const u32 id = alloc_id();
        emit_op(types_, spv::OpConstant, {t_f32_, id, bits});
        f32_consts_[bits] = id;
        return id;
    }

    u32 add_global_var(u32 ptr_type, u32 storage_class) {
        const u32 id = alloc_id();
        emit_op(types_, spv::OpVariable, {ptr_type, id, storage_class});
        return id;
    }

    u32 ensure_push_constants() {
        if (pc_var_) return pc_var_;
        // struct Push { float y_flip; float alpha_ref; uint alpha_func; uint flags; }
        const u32 st = alloc_id();
        emit_op(types_, spv::OpTypeStruct, {st, t_f32_, t_f32_, t_u32_, t_u32_});
        decorate(st, spv::DecBlock);
        member_decorate(st, 0, spv::DecOffset, {0});
        member_decorate(st, 1, spv::DecOffset, {4});
        member_decorate(st, 2, spv::DecOffset, {8});
        member_decorate(st, 3, spv::DecOffset, {12});
        const u32 ptr = alloc_id();
        emit_op(types_, spv::OpTypePointer, {ptr, spv::SCPushConstant, st});
        pc_var_ = add_global_var(ptr, spv::SCPushConstant);
        return pc_var_;
    }

    u32 ensure_cbuf_var(u32 desc_set, u32 bank) {
        auto it = cbuf_vars_.find(bank);
        if (it != cbuf_vars_.end()) return it->second;
        if (!cbuf_ptr_type_) {
            const u32 arr_len = const_u32(4096);  // 4096 * 16 = 64 KiB
            const u32 arr = alloc_id();
            emit_op(types_, spv::OpTypeArray, {arr, t_v4u_, arr_len});
            decorate(arr, spv::DecArrayStride, {16});
            const u32 st = alloc_id();
            emit_op(types_, spv::OpTypeStruct, {st, arr});
            decorate(st, spv::DecBlock);
            member_decorate(st, 0, spv::DecOffset, {0});
            cbuf_ptr_type_ = alloc_id();
            emit_op(types_, spv::OpTypePointer, {cbuf_ptr_type_, spv::SCUniform, st});
        }
        const u32 var = add_global_var(cbuf_ptr_type_, spv::SCUniform);
        decorate(var, spv::DecDescriptorSet, {desc_set});
        decorate(var, spv::DecBinding, {bank});
        cbuf_vars_[bank] = var;
        return var;
    }

    void ensure_bindless_samplers() {
        if (sampler_arr_var_) return;
        add_capability(spv::CapShaderNonUniform);
        add_capability(spv::CapSampledImageArrayNonUniformIndexing);
        add_extension("SPV_EXT_descriptor_indexing");

        // sampler[kMaxBindlessSamplers] at set=2, binding=1
        t_sampler_ = alloc_id();
        emit_op(types_, spv::OpTypeSampler, {t_sampler_});
        t_ptr_sampler_ = alloc_id();
        emit_op(types_, spv::OpTypePointer, {t_ptr_sampler_, spv::SCUniformConstant, t_sampler_});
        const u32 arr_smp = alloc_id();
        emit_op(types_, spv::OpTypeArray, {arr_smp, t_sampler_, const_u32(kMaxBindlessSamplers)});
        const u32 ptr_arr_smp = alloc_id();
        emit_op(types_, spv::OpTypePointer, {ptr_arr_smp, spv::SCUniformConstant, arr_smp});
        sampler_arr_var_ = add_global_var(ptr_arr_smp, spv::SCUniformConstant);
        decorate(sampler_arr_var_, spv::DecDescriptorSet, {2});
        decorate(sampler_arr_var_, spv::DecBinding, {1});
    }

    void ensure_bindless_img_array(u32 dim, u32 depth_flag, u32 arrayed_flag, u32 binding,
                                   u32& t_img, u32& t_sampled, u32& t_ptr_img, u32& arr_var) {
        if (arr_var) return;
        ensure_bindless_samplers();
        t_img = alloc_id();
        emit_op(types_, spv::OpTypeImage, {t_img, t_f32_, dim, depth_flag, arrayed_flag, 0, 1, 0});
        t_sampled = alloc_id();
        emit_op(types_, spv::OpTypeSampledImage, {t_sampled, t_img});
        t_ptr_img = alloc_id();
        emit_op(types_, spv::OpTypePointer, {t_ptr_img, spv::SCUniformConstant, t_img});
        const u32 arr_img = alloc_id();
        emit_op(types_, spv::OpTypeArray, {arr_img, t_img, const_u32(kMaxBindlessTextures)});
        const u32 ptr_arr_img = alloc_id();
        emit_op(types_, spv::OpTypePointer, {ptr_arr_img, spv::SCUniformConstant, arr_img});
        arr_var = add_global_var(ptr_arr_img, spv::SCUniformConstant);
        decorate(arr_var, spv::DecDescriptorSet, {2});
        decorate(arr_var, spv::DecBinding, {binding});
    }

    void ensure_bindless_textures() {
        ensure_bindless_img_array(spv::Dim2D, 0, 0, 0, t_img2d_, t_sampled_img2d_, t_ptr_img2d_, tex2d_arr_var_);
    }
    void ensure_bindless_tex2d_shadow() {
        ensure_bindless_img_array(spv::Dim2D, 1, 0, 0, t_img2d_d_, t_sampled_img2d_d_, t_ptr_img2d_d_, tex2d_d_arr_var_);
    }
    void ensure_bindless_texcube() {
        ensure_bindless_img_array(spv::DimCube, 0, 0, 2, t_imgcube_, t_sampled_imgcube_, t_ptr_imgcube_, texcube_arr_var_);
    }
    void ensure_bindless_tex2d_array() {
        ensure_bindless_img_array(spv::Dim2D, 0, 1, 3, t_img2da_, t_sampled_img2da_, t_ptr_img2da_, tex2da_arr_var_);
    }
    void ensure_bindless_tex2d_array_shadow() {
        ensure_bindless_img_array(spv::Dim2D, 1, 1, 3, t_img2da_d_, t_sampled_img2da_d_, t_ptr_img2da_d_, tex2da_d_arr_var_);
    }
    void ensure_bindless_tex3d() {
        ensure_bindless_img_array(spv::Dim3D, 0, 0, 4, t_img3d_, t_sampled_img3d_, t_ptr_img3d_, tex3d_arr_var_);
    }

    // Body helpers
    u32 u32_to_f32(u32 v) {
        const u32 id = alloc_id();
        emit_op(body_, spv::OpBitcast, {t_f32_, id, v});
        return id;
    }
    u32 f32_to_u32(u32 v) {
        const u32 id = alloc_id();
        emit_op(body_, spv::OpBitcast, {t_u32_, id, v});
        return id;
    }
    u32 u32_to_i32(u32 v) {
        const u32 id = alloc_id();
        emit_op(body_, spv::OpBitcast, {t_i32_, id, v});
        return id;
    }
    u32 i32_to_u32(u32 v) {
        const u32 id = alloc_id();
        emit_op(body_, spv::OpBitcast, {t_u32_, id, v});
        return id;
    }

    u32 glsl1(u32 type, u32 inst, u32 a) {
        const u32 id = alloc_id();
        emit_op(body_, spv::OpExtInst, {type, id, glsl_ext_, inst, a});
        return id;
    }
    u32 glsl2(u32 type, u32 inst, u32 a, u32 b) {
        const u32 id = alloc_id();
        emit_op(body_, spv::OpExtInst, {type, id, glsl_ext_, inst, a, b});
        return id;
    }
    u32 glsl3(u32 type, u32 inst, u32 a, u32 b, u32 c) {
        const u32 id = alloc_id();
        emit_op(body_, spv::OpExtInst, {type, id, glsl_ext_, inst, a, b, c});
        return id;
    }

    u32 load_cbuf_u32(u32 desc_set, u32 bank, u32 word_off, const u8* c1_data, std::size_t c1_size) {
        if (bank == 1) {
            const std::size_t boff = static_cast<std::size_t>(word_off) * 4;
            u32 val = 0;
            if (c1_data && boff + 4 <= c1_size) std::memcpy(&val, c1_data + boff, 4);
            return const_u32(val);
        }
        if (bank < 2 || bank > 16) return c_u0_;
        const u32 var = ensure_cbuf_var(desc_set, bank);
        const u32 vec_idx = (word_off >> 2) & 0xFFFu;
        const u32 comp = word_off & 3u;
        const u32 ptr = alloc_id();
        emit_op(body_, spv::OpAccessChain, {t_ptr_uni_u32_, ptr, var, c_u0_, const_u32(vec_idx), const_u32(comp)});
        const u32 val = alloc_id();
        emit_op(body_, spv::OpLoad, {t_u32_, val, ptr});
        return val;
    }

    u32 load_cbuf_u32_dyn(u32 desc_set, u32 bank, u32 byte_off_u32) {
        if (bank < 2 || bank > 16) return c_u0_;
        const u32 var = ensure_cbuf_var(desc_set, bank);
        const u32 word_off = alloc_id();
        emit_op(body_, spv::OpShiftRightLogical, {t_u32_, word_off, byte_off_u32, const_u32(2)});
        const u32 vec_idx = alloc_id();
        emit_op(body_, spv::OpShiftRightLogical, {t_u32_, vec_idx, word_off, const_u32(2)});
        const u32 vec_clamped = alloc_id();
        emit_op(body_, spv::OpBitwiseAnd, {t_u32_, vec_clamped, vec_idx, const_u32(0xFFFu)});
        const u32 comp = alloc_id();
        emit_op(body_, spv::OpBitwiseAnd, {t_u32_, comp, word_off, const_u32(3u)});
        const u32 ptr = alloc_id();
        emit_op(body_, spv::OpAccessChain, {t_ptr_uni_u32_, ptr, var, c_u0_, vec_clamped, comp});
        const u32 val = alloc_id();
        emit_op(body_, spv::OpLoad, {t_u32_, val, ptr});
        return val;
    }

    std::vector<u32> finish(u32 exec_model, u32 main_fn_id, const std::vector<u32>& interface_vars) {
        std::vector<u32> out;
        out.push_back(spv::kMagic);
        out.push_back(spv::kVersion15);
        out.push_back(0x00423200u);  // Generator ID ("B2")
        out.push_back(next_id_);
        out.push_back(0);

        out.insert(out.end(), caps_.begin(), caps_.end());
        out.insert(out.end(), exts_.begin(), exts_.end());
        out.insert(out.end(), ext_imports_.begin(), ext_imports_.end());
        emit_op(out, spv::OpMemoryModel, {0 /* Logical */, 1 /* GLSL450 */});

        // OpEntryPoint (SPIR-V 1.4+ requires ALL statically referenced global variables)
        {
            std::vector<u32> ep = {exec_model, main_fn_id};
            append_string(ep, "main");
            std::set<u32> seen;
            auto add_if = [&](u32 v) {
                if (v != 0 && seen.insert(v).second) ep.push_back(v);
            };
            for (u32 v : interface_vars) add_if(v);
            add_if(pc_var_);
            for (const auto& [_, v] : cbuf_vars_) add_if(v);
            add_if(tex2d_arr_var_);
            add_if(tex2d_d_arr_var_);
            add_if(texcube_arr_var_);
            add_if(tex2da_arr_var_);
            add_if(tex2da_d_arr_var_);
            add_if(tex3d_arr_var_);
            add_if(sampler_arr_var_);
            emit_op_vec(out, spv::OpEntryPoint, ep);
        }
        if (exec_model == spv::ExecModelFragment) {
            emit_op(out, spv::OpExecutionMode, {main_fn_id, spv::ExecModeOriginUpperLeft});
        }

        out.insert(out.end(), annots_.begin(), annots_.end());
        out.insert(out.end(), types_.begin(), types_.end());

        // Main function
        out[3] = next_id_;  // update bound
        emit_op(out, spv::OpFunction, {t_void_, main_fn_id, 0, t_fn_});
        out.insert(out.end(), func_entry_.begin(), func_entry_.end());
        out.insert(out.end(), func_init_.begin(), func_init_.end());
        out.insert(out.end(), body_.begin(), body_.end());
        emit_op(out, spv::OpFunctionEnd, {});
        return out;
    }

    // Public type/const handles
    u32 glsl_ext_ = 0;
    u32 t_void_ = 0, t_fn_ = 0, t_bool_ = 0, t_u32_ = 0, t_i32_ = 0, t_f32_ = 0;
    u32 t_v2f_ = 0, t_v3f_ = 0, t_v4f_ = 0, t_v4u_ = 0, t_v4i_ = 0;
    u32 t_ptr_fn_u32_ = 0, t_ptr_fn_bool_ = 0;
    u32 t_ptr_in_v2f_ = 0, t_ptr_in_v4f_ = 0, t_ptr_in_v4u_ = 0, t_ptr_in_v4i_ = 0, t_ptr_in_bool_ = 0;
    u32 t_ptr_out_f32_ = 0, t_ptr_out_v4f_ = 0, t_ptr_in_i32_ = 0;
    u32 t_ptr_uni_u32_ = 0, t_ptr_pc_f32_ = 0, t_ptr_pc_u32_ = 0;
    u32 c_true_ = 0, c_false_ = 0, c_u0_ = 0, c_u1_ = 0, c_f0_ = 0, c_f1_ = 0;

    u32 pc_var_ = 0;
    u32 cbuf_ptr_type_ = 0;
    std::map<u32, u32> cbuf_vars_;
    u32 t_img2d_ = 0, t_sampled_img2d_ = 0, t_ptr_img2d_ = 0, tex2d_arr_var_ = 0;
    u32 t_img2d_d_ = 0, t_sampled_img2d_d_ = 0, t_ptr_img2d_d_ = 0, tex2d_d_arr_var_ = 0;
    u32 t_imgcube_ = 0, t_sampled_imgcube_ = 0, t_ptr_imgcube_ = 0, texcube_arr_var_ = 0;
    u32 t_img2da_ = 0, t_sampled_img2da_ = 0, t_ptr_img2da_ = 0, tex2da_arr_var_ = 0;
    u32 t_img2da_d_ = 0, t_sampled_img2da_d_ = 0, t_ptr_img2da_d_ = 0, tex2da_d_arr_var_ = 0;
    u32 t_img3d_ = 0, t_sampled_img3d_ = 0, t_ptr_img3d_ = 0, tex3d_arr_var_ = 0;
    u32 t_sampler_ = 0, t_ptr_sampler_ = 0, sampler_arr_var_ = 0;

    std::vector<u32> func_entry_;
    std::vector<u32> func_init_;
    std::vector<u32> body_;

private:
    u32 next_id_ = 1;
    std::set<u32> caps_set_;
    std::set<std::string> exts_set_;
    std::vector<u32> caps_;
    std::vector<u32> exts_;
    std::vector<u32> ext_imports_;
    std::vector<u32> annots_;
    std::vector<u32> types_;
    std::unordered_map<u32, u32> u32_consts_;
    std::unordered_map<u32, u32> i32_consts_;
    std::unordered_map<u32, u32> f32_consts_;
};

// =============================================================================
// Maxwell SM_50/52 Bitfield Helpers & Instruction Translation
// =============================================================================

inline u32 bits(u64 v, u32 hi, u32 lo) {
    return static_cast<u32>((v >> lo) & ((1ULL << (hi - lo + 1)) - 1ULL));
}
inline bool bit(u64 v, u32 b) { return ((v >> b) & 1ULL) != 0; }
inline i32 sext(u32 v, u32 width) {
    const u32 shift = 32u - width;
    return static_cast<i32>(v << shift) >> shift;
}

inline u32 decode_imm20f_bits(u64 insn) {
    return (bit(insn, 56) ? 0x80000000u : 0u) | (bits(insn, 38, 20) << 12);
}

inline u32 decode_imm20s_u32(u64 insn) {
    const u32 raw = (bit(insn, 56) ? 0x80000u : 0u) | bits(insn, 38, 20);
    return static_cast<u32>(sext(raw, 20));
}

struct DecodedInsn {
    u32 byte_off = 0;  // relative to SASS code start (including control words)
    u64 raw = 0;
};

// Target of a relative BRA/SSY (24-bit byte offset from the next instruction).
u32 branch_target(const DecodedInsn& d) {
    const i32 rel = sext(bits(d.raw, 43, 20), 24);
    u32 target = static_cast<u32>(static_cast<i32>(d.byte_off + 8u) + rel);
    if ((target % 32u) == 0u) target += 8u;  // skip bundle scheduling control word
    return target;
}

constexpr u32 kUnresolvedSync = 0xFFFFFFFFu;

// SSY pushes a reconvergence address and SYNC pops it and jumps there. Walk the control flow from the entry
// point carrying that stack, and return the jump target of every reachable SYNC (byte_off -> target).
// A SYNC with no target, or with different targets on different paths, maps to kUnresolvedSync.
// Clears `complete` if the shader is over a limit: then some path was not followed, and any target may be only one of several.
std::map<u32, u32> resolve_sync_targets(const std::vector<DecodedInsn>& insns, bool& complete) {
    constexpr std::size_t kMaxDepth = 16;
    constexpr std::size_t kMaxStates = 8192;
    std::map<u32, std::size_t> index_of;
    for (std::size_t i = 0; i < insns.size(); ++i) index_of[insns[i].byte_off] = i;

    std::map<u32, u32> targets;
    using State = std::pair<std::size_t, std::vector<u32>>;  // instruction index, SSY stack
    std::set<State> seen;
    std::vector<State> work{{0, {}}};
    auto follow = [&](u32 target, const std::vector<u32>& stack) {
        const auto it = index_of.find(target);
        if (it != index_of.end()) work.emplace_back(it->second, stack);
    };
    complete = true;
    while (!work.empty()) {
        if (seen.size() >= kMaxStates) {
            complete = false;
            break;
        }
        auto [i, stack] = std::move(work.back());
        work.pop_back();
        if (!seen.insert({i, stack}).second) continue;
        for (; i < insns.size(); ++i) {
            const DecodedInsn& d = insns[i];
            const u32 top12 = bits(d.raw, 63, 52);
            const bool always = bits(d.raw, 19, 16) == 7u;  // predicate PT
            if (top12 == 0xE29u) {  // SSY
                if (stack.size() >= kMaxDepth) {
                    complete = false;
                    break;
                }
                stack.push_back(branch_target(d));
            } else if (bits(d.raw, 63, 48) == 0xF0F8u) {  // SYNC
                const bool cc_always = bits(d.raw, 4, 0) == 0xFu;
                const u32 target = (stack.empty() || !cc_always) ? kUnresolvedSync : stack.back();
                const auto [it, added] = targets.emplace(d.byte_off, target);
                if (!added && it->second != target) it->second = kUnresolvedSync;
                if (target != kUnresolvedSync) {
                    follow(target, std::vector<u32>(stack.begin(), stack.end() - 1));
                    if (always) break;
                }
            } else if (top12 == 0xE24u) {  // BRA
                const u32 target = branch_target(d);
                if (target != d.byte_off) follow(target, stack);
                if (always) break;
            } else if ((top12 == 0xE30u || top12 == 0xE33u) && always) {  // EXIT / KIL
                break;
            }
        }
    }
    if (!complete) {  // A SYNC that was not reached may still run, so do not take it for dead code
        for (const DecodedInsn& d : insns) {
            if (bits(d.raw, 63, 48) == 0xF0F8u) targets.emplace(d.byte_off, kUnresolvedSync);
        }
    }
    return targets;
}

struct ShaderState {
    SpirvBuilder sb;
    MaxwellStage stage = MaxwellStage::Unknown;
    const u8* c1_data = nullptr;
    std::size_t c1_size = 0;
    u32 sph[20]{};

    std::vector<u32> r_vars;   // Function-scope u32 variables for R0..R(N-1)
    u32 p_vars[7]{};           // Function-scope bool variables for P0..P6
    u32 pc_var = 0;            // Function-scope u32 PC (only if multi-block loop)
    u32 run_var = 0;           // Function-scope bool running (only if multi-block loop)
    bool use_loop = false;
    std::map<u32, u32> sync_targets;  // SYNC byte_off -> jump target (see resolve_sync_targets)
    bool sync_complete = true;

    std::vector<u32> iface_vars;
    u32 pos_var = 0;           // VS Output BuiltIn Position (vec4)
    u32 pointsize_var = 0;     // VS Output BuiltIn PointSize (float)
    u32 pointsize_fn_var = 0;  // VS staging u32 var for PointSize
    u32 fragcoord_var = 0;     // FS Input BuiltIn FragCoord (vec4)
    u32 pointcoord_var = 0;    // FS Input BuiltIn PointCoord (vec2)
    u32 frontfacing_var = 0;   // FS Input BuiltIn FrontFacing (bool)
    u32 vtx_id_var = 0;
    u32 inst_id_var = 0;
    u32 uint_attr_mask = 0;
    u32 sint_attr_mask = 0;
    u32 fs_rt_mask = 0xFFu;
    std::map<u32, u32> in_attr_vars;   // location -> global Input vec4 var
    std::map<u32, u32> out_attr_vars;  // location -> global Output vec4 var (VS) or RT var (FS)
    std::map<u32, u32> out_attr_fn_vars[4]; // VS output staging scalars per attr (location -> 4 fn u32 vars)
    u32 pos_fn_vars[4]{};                   // VS gl_Position staging scalars (fn u32 vars)

    u32 cbuf_mask = 0;
    u32 tex_used = 0;
    u32 num_unsupported = 0;
    std::vector<u64> unsupported_insns;
    std::map<std::string, u32> diag_hist;
    std::vector<u64> diag_special_tex;

    u32 read_r(u32 reg) {
        if (reg == 255 || reg >= r_vars.size()) return sb.c_u0_;
        const u32 id = sb.alloc_id();
        SpirvBuilder::emit_op(sb.body_, spv::OpLoad, {sb.t_u32_, id, r_vars[reg]});
        return id;
    }
    u32 read_rf(u32 reg) { return sb.u32_to_f32(read_r(reg)); }

    void write_r(u32 reg, u32 val_u32) {
        if (reg == 255 || reg >= r_vars.size()) return;
        SpirvBuilder::emit_op(sb.body_, spv::OpStore, {r_vars[reg], val_u32});
    }
    void write_rf(u32 reg, u32 val_f32) {
        if (reg == 255 || reg >= r_vars.size()) return;
        write_r(reg, sb.f32_to_u32(val_f32));
    }

    u32 read_p(u32 pred_idx, bool neg) {
        u32 v = (pred_idx >= 7) ? sb.c_true_ : 0;
        if (pred_idx < 7) {
            v = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpLoad, {sb.t_bool_, v, p_vars[pred_idx]});
        }
        if (neg) {
            const u32 nv = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpLogicalNot, {sb.t_bool_, nv, v});
            return nv;
        }
        return v;
    }

    void write_p(u32 pred_idx, u32 val_bool) {
        if (pred_idx >= 7) return;
        SpirvBuilder::emit_op(sb.body_, spv::OpStore, {p_vars[pred_idx], val_bool});
    }

    u32 stage_cbuf_set() const { return (stage == MaxwellStage::Fragment) ? 1u : 0u; }

    u32 load_cbuf_u32(u32 bank, u32 woff) {
        if (bank >= 2 && bank <= 16) cbuf_mask |= (1u << bank);
        return sb.load_cbuf_u32(stage_cbuf_set(), bank, woff, c1_data, c1_size);
    }
    u32 load_cbuf_f32(u32 bank, u32 woff) {
        return sb.u32_to_f32(load_cbuf_u32(bank, woff));
    }
    u32 load_cbuf_u32_dyn(u32 bank, u32 byte_off_u32) {
        if (bank >= 2 && bank <= 16) cbuf_mask |= (1u << bank);
        return sb.load_cbuf_u32_dyn(stage_cbuf_set(), bank, byte_off_u32);
    }

    u32 ensure_in_attr(u32 loc) {
        auto it = in_attr_vars.find(loc);
        if (it != in_attr_vars.end()) return it->second;
        u32 ptr_ty = sb.t_ptr_in_v4f_;
        if (stage == MaxwellStage::Vertex && loc < 32u) {
            if (uint_attr_mask & (1u << loc)) ptr_ty = sb.t_ptr_in_v4u_;
            else if (sint_attr_mask & (1u << loc)) ptr_ty = sb.t_ptr_in_v4i_;
        }
        const u32 v = sb.add_global_var(ptr_ty, spv::SCInput);
        sb.decorate(v, spv::DecLocation, {loc});
        if (stage == MaxwellStage::Fragment) {
            // Check SPH IMAP interpolation mode for generic attr `loc` (2 bits per component, 8 bits per loc).
            // Pick the first non-zero component mode (1=Flat, 2=Perspective, 3=NoPerspective).
            const u32 w = sph[6 + (loc / 4)];
            const u32 loc_bits = (w >> ((loc % 4) * 8)) & 0xFFu;
            u32 mode = 0;
            for (u32 c = 0; c < 4; ++c) {
                const u32 m = (loc_bits >> (c * 2)) & 3u;
                if (m != 0) {
                    mode = m;
                    break;
                }
            }
            if (mode == 1u) sb.decorate(v, spv::DecFlat);
            else if (mode == 3u) sb.decorate(v, spv::DecNoPerspective);
        }
        in_attr_vars[loc] = v;
        iface_vars.push_back(v);
        return v;
    }

    u32 ensure_out_attr(u32 loc) {
        auto it = out_attr_vars.find(loc);
        if (it != out_attr_vars.end()) return it->second;
        const u32 v = sb.add_global_var(sb.t_ptr_out_v4f_, spv::SCOutput);
        sb.decorate(v, spv::DecLocation, {loc});
        out_attr_vars[loc] = v;
        iface_vars.push_back(v);
        if (stage == MaxwellStage::Vertex) {
            for (u32 c = 0; c < 4; ++c) {
                const u32 fv = sb.alloc_id();
                SpirvBuilder::emit_op(sb.func_entry_, spv::OpVariable, {sb.t_ptr_fn_u32_, fv, spv::SCFunction});
                SpirvBuilder::emit_op(sb.func_init_, spv::OpStore, {fv, sb.c_u0_});
                out_attr_fn_vars[c][loc] = fv;
            }
        }
        return v;
    }

    u32 ensure_fragcoord() {
        if (fragcoord_var) return fragcoord_var;
        fragcoord_var = sb.add_global_var(sb.t_ptr_in_v4f_, spv::SCInput);
        sb.decorate(fragcoord_var, spv::DecBuiltIn, {spv::BuiltInFragCoord});
        iface_vars.push_back(fragcoord_var);
        return fragcoord_var;
    }

    u32 ensure_pointcoord() {
        if (pointcoord_var) return pointcoord_var;
        pointcoord_var = sb.add_global_var(sb.t_ptr_in_v2f_, spv::SCInput);
        sb.decorate(pointcoord_var, spv::DecBuiltIn, {spv::BuiltInPointCoord});
        iface_vars.push_back(pointcoord_var);
        return pointcoord_var;
    }

    u32 ensure_frontfacing() {
        if (frontfacing_var) return frontfacing_var;
        frontfacing_var = sb.add_global_var(sb.t_ptr_in_bool_, spv::SCInput);
        sb.decorate(frontfacing_var, spv::DecBuiltIn, {spv::BuiltInFrontFacing});
        iface_vars.push_back(frontfacing_var);
        return frontfacing_var;
    }

    u32 apply_fmod(u32 fval, bool do_abs, bool do_neg) {
        if (do_abs) fval = sb.glsl1(sb.t_f32_, spv::GLSL_FAbs, fval);
        if (do_neg) {
            const u32 n = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpFNegate, {sb.t_f32_, n, fval});
            fval = n;
        }
        return fval;
    }

    u32 apply_fsat(u32 fval, bool sat) {
        if (!sat) return fval;
        return sb.glsl3(sb.t_f32_, spv::GLSL_FClamp, fval, sb.c_f0_, sb.c_f1_);
    }

    u32 emit_fcmp(u32 op, u32 a, u32 b) {
        u32 spv_op = spv::OpFOrdEqual;
        switch (op) {
            case 0:  return sb.c_false_;
            case 1:  spv_op = spv::OpFOrdLessThan; break;
            case 2:  spv_op = spv::OpFOrdEqual; break;
            case 3:  spv_op = spv::OpFOrdLessThanEqual; break;
            case 4:  spv_op = spv::OpFOrdGreaterThan; break;
            case 5:  spv_op = spv::OpFOrdNotEqual; break;
            case 6:  spv_op = spv::OpFOrdGreaterThanEqual; break;
            case 7: {  // NUM (neither is NaN)
                const u32 na = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpIsNan, {sb.t_bool_, na, a});
                const u32 nb = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpIsNan, {sb.t_bool_, nb, b});
                const u32 any_nan = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpLogicalOr, {sb.t_bool_, any_nan, na, nb});
                const u32 ok = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpLogicalNot, {sb.t_bool_, ok, any_nan});
                return ok;
            }
            case 8: {  // NAN
                const u32 na = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpIsNan, {sb.t_bool_, na, a});
                const u32 nb = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpIsNan, {sb.t_bool_, nb, b});
                const u32 any_nan = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpLogicalOr, {sb.t_bool_, any_nan, na, nb});
                return any_nan;
            }
            case 9:  spv_op = spv::OpFUnordLessThan; break;
            case 10: spv_op = spv::OpFUnordEqual; break;
            case 11: spv_op = spv::OpFUnordLessThanEqual; break;
            case 12: spv_op = spv::OpFUnordGreaterThan; break;
            case 13: spv_op = spv::OpFUnordNotEqual; break;
            case 14: spv_op = spv::OpFUnordGreaterThanEqual; break;
            case 15: return sb.c_true_;
            default: return sb.c_false_;
        }
        const u32 id = sb.alloc_id();
        SpirvBuilder::emit_op(sb.body_, spv_op, {sb.t_bool_, id, a, b});
        return id;
    }

    u32 emit_icmp(u32 op, bool is_signed, u32 a_u32, u32 b_u32) {
        u32 a = is_signed ? sb.u32_to_i32(a_u32) : a_u32;
        u32 b = is_signed ? sb.u32_to_i32(b_u32) : b_u32;
        u32 spv_op = spv::OpIEqual;
        switch (op) {
            case 0: return sb.c_false_;
            case 1: spv_op = is_signed ? spv::OpSLessThan : spv::OpULessThan; break;
            case 2: spv_op = spv::OpIEqual; break;
            case 3: spv_op = is_signed ? spv::OpSLessThanEqual : spv::OpULessThanEqual; break;
            case 4: spv_op = is_signed ? spv::OpSGreaterThan : spv::OpUGreaterThan; break;
            case 5: spv_op = spv::OpINotEqual; break;
            case 6: spv_op = is_signed ? spv::OpSGreaterThanEqual : spv::OpUGreaterThanEqual; break;
            case 7: return sb.c_true_;
            default: return sb.c_false_;
        }
        const u32 id = sb.alloc_id();
        SpirvBuilder::emit_op(sb.body_, spv_op, {sb.t_bool_, id, a, b});
        return id;
    }

    void emit_pred_combine_write(u32 pd0, u32 pd1, u32 cmp_val, u32 bool_op, u32 pp, bool neg_pp) {
        const u32 pv = read_p(pp, neg_pp);
        const u32 not_cmp = sb.alloc_id();
        SpirvBuilder::emit_op(sb.body_, spv::OpLogicalNot, {sb.t_bool_, not_cmp, cmp_val});
        const u32 bop = (bool_op == 1) ? spv::OpLogicalOr : (bool_op == 2 ? spv::OpLogicalNotEqual : spv::OpLogicalAnd);
        if (pd0 < 7) {
            const u32 r0 = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, bop, {sb.t_bool_, r0, cmp_val, pv});
            write_p(pd0, r0);
        }
        if (pd1 < 7) {
            const u32 r1 = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, bop, {sb.t_bool_, r1, not_cmp, pv});
            write_p(pd1, r1);
        }
    }

    void emit_stage_epilogue() {
        if (stage == MaxwellStage::Vertex) {
            // Write gl_Position with push-constant y_flip and optional GL [-w..w] -> Vulkan [0..w] depth remap!
            const u32 pc = sb.ensure_push_constants();
            const u32 p_yf = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpAccessChain, {sb.t_ptr_pc_f32_, p_yf, pc, sb.c_u0_});
            const u32 yf = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpLoad, {sb.t_f32_, yf, p_yf});

            const u32 p_fl = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpAccessChain, {sb.t_ptr_pc_u32_, p_fl, pc, sb.const_u32(3)});
            const u32 fl = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpLoad, {sb.t_u32_, fl, p_fl});
            const u32 fl_depth = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpBitwiseAnd, {sb.t_u32_, fl_depth, fl, sb.c_u1_});
            const u32 is_gl_depth = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpINotEqual, {sb.t_bool_, is_gl_depth, fl_depth, sb.c_u0_});

            u32 pc_vals[4];
            for (u32 c = 0; c < 4; ++c) {
                const u32 u = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpLoad, {sb.t_u32_, u, pos_fn_vars[c]});
                pc_vals[c] = sb.u32_to_f32(u);
            }
            const u32 fy = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpFMul, {sb.t_f32_, fy, pc_vals[1], yf});
            pc_vals[1] = fy;

            // If flags & 1 (NVN_DEPTH_MODE_NEAR_IS_MINUS_ONE): z_vk = (z + w) * 0.5
            const u32 z_plus_w = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpFAdd, {sb.t_f32_, z_plus_w, pc_vals[2], pc_vals[3]});
            const u32 z_gl = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpFMul, {sb.t_f32_, z_gl, z_plus_w, sb.const_f32(0.5f)});
            const u32 fz = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpSelect, {sb.t_f32_, fz, is_gl_depth, z_gl, pc_vals[2]});
            pc_vals[2] = fz;

            const u32 pos_vec = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpCompositeConstruct,
                                  {sb.t_v4f_, pos_vec, pc_vals[0], pc_vals[1], pc_vals[2], pc_vals[3]});
            SpirvBuilder::emit_op(sb.body_, spv::OpStore, {pos_var, pos_vec});

            // Always write gl_PointSize (defaults to 1.0f unless VS wrote attr 0x6C)
            const u32 ps_u = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpLoad, {sb.t_u32_, ps_u, pointsize_fn_var});
            SpirvBuilder::emit_op(sb.body_, spv::OpStore, {pointsize_var, sb.u32_to_f32(ps_u)});

            // Write all generic VS outputs
            for (const auto& [loc, out_var] : out_attr_vars) {
                u32 comps[4];
                for (u32 c = 0; c < 4; ++c) {
                    const u32 u = sb.alloc_id();
                    SpirvBuilder::emit_op(sb.body_, spv::OpLoad, {sb.t_u32_, u, out_attr_fn_vars[c][loc]});
                    comps[c] = sb.u32_to_f32(u);
                }
                const u32 vec = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpCompositeConstruct,
                                      {sb.t_v4f_, vec, comps[0], comps[1], comps[2], comps[3]});
                SpirvBuilder::emit_op(sb.body_, spv::OpStore, {out_var, vec});
            }
        } else if (stage == MaxwellStage::Fragment) {
            // Read RT output mask from SPH word 18 (4 bits per RT 0..7).
            // Respect sph[18] == 0 for genuine depth-only shaders, and mask by fs_rt_mask so
            // depth-only shadow passes never emit unused color attachment outputs.
            const u32 omap = sph[18];
            u32 reg_cursor = 0;
            u32 rt0_alpha = 0;
            for (u32 rt = 0; rt < 8; ++rt) {
                const u32 mask = (omap >> (rt * 4)) & 0xFu;
                if (mask == 0) continue;
                u32 comps[4] = {sb.c_f0_, sb.c_f0_, sb.c_f0_, sb.c_f1_};
                for (u32 c = 0; c < 4; ++c) {
                    if (mask & (1u << c)) {
                        comps[c] = read_rf(reg_cursor++);
                    }
                }
                if (rt == 0) rt0_alpha = comps[3];
                if ((fs_rt_mask & (1u << rt)) != 0u) {
                    const u32 out_var = ensure_out_attr(rt);
                    const u32 vec = sb.alloc_id();
                    SpirvBuilder::emit_op(sb.body_, spv::OpCompositeConstruct,
                                          {sb.t_v4f_, vec, comps[0], comps[1], comps[2], comps[3]});
                    SpirvBuilder::emit_op(sb.body_, spv::OpStore, {out_var, vec});
                }
            }
            // Optional NVN alpha test driven by push constants (alpha_func != 0 && != 8)
            if (rt0_alpha != 0) {
                const u32 pc = sb.ensure_push_constants();
                const u32 p_af = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpAccessChain, {sb.t_ptr_pc_u32_, p_af, pc, sb.const_u32(2)});
                const u32 af = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpLoad, {sb.t_u32_, af, p_af});
                // If alpha_func == 5 (GREATER) or 7 (GEQUAL) — common alpha cutout
                const u32 p_aref = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpAccessChain, {sb.t_ptr_pc_f32_, p_aref, pc, sb.const_u32(1)});
                const u32 aref = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpLoad, {sb.t_f32_, aref, p_aref});

                const u32 is_gt = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpIEqual, {sb.t_bool_, is_gt, af, sb.const_u32(5)});
                const u32 fail_gt = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpFOrdLessThanEqual, {sb.t_bool_, fail_gt, rt0_alpha, aref});
                const u32 kill_gt = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpLogicalAnd, {sb.t_bool_, kill_gt, is_gt, fail_gt});

                const u32 is_ge = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpIEqual, {sb.t_bool_, is_ge, af, sb.const_u32(7)});
                const u32 fail_ge = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpFOrdLessThan, {sb.t_bool_, fail_ge, rt0_alpha, aref});
                const u32 kill_ge = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpLogicalAnd, {sb.t_bool_, kill_ge, is_ge, fail_ge});

                const u32 do_kill = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpLogicalOr, {sb.t_bool_, do_kill, kill_gt, kill_ge});

                const u32 lbl_kill = sb.alloc_id();
                const u32 lbl_done = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpSelectionMerge, {lbl_done, 0});
                SpirvBuilder::emit_op(sb.body_, spv::OpBranchConditional, {do_kill, lbl_kill, lbl_done});
                SpirvBuilder::emit_op(sb.body_, spv::OpLabel, {lbl_kill});
                SpirvBuilder::emit_op(sb.body_, spv::OpKill, {});
                SpirvBuilder::emit_op(sb.body_, spv::OpLabel, {lbl_done});
            }
        }
    }

    // Jump to `target` if the predicate holds, else continue at next_pc. Ends the basic block (loop mode only).
    void emit_jump(u32 pred_idx, bool pred_neg, u32 target, u32 next_pc) {
        u32 pc_val = sb.const_u32(target);
        if (pred_idx != 7 || pred_neg) {
            const u32 cond = read_p(pred_idx, pred_neg);
            const u32 sel = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpSelect, {sb.t_u32_, sel, cond, pc_val, sb.const_u32(next_pc)});
            pc_val = sel;
        }
        SpirvBuilder::emit_op(sb.body_, spv::OpStore, {pc_var, pc_val});
    }

    // Translate ONE Maxwell SM_50/52 64-bit instruction.
    // Sets `terminated_block = true` when control flow leaves the current basic block, and
    // sets `emitted_spv_terminator = true` if a SPIR-V block terminator (OpReturn/OpKill) was emitted.
    bool emit_instruction(const DecodedInsn& d, u32 next_pc, bool& terminated_block, bool& emitted_spv_terminator) {
        const u64 insn = d.raw;
        const u32 top16 = bits(insn, 63, 48);
        const u32 top12 = bits(insn, 63, 52);
        const u32 top10 = bits(insn, 63, 54);
        const u32 pred_idx = bits(insn, 18, 16);
        const bool pred_neg = bit(insn, 19);
        const u32 rd = bits(insn, 7, 0);
        const u32 ra = bits(insn, 15, 8);
        const u32 rb = bits(insn, 27, 20);
        const u32 rc = bits(insn, 46, 39);

        // SYNC (0xF0F8): jump to the address pushed by the matching SSY
        if (top16 == 0xF0F8u) {
            const auto it = sync_targets.find(d.byte_off);
            if (it == sync_targets.end()) return true;  // unreachable code
            const bool unresolved = it->second == kUnresolvedSync;
            if (unresolved || !sync_complete) {  // Over a limit, still take the known jump, but report it
                ++num_unsupported;
                unsupported_insns.push_back(insn);
            }
            if (unresolved) return true;
            if (it->second == next_pc) return true;  // already at the reconvergence point
            emit_jump(pred_idx, pred_neg, it->second, next_pc);
            terminated_block = true;
            return true;
        }

        // NOP (0x50B0) / DEPBAR (0xF0F0) / SSY (0xE290, resolved ahead of time by resolve_sync_targets)
        if (top12 == 0x50Bu || top12 == 0xF0Fu || top12 == 0xE29u) {
            if (top16 != 0x50B0u && top16 != 0xF0F0u && top16 != 0xE290u) {
                char buf[64];
                std::snprintf(buf, sizeof(buf), "SKIP_top16=0x%04x", top16);
                diag_hist[buf]++;
            }
            return true;
        }

        // Control-flow instructions handled directly (with predicate guard):
        // EXIT (0xE300)
        if (top12 == 0xE30u) {
            if (pred_idx == 7 && !pred_neg) {
                if (use_loop) {
                    SpirvBuilder::emit_op(sb.body_, spv::OpStore, {run_var, sb.c_false_});
                } else {
                    emit_stage_epilogue();
                    SpirvBuilder::emit_op(sb.body_, spv::OpReturn, {});
                    emitted_spv_terminator = true;
                }
                terminated_block = true;
                return true;
            }
            const u32 cond = read_p(pred_idx, pred_neg);
            const u32 lbl_t = sb.alloc_id();
            const u32 lbl_m = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpSelectionMerge, {lbl_m, 0});
            SpirvBuilder::emit_op(sb.body_, spv::OpBranchConditional, {cond, lbl_t, lbl_m});
            SpirvBuilder::emit_op(sb.body_, spv::OpLabel, {lbl_t});
            if (use_loop) {
                SpirvBuilder::emit_op(sb.body_, spv::OpStore, {run_var, sb.c_false_});
                SpirvBuilder::emit_op(sb.body_, spv::OpBranch, {lbl_m});
            } else {
                emit_stage_epilogue();
                SpirvBuilder::emit_op(sb.body_, spv::OpReturn, {});
            }
            SpirvBuilder::emit_op(sb.body_, spv::OpLabel, {lbl_m});
            return true;
        }

        // KIL (0xE330)
        if (top12 == 0xE33u) {
            if (pred_idx == 7 && !pred_neg) {
                SpirvBuilder::emit_op(sb.body_, spv::OpKill, {});
                terminated_block = true;
                emitted_spv_terminator = true;
                return true;
            }
            const u32 cond = read_p(pred_idx, pred_neg);
            const u32 lbl_k = sb.alloc_id();
            const u32 lbl_m = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpSelectionMerge, {lbl_m, 0});
            SpirvBuilder::emit_op(sb.body_, spv::OpBranchConditional, {cond, lbl_k, lbl_m});
            SpirvBuilder::emit_op(sb.body_, spv::OpLabel, {lbl_k});
            SpirvBuilder::emit_op(sb.body_, spv::OpKill, {});
            SpirvBuilder::emit_op(sb.body_, spv::OpLabel, {lbl_m});
            return true;
        }

        // BRA (0xE240)
        if (top12 == 0xE24u) {
            if (!use_loop) {
                // Self-branch padding after EXIT
                return true;
            }
            emit_jump(pred_idx, pred_neg, branch_target(d), next_pc);
            terminated_block = true;
            return true;
        }

        // Wrap non-control-flow predicated instruction in a clean SelectionMerge if pred != PT!
        const bool is_predicated = !(pred_idx == 7 && !pred_neg);
        u32 lbl_merge = 0;
        if (is_predicated) {
            const u32 cond = read_p(pred_idx, pred_neg);
            const u32 lbl_body = sb.alloc_id();
            lbl_merge = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpSelectionMerge, {lbl_merge, 0});
            SpirvBuilder::emit_op(sb.body_, spv::OpBranchConditional, {cond, lbl_body, lbl_merge});
            SpirvBuilder::emit_op(sb.body_, spv::OpLabel, {lbl_body});
        }

        auto finish_pred = [&]() {
            if (is_predicated) {
                SpirvBuilder::emit_op(sb.body_, spv::OpBranch, {lbl_merge});
                SpirvBuilder::emit_op(sb.body_, spv::OpLabel, {lbl_merge});
            }
        };

        // ---- MOV32I (0x0100) ----
        if (top12 == 0x010u) {
            write_r(rd, sb.const_u32(bits(insn, 51, 20)));
            finish_pred();
            return true;
        }

        // ---- FADD32I (0x080..0x09F): bit 56=neg_a, bit 55=ftz, bit 54=abs_a, bit 52=cc (no sat!) ----
        if ((top12 & 0xFE0u) == 0x080u) {
            const u32 a = apply_fmod(read_rf(ra), bit(insn, 54), bit(insn, 56));
            float imm_f = 0.0f;
            const u32 imm_bits = bits(insn, 51, 20);
            std::memcpy(&imm_f, &imm_bits, 4);
            const u32 b = sb.const_f32(imm_f);
            const u32 res = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpFAdd, {sb.t_f32_, res, a, b});
            write_rf(rd, res);
            finish_pred();
            return true;
        }

        // ---- FMUL32I (0x1E0..0x1FF): bit 55=sat, bits 54:53=fmz, bit 52=cc ----
        if ((top12 & 0xFE0u) == 0x1E0u) {
            const u32 a = read_rf(ra);
            float imm_f = 0.0f;
            const u32 imm_bits = bits(insn, 51, 20);
            std::memcpy(&imm_f, &imm_bits, 4);
            const u32 res = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpFMul, {sb.t_f32_, res, a, sb.const_f32(imm_f)});
            write_rf(rd, apply_fsat(res, bit(insn, 55)));
            finish_pred();
            return true;
        }

        // ---- IADD32I (0x1C0..0x1DF) ----
        if ((top12 & 0xFE0u) == 0x1C0u) {
            const u32 a = read_r(ra);
            const u32 b = sb.const_u32(bits(insn, 51, 20));
            const u32 res = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpIAdd, {sb.t_u32_, res, a, b});
            write_r(rd, res);
            finish_pred();
            return true;
        }

        // ---- LOP32I (0x040..0x05F) ----
        if ((top12 & 0xFE0u) == 0x040u) {
            const u32 a = read_r(ra);
            const u32 b = sb.const_u32(bits(insn, 51, 20));
            const u32 lop = bits(insn, 54, 53);
            const u32 op = (lop == 0) ? spv::OpBitwiseAnd : (lop == 1 ? spv::OpBitwiseOr : spv::OpBitwiseXor);
            const u32 res = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, op, {sb.t_u32_, res, a, b});
            write_r(rd, res);
            finish_pred();
            return true;
        }

        // ---- MOV (reg 0x5C98, cbuf 0x4C98, imm20 0x3898/0x3998) ----
        if ((top16 & 0xFFF8u) == 0x5C98u) {
            write_r(rd, read_r(rb));
            finish_pred();
            return true;
        }
        if ((top16 & 0xFFF8u) == 0x4C98u) {
            write_r(rd, load_cbuf_u32(bits(insn, 38, 34), bits(insn, 33, 20)));
            finish_pred();
            return true;
        }
        if ((top16 & 0xFEF8u) == 0x3898u) {
            write_r(rd, sb.const_u32(decode_imm20s_u32(insn)));
            finish_pred();
            return true;
        }

        // ---- FADD (reg 0x5C58, cbuf 0x4C58, imm20f 0x3858/0x3958) ----
        // Verified SM_50 modifiers: bit 48=neg_a, bit 46=abs_a, bit 45=neg_b, bit 49=abs_b, bit 50=sat, bit 44=ftz
        if ((top16 & 0xFFF8u) == 0x5C58u || (top16 & 0xFFF8u) == 0x4C58u || (top16 & 0xFEF8u) == 0x3858u) {
            u32 b_f = 0;
            if ((top16 & 0xFFF8u) == 0x5C58u) {
                b_f = apply_fmod(read_rf(rb), bit(insn, 49), bit(insn, 45));
            } else if ((top16 & 0xFFF8u) == 0x4C58u) {
                b_f = apply_fmod(load_cbuf_f32(bits(insn, 38, 34), bits(insn, 33, 20)), bit(insn, 49), bit(insn, 45));
            } else {
                float imm_f = 0.0f;
                const u32 ib = decode_imm20f_bits(insn);
                std::memcpy(&imm_f, &ib, 4);
                b_f = sb.const_f32(imm_f);
            }
            const u32 a_f = apply_fmod(read_rf(ra), bit(insn, 46), bit(insn, 48));
            const u32 res = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpFAdd, {sb.t_f32_, res, a_f, b_f});
            write_rf(rd, apply_fsat(res, bit(insn, 50)));
            finish_pred();
            return true;
        }

        // ---- FMNMX (reg 0x5C60, cbuf 0x4C60, imm20f 0x3860/0x3960) — MUST precede FMUL! ----
        if ((top16 & 0xFFF8u) == 0x5C60u || (top16 & 0xFFF8u) == 0x4C60u || (top16 & 0xFEF8u) == 0x3860u) {
            u32 b_f = 0;
            if ((top16 & 0xFFF8u) == 0x5C60u) {
                b_f = apply_fmod(read_rf(rb), bit(insn, 49), bit(insn, 45));
            } else if ((top16 & 0xFFF8u) == 0x4C60u) {
                b_f = apply_fmod(load_cbuf_f32(bits(insn, 38, 34), bits(insn, 33, 20)), bit(insn, 49), bit(insn, 45));
            } else {
                float imm_f = 0.0f;
                const u32 ib = decode_imm20f_bits(insn);
                std::memcpy(&imm_f, &ib, 4);
                b_f = sb.const_f32(imm_f);
            }
            const u32 a_f = apply_fmod(read_rf(ra), bit(insn, 46), bit(insn, 48));
            const u32 p_sel = read_p(bits(insn, 41, 39), bit(insn, 42));
            const u32 mn = sb.glsl2(sb.t_f32_, spv::GLSL_FMin, a_f, b_f);
            const u32 mx = sb.glsl2(sb.t_f32_, spv::GLSL_FMax, a_f, b_f);
            const u32 res = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpSelect, {sb.t_f32_, res, p_sel, mn, mx});
            write_rf(rd, res);
            finish_pred();
            return true;
        }

        // ---- FMUL (reg 0x5C68, cbuf 0x4C68, imm20f 0x3868/0x3968) ----
        // bits 43:41 = scale applied to the product: 0=none, 1=/2, 2=/4, 3=/8, 4=*8, 5=*4, 6=*2
        if ((top16 & 0xFFF8u) == 0x5C68u || (top16 & 0xFFF8u) == 0x4C68u || (top16 & 0xFEF8u) == 0x3868u) {
            u32 b_f = 0;
            if ((top16 & 0xFFF8u) == 0x5C68u) {
                b_f = read_rf(rb);
            } else if ((top16 & 0xFFF8u) == 0x4C68u) {
                b_f = load_cbuf_f32(bits(insn, 38, 34), bits(insn, 33, 20));
            } else {
                float imm_f = 0.0f;
                const u32 ib = decode_imm20f_bits(insn);
                std::memcpy(&imm_f, &ib, 4);
                b_f = sb.const_f32(imm_f);
            }
            constexpr float kScales[8] = {1.0f, 0.5f, 0.25f, 0.125f, 8.0f, 4.0f, 2.0f, 1.0f};
            const u32 scale = bits(insn, 43, 41);
            const u32 a_f = read_rf(ra);
            u32 res = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpFMul, {sb.t_f32_, res, a_f, b_f});
            if (kScales[scale] != 1.0f) {
                const u32 scaled = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpFMul, {sb.t_f32_, scaled, res, sb.const_f32(kScales[scale])});
                res = scaled;
            }
            if (bit(insn, 48)) {
                const u32 n = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpFNegate, {sb.t_f32_, n, res});
                res = n;
            }
            write_rf(rd, apply_fsat(res, bit(insn, 50)));
            finish_pred();
            return true;
        }

        // ---- FFMA (reg 0x598..0x59B, cbuf_b 0x498..0x49B, cbuf_c 0x518..0x51B, imm20f 0x328..0x33B) ----
        if ((top12 & 0xFFCu) == 0x598u || (top12 & 0xFFCu) == 0x498u ||
            (top12 & 0xFFCu) == 0x518u || (top12 & 0xFECu) == 0x328u) {
            const u32 a_f = read_rf(ra);
            u32 b_f = 0, c_f = 0;
            if ((top12 & 0xFFCu) == 0x598u) {
                b_f = read_rf(rb);
                c_f = read_rf(rc);
            } else if ((top12 & 0xFFCu) == 0x498u) {
                b_f = load_cbuf_f32(bits(insn, 38, 34), bits(insn, 33, 20));
                c_f = read_rf(rc);
            } else if ((top12 & 0xFFCu) == 0x518u) {
                b_f = read_rf(rc);
                c_f = load_cbuf_f32(bits(insn, 38, 34), bits(insn, 33, 20));
            } else {
                float imm_f = 0.0f;
                const u32 ib = decode_imm20f_bits(insn);
                std::memcpy(&imm_f, &ib, 4);
                b_f = sb.const_f32(imm_f);
                c_f = read_rf(rc);
            }
            const bool neg_ab = bit(insn, 48);
            const bool neg_c = bit(insn, 49);
            const bool sat = bit(insn, 50);
            const u32 a_use = neg_ab ? apply_fmod(a_f, false, true) : a_f;
            const u32 c_use = neg_c ? apply_fmod(c_f, false, true) : c_f;
            const u32 res = sb.glsl3(sb.t_f32_, spv::GLSL_Fma, a_use, b_f, c_use);
            write_rf(rd, apply_fsat(res, sat));
            finish_pred();
            return true;
        }

        // ---- MUFU (0x5080) ----
        if (top12 == 0x508u) {
            const u32 op = bits(insn, 23, 20);
            const u32 a_f = apply_fmod(read_rf(ra), bit(insn, 46), bit(insn, 48));
            u32 res = a_f;
            switch (op) {
                case 0: res = sb.glsl1(sb.t_f32_, spv::GLSL_Cos, a_f); break;
                case 1: res = sb.glsl1(sb.t_f32_, spv::GLSL_Sin, a_f); break;
                case 2: res = sb.glsl1(sb.t_f32_, spv::GLSL_Exp2, a_f); break;
                case 3: res = sb.glsl1(sb.t_f32_, spv::GLSL_Log2, a_f); break;
                case 4: {
                    res = sb.alloc_id();
                    SpirvBuilder::emit_op(sb.body_, spv::OpFDiv, {sb.t_f32_, res, sb.c_f1_, a_f});
                    break;
                }
                case 5: res = sb.glsl1(sb.t_f32_, spv::GLSL_InverseSqrt, a_f); break;
                case 8: res = sb.glsl1(sb.t_f32_, spv::GLSL_Sqrt, a_f); break;
                default: break;
            }
            write_rf(rd, apply_fsat(res, bit(insn, 50)));
            finish_pred();
            return true;
        }

        // ---- FSET (reg 0x5800..0x58FF, cbuf 0x4800..0x48FF, imm20f 0x3000..0x31FF) ----
        // GM107/SM_50: bit55=FTZ, bit54=abs_a, bit53=neg_b, bit52=BF(1.0f/0.0f vs ~0/0),
        //              bits[51:48]=cmp, bits[46:45]=bool_op, bit44=abs_b, bit43=neg_a, bit42=neg_pp, bits[41:39]=pp
        if ((top16 & 0xFF00u) == 0x5800u || (top16 & 0xFF00u) == 0x4800u || (top16 & 0xFE00u) == 0x3000u) {
            u32 b_f = 0;
            if ((top16 & 0xFF00u) == 0x5800u) {
                b_f = apply_fmod(read_rf(rb), bit(insn, 44), bit(insn, 53));
            } else if ((top16 & 0xFF00u) == 0x4800u) {
                b_f = apply_fmod(load_cbuf_f32(bits(insn, 38, 34), bits(insn, 33, 20)), bit(insn, 44), bit(insn, 53));
            } else {
                float imm_f = 0.0f;
                const u32 ib = decode_imm20f_bits(insn);
                std::memcpy(&imm_f, &ib, 4);
                b_f = apply_fmod(sb.const_f32(imm_f), bit(insn, 44), bit(insn, 53));
            }
            const u32 a_f = apply_fmod(read_rf(ra), bit(insn, 54), bit(insn, 43));
            const u32 cmp = emit_fcmp(bits(insn, 51, 48), a_f, b_f);
            const u32 pv = read_p(bits(insn, 41, 39), bit(insn, 42));
            const u32 bop_idx = bits(insn, 46, 45);
            const u32 bop = (bop_idx == 1) ? spv::OpLogicalOr : (bop_idx == 2 ? spv::OpLogicalNotEqual : spv::OpLogicalAnd);
            const u32 cond = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, bop, {sb.t_bool_, cond, cmp, pv});
            if (bit(insn, 52)) {
                const u32 res = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpSelect, {sb.t_f32_, res, cond, sb.c_f1_, sb.c_f0_});
                write_rf(rd, res);
            } else {
                const u32 res = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpSelect, {sb.t_u32_, res, cond, sb.const_u32(0xFFFFFFFFu), sb.c_u0_});
                write_r(rd, res);
            }
            finish_pred();
            return true;
        }

        // ---- FSETP (reg 0x5BB, cbuf 0x4BB, imm20f 0x36B/0x37B) ----
        if (top12 == 0x5BBu || top12 == 0x4BBu || top12 == 0x36Bu || top12 == 0x37Bu) {
            u32 b_f = 0;
            if (top12 == 0x5BBu) b_f = apply_fmod(read_rf(rb), bit(insn, 44), bit(insn, 6));
            else if (top12 == 0x4BBu) {
                b_f = apply_fmod(load_cbuf_f32(bits(insn, 38, 34), bits(insn, 33, 20)), bit(insn, 44), bit(insn, 6));
            } else {
                float imm_f = 0.0f;
                const u32 ib = decode_imm20f_bits(insn);
                std::memcpy(&imm_f, &ib, 4);
                b_f = sb.const_f32(imm_f);
            }
            const u32 a_f = apply_fmod(read_rf(ra), bit(insn, 7), bit(insn, 43));
            const u32 cmp = emit_fcmp(bits(insn, 51, 48), a_f, b_f);
            emit_pred_combine_write(bits(insn, 5, 3), bits(insn, 2, 0), cmp,
                                    bits(insn, 46, 45), bits(insn, 41, 39), bit(insn, 42));
            finish_pred();
            return true;
        }

        // ---- ISETP (reg 0x5B6, cbuf 0x4B6, imm20 0x366/0x376) ----
        if (top12 == 0x5B6u || top12 == 0x4B6u || top12 == 0x366u || top12 == 0x376u) {
            u32 b_u = 0;
            if (top12 == 0x5B6u) b_u = read_r(rb);
            else if (top12 == 0x4B6u) {
                b_u = load_cbuf_u32(bits(insn, 38, 34), bits(insn, 33, 20));
            } else {
                b_u = sb.const_u32(decode_imm20s_u32(insn));
            }
            const u32 cmp = emit_icmp(bits(insn, 51, 49), bit(insn, 48), read_r(ra), b_u);
            emit_pred_combine_write(bits(insn, 5, 3), bits(insn, 2, 0), cmp,
                                    bits(insn, 46, 45), bits(insn, 41, 39), bit(insn, 42));
            finish_pred();
            return true;
        }

        // ---- SEL (reg 0x5CA0, cbuf 0x4CA0, imm 0x38A0/0x39A0) — MUST precede F2F! ----
        if ((top16 & 0xFFF8u) == 0x5CA0u || (top16 & 0xFFF8u) == 0x4CA0u || (top16 & 0xFEF8u) == 0x38A0u) {
            const u32 a = read_r(ra);
            u32 b = ((top16 & 0xFFF8u) == 0x5CA0u) ? read_r(rb)
                  : ((top16 & 0xFFF8u) == 0x4CA0u) ? load_cbuf_u32(bits(insn, 38, 34), bits(insn, 33, 20))
                                                   : sb.const_u32(decode_imm20s_u32(insn));
            const u32 p = read_p(bits(insn, 41, 39), bit(insn, 42));
            const u32 res = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpSelect, {sb.t_u32_, res, p, a, b});
            write_r(rd, res);
            finish_pred();
            return true;
        }

        // ---- F2F (reg 0x5CA8, cbuf 0x4CA8, imm20f 0x38A8/0x39A8) ----
        if ((top16 & 0xFFF8u) == 0x5CA8u || (top16 & 0xFFF8u) == 0x4CA8u || (top16 & 0xFEF8u) == 0x38A8u) {
            {
                char buf[80];
                std::snprintf(buf, sizeof(buf), "F2F_fmts=0x%02x_b42=%u_rm=%u_b44=%u_sat=%u",
                              bits(insn, 13, 8), bit(insn, 42) ? 1u : 0u, bits(insn, 40, 39),
                              bit(insn, 44) ? 1u : 0u, bit(insn, 50) ? 1u : 0u);
                diag_hist[buf]++;
            }
            u32 f = 0;
            if ((top16 & 0xFFF8u) == 0x5CA8u) f = read_rf(rb);
            else if ((top16 & 0xFFF8u) == 0x4CA8u) f = load_cbuf_f32(bits(insn, 38, 34), bits(insn, 33, 20));
            else {
                float imm_f = 0.0f;
                const u32 ib = decode_imm20f_bits(insn);
                std::memcpy(&imm_f, &ib, 4);
                f = sb.const_f32(imm_f);
            }
            f = apply_fmod(f, bit(insn, 49), bit(insn, 45));
            if (bit(insn, 42)) {
                const u32 rmode = bits(insn, 40, 39);
                if (rmode == 0) f = sb.glsl1(sb.t_f32_, spv::GLSL_RoundEven, f);
                else if (rmode == 1) f = sb.glsl1(sb.t_f32_, spv::GLSL_Floor, f);
                else if (rmode == 2) f = sb.glsl1(sb.t_f32_, spv::GLSL_Ceil, f);
                else if (rmode == 3) f = sb.glsl1(sb.t_f32_, spv::GLSL_Trunc, f);
            }
            write_rf(rd, apply_fsat(f, bit(insn, 50)));
            finish_pred();
            return true;
        }

        // ---- RRO (Range Reduction Operator for MUFU.SIN/COS/EX2: reg 0x5C90, cbuf 0x4C90, imm 0x3890/0x3990) ----
        // SPIR-V GLSL.std.450 Sin/Cos/Exp2 accept full-range floats directly, so RRO applies abs/neg only!
        if ((top16 & 0xFFF8u) == 0x5C90u || (top16 & 0xFFF8u) == 0x4C90u || (top16 & 0xFEF8u) == 0x3890u) {
            u32 f = 0;
            if ((top16 & 0xFFF8u) == 0x5C90u) f = read_rf(rb);
            else if ((top16 & 0xFFF8u) == 0x4C90u) f = load_cbuf_f32(bits(insn, 38, 34), bits(insn, 33, 20));
            else {
                float imm_f = 0.0f;
                const u32 ib = decode_imm20f_bits(insn);
                std::memcpy(&imm_f, &ib, 4);
                f = sb.const_f32(imm_f);
            }
            write_rf(rd, apply_fmod(f, bit(insn, 49), bit(insn, 45)));
            finish_pred();
            return true;
        }

        // ---- XMAD (16x16->32 Integer Multiply-Add: imm16 0x3600..0x37FF, reg 0x5B00..0x5BFF, cbuf 0x4E00..0x4EFF) ----
        if ((top16 & 0xFE00u) == 0x3600u || (top16 & 0xFF00u) == 0x5B00u || (top16 & 0xFF00u) == 0x4E00u) {
            const bool is_imm = (top16 & 0xFE00u) == 0x3600u;
            const bool is_reg = (top16 & 0xFF00u) == 0x5B00u;
            const u32 rc = bits(insn, 46, 39);
            const bool h1_a = bit(insn, 53);
            const bool sign_a = bit(insn, 48);
            const bool sign_b = bit(insn, 49);
            const u32 mode = is_imm ? 0u : bits(insn, 52, 50);
            const bool psl = is_imm ? bit(insn, 36) : (is_reg ? bit(insn, 36) : false);
            const bool mrg = is_imm ? bit(insn, 37) : (is_reg ? bit(insn, 37) : false);
            const bool h1_b = is_reg ? bit(insn, 35) : (!is_imm ? bit(insn, 52) : false);

            auto extract16 = [&](u32 val_u32, bool hi, bool is_signed) -> u32 {
                const u32 off_c = sb.const_u32(hi ? 16u : 0u);
                const u32 cnt_c = sb.const_u32(16u);
                if (is_signed) {
                    const u32 si = sb.alloc_id();
                    SpirvBuilder::emit_op(sb.body_, spv::OpBitFieldSExtract,
                                          {sb.t_i32_, si, sb.u32_to_i32(val_u32), off_c, cnt_c});
                    return sb.i32_to_u32(si);
                }
                const u32 ui = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpBitFieldUExtract, {sb.t_u32_, ui, val_u32, off_c, cnt_c});
                return ui;
            };

            const u32 a_ext = extract16(read_r(ra), h1_a, sign_a);
            u32 b_full = 0;
            u32 b_ext = 0;
            if (is_imm) {
                const u32 imm16 = bits(insn, 35, 20);
                b_full = sb.const_u32(imm16);
                b_ext = sb.const_u32(sign_b ? static_cast<u32>(sext(imm16, 16)) : imm16);
            } else if (is_reg) {
                b_full = read_r(bits(insn, 27, 20));
                b_ext = extract16(b_full, h1_b, sign_b);
            } else {
                b_full = load_cbuf_u32(bits(insn, 38, 34), bits(insn, 33, 20));
                b_ext = extract16(b_full, h1_b, sign_b);
            }

            u32 prod = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpIMul, {sb.t_u32_, prod, a_ext, b_ext});
            if (psl) {
                const u32 sh = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpShiftLeftLogical, {sb.t_u32_, sh, prod, sb.const_u32(16u)});
                prod = sh;
            }
            u32 c_val = read_r(rc);
            if (is_reg && mode == 4u) {
                const u32 b_sh = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpShiftLeftLogical, {sb.t_u32_, b_sh, b_full, sb.const_u32(16u)});
                const u32 c2 = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpIAdd, {sb.t_u32_, c2, c_val, b_sh});
                c_val = c2;
            } else if (is_reg && mode == 1u) {
                c_val = extract16(c_val, false, false);
            } else if (is_reg && mode == 2u) {
                c_val = extract16(c_val, true, false);
            }
            u32 res = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpIAdd, {sb.t_u32_, res, prod, c_val});
            if (mrg) {
                const u32 lo16 = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpBitwiseAnd, {sb.t_u32_, lo16, res, sb.const_u32(0xFFFFu)});
                const u32 hi16 = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpShiftLeftLogical, {sb.t_u32_, hi16, b_ext, sb.const_u32(16u)});
                const u32 merged = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpBitwiseOr, {sb.t_u32_, merged, lo16, hi16});
                res = merged;
            }
            write_r(rd, res);
            finish_pred();
            return true;
        }

        // ---- F2I (reg 0x5CB0, cbuf 0x4CB0, imm20f 0x38B0/0x39B0) ----
        if ((top16 & 0xFFF8u) == 0x5CB0u || (top16 & 0xFFF8u) == 0x4CB0u || (top16 & 0xFEF8u) == 0x38B0u) {
            u32 f = 0;
            if ((top16 & 0xFFF8u) == 0x5CB0u) f = read_rf(rb);
            else if ((top16 & 0xFFF8u) == 0x4CB0u) f = load_cbuf_f32(bits(insn, 38, 34), bits(insn, 33, 20));
            else {
                float imm_f = 0.0f;
                const u32 ib = decode_imm20f_bits(insn);
                std::memcpy(&imm_f, &ib, 4);
                f = sb.const_f32(imm_f);
            }
            f = apply_fmod(f, bit(insn, 49), bit(insn, 45));
            const u32 rmode = bits(insn, 40, 39);
            if (rmode == 0) f = sb.glsl1(sb.t_f32_, spv::GLSL_RoundEven, f);
            else if (rmode == 1) f = sb.glsl1(sb.t_f32_, spv::GLSL_Floor, f);
            else if (rmode == 2) f = sb.glsl1(sb.t_f32_, spv::GLSL_Ceil, f);
            else if (rmode == 3) f = sb.glsl1(sb.t_f32_, spv::GLSL_Trunc, f);
            const bool is_signed = bit(insn, 12);
            const u32 out_v = sb.alloc_id();
            if (is_signed) {
                SpirvBuilder::emit_op(sb.body_, spv::OpConvertFToS, {sb.t_i32_, out_v, f});
                write_r(rd, sb.i32_to_u32(out_v));
            } else {
                SpirvBuilder::emit_op(sb.body_, spv::OpConvertFToU, {sb.t_u32_, out_v, f});
                write_r(rd, out_v);
            }
            finish_pred();
            return true;
        }

        // ---- I2F (reg 0x5CB8, cbuf 0x4CB8, imm 0x38B8/0x39B8) ----
        if ((top16 & 0xFFF8u) == 0x5CB8u || (top16 & 0xFFF8u) == 0x4CB8u || (top16 & 0xFEF8u) == 0x38B8u) {
            u32 src_u = 0;
            if ((top16 & 0xFFF8u) == 0x5CB8u) src_u = read_r(rb);
            else if ((top16 & 0xFFF8u) == 0x4CB8u) src_u = load_cbuf_u32(bits(insn, 38, 34), bits(insn, 33, 20));
            else src_u = sb.const_u32(decode_imm20s_u32(insn));
            const bool is_signed = bit(insn, 13);
            const u32 f = sb.alloc_id();
            if (is_signed) SpirvBuilder::emit_op(sb.body_, spv::OpConvertSToF, {sb.t_f32_, f, sb.u32_to_i32(src_u)});
            else SpirvBuilder::emit_op(sb.body_, spv::OpConvertUToF, {sb.t_f32_, f, src_u});
            write_rf(rd, apply_fmod(f, bit(insn, 49), bit(insn, 45)));
            finish_pred();
            return true;
        }

        // ---- ISCADD (reg 0x5C18, cbuf 0x4C18, imm 0x3818/0x3918) — MUST precede IADD! ----
        if ((top16 & 0xFFF8u) == 0x5C18u || (top16 & 0xFFF8u) == 0x4C18u || (top16 & 0xFEF8u) == 0x3818u) {
            const u32 sh = bits(insn, 43, 39);
            const u32 shifted = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpShiftLeftLogical, {sb.t_u32_, shifted, read_r(ra), sb.const_u32(sh)});
            const u32 b = ((top16 & 0xFFF8u) == 0x5C18u) ? read_r(rb)
                        : ((top16 & 0xFFF8u) == 0x4C18u) ? load_cbuf_u32(bits(insn, 38, 34), bits(insn, 33, 20))
                                                         : sb.const_u32(decode_imm20s_u32(insn));
            const u32 res = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpIAdd, {sb.t_u32_, res, shifted, b});
            write_r(rd, res);
            finish_pred();
            return true;
        }

        // ---- IADD (reg 0x5C10, cbuf 0x4C10, imm 0x3810/0x3910) ----
        if ((top16 & 0xFFF8u) == 0x5C10u || (top16 & 0xFFF8u) == 0x4C10u || (top16 & 0xFEF8u) == 0x3810u) {
            u32 a = read_r(ra);
            u32 b = ((top16 & 0xFFF8u) == 0x5C10u) ? read_r(rb)
                  : ((top16 & 0xFFF8u) == 0x4C10u) ? load_cbuf_u32(bits(insn, 38, 34), bits(insn, 33, 20))
                                                   : sb.const_u32(decode_imm20s_u32(insn));
            const u32 res = sb.alloc_id();
            if (bit(insn, 48)) SpirvBuilder::emit_op(sb.body_, spv::OpISub, {sb.t_u32_, res, a, b});
            else if (bit(insn, 49)) SpirvBuilder::emit_op(sb.body_, spv::OpISub, {sb.t_u32_, res, b, a});
            else SpirvBuilder::emit_op(sb.body_, spv::OpIAdd, {sb.t_u32_, res, a, b});
            write_r(rd, res);
            finish_pred();
            return true;
        }

        // ---- LOP (reg 0x5C40, cbuf 0x4C40, imm 0x3840/0x3940) — MUST precede SHL! ----
        if ((top16 & 0xFFF8u) == 0x5C40u || (top16 & 0xFFF8u) == 0x4C40u || (top16 & 0xFEF8u) == 0x3840u) {
            u32 a = read_r(ra);
            u32 b = ((top16 & 0xFFF8u) == 0x5C40u) ? read_r(rb)
                  : ((top16 & 0xFFF8u) == 0x4C40u) ? load_cbuf_u32(bits(insn, 38, 34), bits(insn, 33, 20))
                                                   : sb.const_u32(decode_imm20s_u32(insn));
            if (bit(insn, 39)) { const u32 t = sb.alloc_id(); SpirvBuilder::emit_op(sb.body_, spv::OpNot, {sb.t_u32_, t, a}); a = t; }
            if (bit(insn, 40)) { const u32 t = sb.alloc_id(); SpirvBuilder::emit_op(sb.body_, spv::OpNot, {sb.t_u32_, t, b}); b = t; }
            const u32 lop = bits(insn, 42, 41);
            u32 res = b;
            if (lop != 3) {
                res = sb.alloc_id();
                const u32 op = (lop == 0) ? spv::OpBitwiseAnd : (lop == 1 ? spv::OpBitwiseOr : spv::OpBitwiseXor);
                SpirvBuilder::emit_op(sb.body_, op, {sb.t_u32_, res, a, b});
            }
            write_r(rd, res);
            finish_pred();
            return true;
        }

        // ---- IMNMX (reg 0x5C20, cbuf 0x4C20, imm20 0x3820/0x3920) — MUST precede SHR! ----
        // bit48=is_signed, bits[41:39]=pred, bit42=neg_pred: pred ? min(a, b) : max(a, b)
        if ((top16 & 0xFFF8u) == 0x5C20u || (top16 & 0xFFF8u) == 0x4C20u || (top16 & 0xFEF8u) == 0x3820u) {
            const u32 a_u = read_r(ra);
            const u32 b_u = ((top16 & 0xFFF8u) == 0x5C20u) ? read_r(rb)
                          : ((top16 & 0xFFF8u) == 0x4C20u) ? load_cbuf_u32(bits(insn, 38, 34), bits(insn, 33, 20))
                                                           : sb.const_u32(decode_imm20s_u32(insn));
            const u32 p_sel = read_p(bits(insn, 41, 39), bit(insn, 42));
            if (bit(insn, 48)) {
                const u32 a_i = sb.u32_to_i32(a_u);
                const u32 b_i = sb.u32_to_i32(b_u);
                const u32 mn = sb.glsl2(sb.t_i32_, spv::GLSL_SMin, a_i, b_i);
                const u32 mx = sb.glsl2(sb.t_i32_, spv::GLSL_SMax, a_i, b_i);
                const u32 res = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpSelect, {sb.t_i32_, res, p_sel, mn, mx});
                write_r(rd, sb.i32_to_u32(res));
            } else {
                const u32 mn = sb.glsl2(sb.t_u32_, spv::GLSL_UMin, a_u, b_u);
                const u32 mx = sb.glsl2(sb.t_u32_, spv::GLSL_UMax, a_u, b_u);
                const u32 res = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpSelect, {sb.t_u32_, res, p_sel, mn, mx});
                write_r(rd, res);
            }
            finish_pred();
            return true;
        }

        // ---- SHL (reg 0x5C48, imm 0x3848) & SHR (reg 0x5C28, imm 0x3828) ----
        if ((top16 & 0xFFF8u) == 0x5C48u || (top16 & 0xFEF8u) == 0x3848u) {
            const u32 a = read_r(ra);
            const u32 b = ((top16 & 0xFFF8u) == 0x5C48u) ? read_r(rb) : sb.const_u32(bits(insn, 25, 20));
            const u32 res = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpShiftLeftLogical, {sb.t_u32_, res, a, b});
            write_r(rd, res);
            finish_pred();
            return true;
        }
        if ((top16 & 0xFFF8u) == 0x5C28u || (top16 & 0xFEF8u) == 0x3828u) {
            const u32 a = read_r(ra);
            const u32 b = ((top16 & 0xFFF8u) == 0x5C28u) ? read_r(rb) : sb.const_u32(bits(insn, 25, 20));
            const u32 res = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, bit(insn, 48) ? spv::OpShiftRightArithmetic : spv::OpShiftRightLogical,
                                  {sb.t_u32_, res, a, b});
            write_r(rd, res);
            finish_pred();
            return true;
        }

        // ---- LDC (0xEF90) ----
        if (top12 == 0xEF9u) {
            const u32 bank = bits(insn, 40, 36);
            const i32 imm_off = sext(bits(insn, 35, 20), 16);
            const u32 base = read_r(ra);
            const u32 addr = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpIAdd, {sb.t_u32_, addr, base, sb.const_u32(static_cast<u32>(imm_off))});
            const u32 sz = bits(insn, 50, 48);
            const u32 count = (sz == 5) ? 2u : (sz == 6 ? 4u : 1u);
            for (u32 i = 0; i < count; ++i) {
                const u32 a_i = (i == 0) ? addr : [&]() {
                    const u32 t = sb.alloc_id();
                    SpirvBuilder::emit_op(sb.body_, spv::OpIAdd, {sb.t_u32_, t, addr, sb.const_u32(i * 4)});
                    return t;
                }();
                write_r(rd + i, load_cbuf_u32_dyn(bank, a_i));
            }
            finish_pred();
            return true;
        }

        // ---- ALD (0xEFD8 — Vertex Input Attribute Load) ----
        if (top12 == 0xEFDu) {
            const u32 attr_off = bits(insn, 29, 20);
            const u32 count = bits(insn, 48, 47) + 1u;
            for (u32 i = 0; i < count; ++i) {
                const u32 cur_off = attr_off + i * 4u;
                if (cur_off >= 0x80u && cur_off < 0x280u) {
                    const u32 loc = (cur_off - 0x80u) >> 4;
                    const u32 comp = (cur_off >> 2) & 3u;
                    const u32 var = ensure_in_attr(loc);
                    if (loc < 32u && (uint_attr_mask & (1u << loc))) {
                        const u32 vec = sb.alloc_id();
                        SpirvBuilder::emit_op(sb.body_, spv::OpLoad, {sb.t_v4u_, vec, var});
                        const u32 cval = sb.alloc_id();
                        SpirvBuilder::emit_op(sb.body_, spv::OpCompositeExtract, {sb.t_u32_, cval, vec, comp});
                        write_r(rd + i, cval);
                    } else if (loc < 32u && (sint_attr_mask & (1u << loc))) {
                        const u32 vec = sb.alloc_id();
                        SpirvBuilder::emit_op(sb.body_, spv::OpLoad, {sb.t_v4i_, vec, var});
                        const u32 cval = sb.alloc_id();
                        SpirvBuilder::emit_op(sb.body_, spv::OpCompositeExtract, {sb.t_i32_, cval, vec, comp});
                        write_r(rd + i, sb.i32_to_u32(cval));
                    } else {
                        const u32 vec = sb.alloc_id();
                        SpirvBuilder::emit_op(sb.body_, spv::OpLoad, {sb.t_v4f_, vec, var});
                        const u32 cval = sb.alloc_id();
                        SpirvBuilder::emit_op(sb.body_, spv::OpCompositeExtract, {sb.t_f32_, cval, vec, comp});
                        write_rf(rd + i, cval);
                    }
                } else if (cur_off == 0x2F8u) {
                    if (!vtx_id_var) {
                        vtx_id_var = sb.add_global_var(sb.t_ptr_in_i32_, spv::SCInput);
                        sb.decorate(vtx_id_var, spv::DecBuiltIn, {spv::BuiltInVertexIndex});
                        iface_vars.push_back(vtx_id_var);
                    }
                    const u32 vi = sb.alloc_id();
                    SpirvBuilder::emit_op(sb.body_, spv::OpLoad, {sb.t_i32_, vi, vtx_id_var});
                    write_r(rd + i, sb.i32_to_u32(vi));
                } else if (cur_off == 0x2FCu) {
                    if (!inst_id_var) {
                        inst_id_var = sb.add_global_var(sb.t_ptr_in_i32_, spv::SCInput);
                        sb.decorate(inst_id_var, spv::DecBuiltIn, {spv::BuiltInInstanceIndex});
                        iface_vars.push_back(inst_id_var);
                    }
                    const u32 ii = sb.alloc_id();
                    SpirvBuilder::emit_op(sb.body_, spv::OpLoad, {sb.t_i32_, ii, inst_id_var});
                    write_r(rd + i, sb.i32_to_u32(ii));
                } else {
                    write_r(rd + i, sb.c_u0_);
                }
            }
            finish_pred();
            return true;
        }

        // ---- AST (0xEFF0 — Vertex Output Attribute Store) ----
        if (top12 == 0xEFFu) {
            const u32 attr_off = bits(insn, 29, 20);
            const u32 count = bits(insn, 48, 47) + 1u;
            for (u32 i = 0; i < count; ++i) {
                const u32 cur_off = attr_off + i * 4u;
                const u32 val = read_r(rd + i);
                if (cur_off == 0x6Cu) {
                    SpirvBuilder::emit_op(sb.body_, spv::OpStore, {pointsize_fn_var, val});
                } else if (cur_off >= 0x70u && cur_off < 0x80u) {
                    const u32 comp = (cur_off - 0x70u) >> 2;
                    SpirvBuilder::emit_op(sb.body_, spv::OpStore, {pos_fn_vars[comp], val});
                } else if (cur_off >= 0x80u && cur_off < 0x280u) {
                    const u32 loc = (cur_off - 0x80u) >> 4;
                    const u32 comp = (cur_off >> 2) & 3u;
                    (void)ensure_out_attr(loc);
                    SpirvBuilder::emit_op(sb.body_, spv::OpStore, {out_attr_fn_vars[comp][loc], val});
                }
            }
            finish_pred();
            return true;
        }

        // ---- IPA (0xE00..0xE07 — Fragment Input Interpolation) ----
        if ((top12 & 0xFF8u) == 0xE00u) {
            const u32 ipa_flags = bits(insn, 55, 51);
            if (ipa_flags != 0u && ipa_flags != 8u) {
                char buf[80];
                std::snprintf(buf, sizeof(buf), "IPA_top12=0x%03x_fl=0x%02x_off=0x%x", top12, ipa_flags, bits(insn, 37, 28));
                diag_hist[buf]++;
                if (diag_special_tex.size() < 16) diag_special_tex.push_back(insn);
            }
            const u32 attr_off = bits(insn, 37, 28);
            const bool is_multiply = bit(insn, 54);
            u32 fval = sb.c_f0_;
            if (attr_off >= 0x70u && attr_off < 0x80u) {
                const u32 fc = ensure_fragcoord();
                const u32 vec = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpLoad, {sb.t_v4f_, vec, fc});
                fval = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpCompositeExtract, {sb.t_f32_, fval, vec, (attr_off - 0x70u) >> 2});
            } else if (attr_off == 0x2E0u || attr_off == 0x2E4u) {
                const u32 pc_v = ensure_pointcoord();
                const u32 vec = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpLoad, {sb.t_v2f_, vec, pc_v});
                fval = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpCompositeExtract, {sb.t_f32_, fval, vec, (attr_off - 0x2E0u) >> 2});
            } else if (attr_off == 0x3FCu) {
                const u32 ff_v = ensure_frontfacing();
                const u32 ffb = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpLoad, {sb.t_bool_, ffb, ff_v});
                const u32 ffu = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpSelect, {sb.t_u32_, ffu, ffb, sb.const_u32(0xFFFFFFFFu), sb.c_u0_});
                fval = sb.u32_to_f32(ffu);
            } else if (attr_off >= 0x80u && attr_off < 0x280u) {
                const u32 loc = (attr_off - 0x80u) >> 4;
                const u32 comp = (attr_off >> 2) & 3u;
                const u32 var = ensure_in_attr(loc);
                const u32 vec = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpLoad, {sb.t_v4f_, vec, var});
                fval = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpCompositeExtract, {sb.t_f32_, fval, vec, comp});

                // Check SPH IMAP: mode 2 = perspective!
                // In Maxwell, IPA.PASS yields (attr * FragCoord.w) and IPA.MULTIPLY yields (attr * FragCoord.w) * Rb.
                const u32 w = sph[6 + (loc / 4)];
                const u32 mode = (w >> ((loc % 4) * 8 + comp * 2)) & 3u;
                if (mode == 2u) {
                    const u32 fc = ensure_fragcoord();
                    const u32 fc_vec = sb.alloc_id();
                    SpirvBuilder::emit_op(sb.body_, spv::OpLoad, {sb.t_v4f_, fc_vec, fc});
                    const u32 fc_w = sb.alloc_id();
                    SpirvBuilder::emit_op(sb.body_, spv::OpCompositeExtract, {sb.t_f32_, fc_w, fc_vec, 3});
                    const u32 scaled = sb.alloc_id();
                    SpirvBuilder::emit_op(sb.body_, spv::OpFMul, {sb.t_f32_, scaled, fval, fc_w});
                    fval = scaled;
                }
            }
            if (is_multiply) {
                const u32 mul = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpFMul, {sb.t_f32_, mul, fval, read_rf(rb)});
                fval = mul;
            }
            write_rf(rd, apply_fsat(fval, bit(insn, 51)));
            finish_pred();
            return true;
        }

        // ---- TEXS (0xD80..0xD9F — Scalar/Bindless Texture Sample: 1D/2D/2D_ARRAY/3D/CUBE + LL/LZ/DC!) ----
        if ((top12 & 0xFE0u) == 0xD80u) {
            tex_used = 1;
            cbuf_mask |= (1u << 2);

            const u32 rd0 = bits(insn, 7, 0);
            const u32 rd1 = bits(insn, 35, 28);
            const u32 cbuf_off = bits(insn, 48, 36);  // dword offset in c[2]
            const u32 swz = bits(insn, 52, 50);
            const u32 tex_type = bits(insn, 56, 53);
            {
                char buf[64];
                std::snprintf(buf, sizeof(buf), "TEXOP_top12=0x%03x_t=%u_swz=%u_b57=%u",
                              top12, tex_type, swz, bit(insn, 57) ? 1u : 0u);
                diag_hist[buf]++;
                if (tex_type != 1u && tex_type != 2u && tex_type != 12u) {
                    if (diag_special_tex.size() < 24) diag_special_tex.push_back(insn);
                }
            }

            // Select matching bindless image array & coordinate/LOD/depth-ref semantics for Maxwell TEXS tex_type!
            u32 t_img = 0, t_sampled = 0, t_ptr_img = 0, arr_var = 0;
            u32 coord = 0;
            u32 lod_val = 0;       // non-zero => explicit LOD
            u32 dref_val = 0;      // non-zero => depth compare (returns scalar f32)
            const bool force_explicit = (stage == MaxwellStage::Vertex);

            switch (tex_type) {
                case 0: {  // 1D.LZ
                    sb.ensure_bindless_textures();
                    t_img = sb.t_img2d_; t_sampled = sb.t_sampled_img2d_; t_ptr_img = sb.t_ptr_img2d_; arr_var = sb.tex2d_arr_var_;
                    coord = sb.alloc_id();
                    SpirvBuilder::emit_op(sb.body_, spv::OpCompositeConstruct, {sb.t_v2f_, coord, read_rf(ra), sb.const_f32(0.5f)});
                    lod_val = sb.c_f0_;
                    break;
                }
                case 1:    // 2D
                case 2: {  // 2D.LZ
                    sb.ensure_bindless_textures();
                    t_img = sb.t_img2d_; t_sampled = sb.t_sampled_img2d_; t_ptr_img = sb.t_ptr_img2d_; arr_var = sb.tex2d_arr_var_;
                    coord = sb.alloc_id();
                    SpirvBuilder::emit_op(sb.body_, spv::OpCompositeConstruct, {sb.t_v2f_, coord, read_rf(ra), read_rf(rb)});
                    if (tex_type == 2u || force_explicit) lod_val = sb.c_f0_;
                    break;
                }
                case 3:    // 2D.LL
                case 14: { // 2D.LL.AOFFI
                    sb.ensure_bindless_textures();
                    t_img = sb.t_img2d_; t_sampled = sb.t_sampled_img2d_; t_ptr_img = sb.t_ptr_img2d_; arr_var = sb.tex2d_arr_var_;
                    coord = sb.alloc_id();
                    SpirvBuilder::emit_op(sb.body_, spv::OpCompositeConstruct, {sb.t_v2f_, coord, read_rf(ra), read_rf(ra + 1u)});
                    lod_val = read_rf(rb);
                    break;
                }
                case 4:    // 2D.DC
                case 5:    // 2D.LL.DC
                case 6: {  // 2D.LZ.DC
                    sb.ensure_bindless_tex2d_shadow();
                    t_img = sb.t_img2d_d_; t_sampled = sb.t_sampled_img2d_d_; t_ptr_img = sb.t_ptr_img2d_d_; arr_var = sb.tex2d_d_arr_var_;
                    coord = sb.alloc_id();
                    SpirvBuilder::emit_op(sb.body_, spv::OpCompositeConstruct, {sb.t_v2f_, coord, read_rf(ra), read_rf(ra + 1u)});
                    if (tex_type == 5u) {
                        lod_val = read_rf(rb);
                        dref_val = read_rf(rb + 1u);
                    } else {
                        dref_val = read_rf(rb);
                        if (tex_type == 6u || force_explicit) lod_val = sb.c_f0_;
                    }
                    break;
                }
                case 7:    // 2D_ARRAY
                case 8:    // 2D_ARRAY.LZ
                case 9: {  // 2D_ARRAY.LZ.DC
                    if (tex_type == 9u) {
                        sb.ensure_bindless_tex2d_array_shadow();
                        t_img = sb.t_img2da_d_; t_sampled = sb.t_sampled_img2da_d_; t_ptr_img = sb.t_ptr_img2da_d_; arr_var = sb.tex2da_d_arr_var_;
                    } else {
                        sb.ensure_bindless_tex2d_array();
                        t_img = sb.t_img2da_; t_sampled = sb.t_sampled_img2da_; t_ptr_img = sb.t_ptr_img2da_; arr_var = sb.tex2da_arr_var_;
                    }
                    const u32 layer_f = sb.alloc_id();
                    SpirvBuilder::emit_op(sb.body_, spv::OpConvertSToF, {sb.t_f32_, layer_f, sb.u32_to_i32(read_r(ra))});
                    coord = sb.alloc_id();
                    SpirvBuilder::emit_op(sb.body_, spv::OpCompositeConstruct, {sb.t_v3f_, coord, read_rf(ra + 1u), read_rf(rb), layer_f});
                    if (tex_type == 8u || tex_type == 9u || force_explicit) lod_val = sb.c_f0_;
                    if (tex_type == 9u) dref_val = read_rf(rb + 1u);
                    break;
                }
                case 10:   // 3D
                case 11: { // 3D.LZ
                    sb.ensure_bindless_tex3d();
                    t_img = sb.t_img3d_; t_sampled = sb.t_sampled_img3d_; t_ptr_img = sb.t_ptr_img3d_; arr_var = sb.tex3d_arr_var_;
                    coord = sb.alloc_id();
                    SpirvBuilder::emit_op(sb.body_, spv::OpCompositeConstruct, {sb.t_v3f_, coord, read_rf(ra), read_rf(ra + 1u), read_rf(rb)});
                    if (tex_type == 11u || force_explicit) lod_val = sb.c_f0_;
                    break;
                }
                case 12:   // CUBE
                case 13: { // CUBE.LL
                    sb.ensure_bindless_texcube();
                    t_img = sb.t_imgcube_; t_sampled = sb.t_sampled_imgcube_; t_ptr_img = sb.t_ptr_imgcube_; arr_var = sb.texcube_arr_var_;
                    coord = sb.alloc_id();
                    SpirvBuilder::emit_op(sb.body_, spv::OpCompositeConstruct, {sb.t_v3f_, coord, read_rf(ra), read_rf(ra + 1u), read_rf(rb)});
                    if (tex_type == 13u) lod_val = read_rf(rb + 1u);
                    else if (force_explicit) lod_val = sb.c_f0_;
                    break;
                }
                default: { // 15: 2D.LZ.AOFFI fallback
                    sb.ensure_bindless_textures();
                    t_img = sb.t_img2d_; t_sampled = sb.t_sampled_img2d_; t_ptr_img = sb.t_ptr_img2d_; arr_var = sb.tex2d_arr_var_;
                    coord = sb.alloc_id();
                    SpirvBuilder::emit_op(sb.body_, spv::OpCompositeConstruct, {sb.t_v2f_, coord, read_rf(ra), read_rf(ra + 1u)});
                    lod_val = sb.c_f0_;
                    break;
                }
            }

            // Load NVN bindless texture handle from c[2][cbuf_off]
            const u32 handle = load_cbuf_u32(2, cbuf_off);
            const u32 tex_id_raw = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpBitwiseAnd, {sb.t_u32_, tex_id_raw, handle, sb.const_u32(kMaxBindlessTextures - 1u)});
            const u32 smp_shift = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpShiftRightLogical, {sb.t_u32_, smp_shift, handle, sb.const_u32(20u)});
            const u32 smp_id_raw = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpBitwiseAnd, {sb.t_u32_, smp_id_raw, smp_shift, sb.const_u32(kMaxBindlessSamplers - 1u)});

            const u32 p_img = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpAccessChain, {t_ptr_img, p_img, arr_var, tex_id_raw});
            sb.decorate(p_img, spv::DecNonUniform);
            const u32 img = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpLoad, {t_img, img, p_img});

            const u32 p_smp = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpAccessChain, {sb.t_ptr_sampler_, p_smp, sb.sampler_arr_var_, smp_id_raw});
            sb.decorate(p_smp, spv::DecNonUniform);
            const u32 smp = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpLoad, {sb.t_sampler_, smp, p_smp});

            const u32 sampled = sb.alloc_id();
            SpirvBuilder::emit_op(sb.body_, spv::OpSampledImage, {t_sampled, sampled, img, smp});

            const u32 texel = sb.alloc_id();
            if (dref_val != 0) {
                if (lod_val != 0) {
                    SpirvBuilder::emit_op(sb.body_, spv::OpImageSampleDrefExplicitLod,
                                          {sb.t_f32_, texel, sampled, coord, dref_val, 0x2u /* Lod */, lod_val});
                } else {
                    SpirvBuilder::emit_op(sb.body_, spv::OpImageSampleDrefImplicitLod,
                                          {sb.t_f32_, texel, sampled, coord, dref_val});
                }
            } else if (lod_val != 0) {
                SpirvBuilder::emit_op(sb.body_, spv::OpImageSampleExplicitLod,
                                      {sb.t_v4f_, texel, sampled, coord, 0x2u /* Lod */, lod_val});
            } else {
                SpirvBuilder::emit_op(sb.body_, spv::OpImageSampleImplicitLod,
                                      {sb.t_v4f_, texel, sampled, coord});
            }

            auto extract_ch = [&](u32 ch) {
                if (dref_val != 0) return texel;
                const u32 id = sb.alloc_id();
                SpirvBuilder::emit_op(sb.body_, spv::OpCompositeExtract, {sb.t_f32_, id, texel, ch});
                return id;
            };

            if (rd1 == 255u) {
                // Single dest pair: swz -> 0=R, 1=G, 2=B, 3=A, 4=RG, 5=RA, 6=GA, 7=BA
                static constexpr int k1[8][2] = {
                    {0, -1}, {1, -1}, {2, -1}, {3, -1}, {0, 1}, {0, 3}, {1, 3}, {2, 3}};
                write_rf(rd0, extract_ch(static_cast<u32>(k1[swz][0])));
                if (k1[swz][1] >= 0) write_rf(rd0 + 1, extract_ch(static_cast<u32>(k1[swz][1])));
            } else {
                // Two dest pairs: swz -> 0=RGB, 1=RGA, 2=RBA, 3=GBA, 4=RGBA
                static constexpr int k2[8][4] = {
                    {0, 1, 2, -1}, {0, 1, 3, -1}, {0, 2, 3, -1}, {1, 2, 3, -1},
                    {0, 1, 2, 3},  {0, 1, 2, 3},  {0, 1, 2, 3},  {0, 1, 2, 3}};
                write_rf(rd0, extract_ch(static_cast<u32>(k2[swz][0])));
                write_rf(rd0 + 1, extract_ch(static_cast<u32>(k2[swz][1])));
                write_rf(rd1, extract_ch(static_cast<u32>(k2[swz][2])));
                if (k2[swz][3] >= 0) write_rf(rd1 + 1, extract_ch(static_cast<u32>(k2[swz][3])));
            }
            finish_pred();
            return true;
        }

        // Fallback: count unsupported instruction cleanly without emitting invalid SPIR-V
        ++num_unsupported;
        unsupported_insns.push_back(insn);
        (void)top10;
        finish_pred();
        return true;
    }
};

}  // namespace

bool compile_maxwell_to_spirv(
    const u8* ctrl_data,
    std::size_t ctrl_size,
    const u8* gpu_data,
    std::size_t gpu_size,
    CompiledShader& out,
    std::string& err,
    u32 uint_attr_mask,
    u32 sint_attr_mask,
    u32 fs_rt_mask) {
    out = CompiledShader{};
    if (!ctrl_data || ctrl_size < 0x720 || !gpu_data || gpu_size < 0x90) {
        err = "Invalid NVN shader control/code buffer";
        return false;
    }

    u32 magic = 0;
    std::memcpy(&magic, ctrl_data, 4);
    if (magic != 0x98761234u) {
        err = "Unexpected NVN control magic (expected 0x98761234)";
        return false;
    }

    u32 code_size = 0, c1_off = 0, c1_end = 0, sph_off = 0, num_regs = 0;
    std::memcpy(&code_size, ctrl_data + 0x6F8, 4);
    std::memcpy(&c1_off, ctrl_data + 0x700, 4);
    std::memcpy(&c1_end, ctrl_data + 0x704, 4);
    std::memcpy(&sph_off, ctrl_data + 0x708, 4);
    std::memcpy(&num_regs, ctrl_data + 0x70C, 4);

    if (sph_off + 0x50 > gpu_size) {
        err = "SPH offset out of GPU data bounds";
        return false;
    }

    ShaderState st;
    st.uint_attr_mask = uint_attr_mask;
    st.sint_attr_mask = sint_attr_mask;
    st.fs_rt_mask = fs_rt_mask;
    std::memcpy(st.sph, gpu_data + sph_off, 80);
    const u32 st_code = (st.sph[0] >> 10) & 0xFu;
    switch (st_code) {
        case 1: st.stage = MaxwellStage::Vertex; break;
        case 2: st.stage = MaxwellStage::TessControl; break;
        case 3: st.stage = MaxwellStage::TessEval; break;
        case 4: st.stage = MaxwellStage::Geometry; break;
        case 5: st.stage = MaxwellStage::Fragment; break;
        default: st.stage = MaxwellStage::Unknown; break;
    }
    if (st.stage != MaxwellStage::Vertex && st.stage != MaxwellStage::Fragment) {
        err = "Only Vertex and Fragment stages supported in Phase 3 bring-up";
        return false;
    }
    out.stage = st.stage;

    if (c1_end > c1_off && c1_end <= gpu_size) {
        st.c1_data = gpu_data + c1_off;
        st.c1_size = c1_end - c1_off;
    }

    // Decode all 64-bit SASS instructions from [sph_off + 0x50 .. + code_size]
    const std::size_t sass_start = sph_off + 0x50;
    const std::size_t sass_end = std::min(sass_start + code_size, gpu_size);
    std::vector<DecodedInsn> insns;
    for (std::size_t off = sass_start; off + 8 <= sass_end; off += 8) {
        const u32 rel = static_cast<u32>(off - sass_start);
        if ((rel % 32u) == 0u) continue;  // skip 64-bit scheduling control word
        u64 raw = 0;
        std::memcpy(&raw, gpu_data + off, 8);
        if (raw == 0) continue;
        insns.push_back({rel, raw});
    }
    if (insns.empty()) {
        err = "Empty Maxwell SASS code section";
        return false;
    }

    // Split into basic blocks if any BRA or SYNC really jumps (self-branch padding after EXIT does not count)
    st.sync_targets = resolve_sync_targets(insns, st.sync_complete);
    std::set<u32> block_starts;
    block_starts.insert(insns[0].byte_off);
    for (std::size_t i = 0; i < insns.size(); ++i) {
        const u32 off = insns[i].byte_off;
        const u32 next_off = (i + 1 < insns.size()) ? insns[i + 1].byte_off : 0xFFFFu;
        u32 target = off;  // off = not a jump
        if (bits(insns[i].raw, 63, 52) == 0xE24u) {
            target = branch_target(insns[i]);
        } else if (const auto it = st.sync_targets.find(off);
                   it != st.sync_targets.end() && it->second != kUnresolvedSync && it->second != next_off) {
            target = it->second;
        }
        if (target == off) continue;
        block_starts.insert(target);
        if (i + 1 < insns.size()) block_starts.insert(next_off);
        st.use_loop = true;
    }

    // Initialize SPIR-V module
    st.sb.init_base_types();
    const u32 main_fn = st.sb.alloc_id();
    const u32 entry_lbl = st.sb.alloc_id();
    SpirvBuilder::emit_op(st.sb.func_entry_, spv::OpLabel, {entry_lbl});

    // Allocate GPRs (always at least 32 to avoid out-of-range reg indices) and P0..P6
    const u32 gpr_cnt = std::clamp(std::max(num_regs + 4u, 32u), 32u, 128u);
    st.r_vars.resize(gpr_cnt);
    for (u32 r = 0; r < gpr_cnt; ++r) {
        st.r_vars[r] = st.sb.alloc_id();
        SpirvBuilder::emit_op(st.sb.func_entry_, spv::OpVariable, {st.sb.t_ptr_fn_u32_, st.r_vars[r], spv::SCFunction});
    }
    for (u32 p = 0; p < 7; ++p) {
        st.p_vars[p] = st.sb.alloc_id();
        SpirvBuilder::emit_op(st.sb.func_entry_, spv::OpVariable, {st.sb.t_ptr_fn_bool_, st.p_vars[p], spv::SCFunction});
    }
    if (st.stage == MaxwellStage::Vertex) {
        st.pos_var = st.sb.add_global_var(st.sb.t_ptr_out_v4f_, spv::SCOutput);
        st.sb.decorate(st.pos_var, spv::DecBuiltIn, {spv::BuiltInPosition});
        st.iface_vars.push_back(st.pos_var);
        for (u32 c = 0; c < 4; ++c) {
            st.pos_fn_vars[c] = st.sb.alloc_id();
            SpirvBuilder::emit_op(st.sb.func_entry_, spv::OpVariable, {st.sb.t_ptr_fn_u32_, st.pos_fn_vars[c], spv::SCFunction});
        }
        st.pointsize_var = st.sb.add_global_var(st.sb.t_ptr_out_f32_, spv::SCOutput);
        st.sb.decorate(st.pointsize_var, spv::DecBuiltIn, {spv::BuiltInPointSize});
        st.iface_vars.push_back(st.pointsize_var);
        st.pointsize_fn_var = st.sb.alloc_id();
        SpirvBuilder::emit_op(st.sb.func_entry_, spv::OpVariable, {st.sb.t_ptr_fn_u32_, st.pointsize_fn_var, spv::SCFunction});
    }
    if (st.use_loop) {
        st.pc_var = st.sb.alloc_id();
        SpirvBuilder::emit_op(st.sb.func_entry_, spv::OpVariable, {st.sb.t_ptr_fn_u32_, st.pc_var, spv::SCFunction});
        st.run_var = st.sb.alloc_id();
        SpirvBuilder::emit_op(st.sb.func_entry_, spv::OpVariable, {st.sb.t_ptr_fn_bool_, st.run_var, spv::SCFunction});
    }

    // Zero-initialize registers & predicates in entry block (guarantees deterministic execution!)
    for (u32 r = 0; r < gpr_cnt; ++r) {
        SpirvBuilder::emit_op(st.sb.body_, spv::OpStore, {st.r_vars[r], st.sb.c_u0_});
    }
    for (u32 p = 0; p < 7; ++p) {
        SpirvBuilder::emit_op(st.sb.body_, spv::OpStore, {st.p_vars[p], st.sb.c_false_});
    }
    if (st.stage == MaxwellStage::Vertex) {
        SpirvBuilder::emit_op(st.sb.body_, spv::OpStore, {st.pos_fn_vars[0], st.sb.c_u0_});
        SpirvBuilder::emit_op(st.sb.body_, spv::OpStore, {st.pos_fn_vars[1], st.sb.c_u0_});
        SpirvBuilder::emit_op(st.sb.body_, spv::OpStore, {st.pos_fn_vars[2], st.sb.c_u0_});
        SpirvBuilder::emit_op(st.sb.body_, spv::OpStore, {st.pos_fn_vars[3], st.sb.const_u32(0x3F800000u)});
        SpirvBuilder::emit_op(st.sb.body_, spv::OpStore, {st.pointsize_fn_var, st.sb.const_u32(0x3F800000u)});
    }

    if (!st.use_loop) {
        // Straight-line fast path (zero control-flow loop overhead!)
        bool ended = false;
        bool spv_term = false;
        for (std::size_t i = 0; i < insns.size(); ++i) {
            const u32 next_pc = (i + 1 < insns.size()) ? insns[i + 1].byte_off : 0xFFFFu;
            st.emit_instruction(insns[i], next_pc, ended, spv_term);
            if (ended) break;
        }
        if (!spv_term) {
            st.emit_stage_epilogue();
            SpirvBuilder::emit_op(st.sb.body_, spv::OpReturn, {});
        }
    } else {
        // Structured PC-switch dispatcher loop (100% valid SPIR-V for ANY Maxwell CFG!)
        struct Block {
            u32 start_pc = 0;
            u32 label_id = 0;
            std::vector<std::size_t> indices;
        };
        std::vector<Block> blocks;
        for (std::size_t i = 0; i < insns.size(); ++i) {
            if (blocks.empty() || block_starts.count(insns[i].byte_off)) {
                blocks.push_back({insns[i].byte_off, st.sb.alloc_id(), {}});
            }
            blocks.back().indices.push_back(i);
        }

        SpirvBuilder::emit_op(st.sb.body_, spv::OpStore, {st.pc_var, st.sb.const_u32(insns[0].byte_off)});
        SpirvBuilder::emit_op(st.sb.body_, spv::OpStore, {st.run_var, st.sb.c_true_});

        const u32 lbl_loop_hdr = st.sb.alloc_id();
        const u32 lbl_loop_body = st.sb.alloc_id();
        const u32 lbl_loop_cont = st.sb.alloc_id();
        const u32 lbl_loop_exit = st.sb.alloc_id();
        const u32 lbl_sw_default = st.sb.alloc_id();
        const u32 lbl_sw_merge = st.sb.alloc_id();

        SpirvBuilder::emit_op(st.sb.body_, spv::OpBranch, {lbl_loop_hdr});
        SpirvBuilder::emit_op(st.sb.body_, spv::OpLabel, {lbl_loop_hdr});
        const u32 running = st.sb.alloc_id();
        SpirvBuilder::emit_op(st.sb.body_, spv::OpLoad, {st.sb.t_bool_, running, st.run_var});
        SpirvBuilder::emit_op(st.sb.body_, spv::OpLoopMerge, {lbl_loop_exit, lbl_loop_cont, 0});
        SpirvBuilder::emit_op(st.sb.body_, spv::OpBranchConditional, {running, lbl_loop_body, lbl_loop_exit});

        SpirvBuilder::emit_op(st.sb.body_, spv::OpLabel, {lbl_loop_body});
        const u32 cur_pc = st.sb.alloc_id();
        SpirvBuilder::emit_op(st.sb.body_, spv::OpLoad, {st.sb.t_u32_, cur_pc, st.pc_var});
        SpirvBuilder::emit_op(st.sb.body_, spv::OpSelectionMerge, {lbl_sw_merge, 0});
        {
            std::vector<u32> sw = {cur_pc, lbl_sw_default};
            for (const auto& blk : blocks) {
                sw.push_back(blk.start_pc);
                sw.push_back(blk.label_id);
            }
            SpirvBuilder::emit_op_vec(st.sb.body_, spv::OpSwitch, sw);
        }

        for (std::size_t bi = 0; bi < blocks.size(); ++bi) {
            const auto& blk = blocks[bi];
            SpirvBuilder::emit_op(st.sb.body_, spv::OpLabel, {blk.label_id});
            bool term = false;
            bool spv_term = false;
            for (std::size_t idx : blk.indices) {
                const u32 next_pc = (idx + 1 < insns.size()) ? insns[idx + 1].byte_off : 0xFFFFu;
                st.emit_instruction(insns[idx], next_pc, term, spv_term);
                if (term) break;
            }
            if (!term) {
                const u32 fall_pc = (bi + 1 < blocks.size()) ? blocks[bi + 1].start_pc : 0xFFFFu;
                if (fall_pc == 0xFFFFu) {
                    SpirvBuilder::emit_op(st.sb.body_, spv::OpStore, {st.run_var, st.sb.c_false_});
                } else {
                    SpirvBuilder::emit_op(st.sb.body_, spv::OpStore, {st.pc_var, st.sb.const_u32(fall_pc)});
                }
            }
            if (!spv_term) {
                SpirvBuilder::emit_op(st.sb.body_, spv::OpBranch, {lbl_sw_merge});
            }
        }

        SpirvBuilder::emit_op(st.sb.body_, spv::OpLabel, {lbl_sw_default});
        SpirvBuilder::emit_op(st.sb.body_, spv::OpStore, {st.run_var, st.sb.c_false_});
        SpirvBuilder::emit_op(st.sb.body_, spv::OpBranch, {lbl_sw_merge});

        SpirvBuilder::emit_op(st.sb.body_, spv::OpLabel, {lbl_sw_merge});
        SpirvBuilder::emit_op(st.sb.body_, spv::OpBranch, {lbl_loop_cont});

        SpirvBuilder::emit_op(st.sb.body_, spv::OpLabel, {lbl_loop_cont});
        SpirvBuilder::emit_op(st.sb.body_, spv::OpBranch, {lbl_loop_hdr});

        SpirvBuilder::emit_op(st.sb.body_, spv::OpLabel, {lbl_loop_exit});
        st.emit_stage_epilogue();
        SpirvBuilder::emit_op(st.sb.body_, spv::OpReturn, {});
    }

    // Fill metadata & finalize SPIR-V words
    out.cbuf_mask = st.cbuf_mask;
    out.tex_used = st.tex_used;
    for (const auto& [loc, _] : st.in_attr_vars) {
        if (loc < 32) out.input_attr_mask |= (1u << loc);
    }
    for (const auto& [loc, _] : st.out_attr_vars) {
        if (loc < 32) out.output_attr_mask |= (1u << loc);
    }
    out.num_insns = static_cast<u32>(insns.size());
    out.num_unsupported = st.num_unsupported;
    out.unsupported_insns = std::move(st.unsupported_insns);
    if (!st.diag_hist.empty() || !st.diag_special_tex.empty()) {
        std::string s;
        for (const auto& [k, cnt] : st.diag_hist) {
            char b[96];
            std::snprintf(b, sizeof(b), "%s:%u ", k.c_str(), cnt);
            s += b;
        }
        if (!st.diag_special_tex.empty()) {
            s += "| raw:";
            for (u64 r : st.diag_special_tex) {
                char b[32];
                std::snprintf(b, sizeof(b), " 0x%016llx", static_cast<unsigned long long>(r));
                s += b;
            }
        }
        out.info = std::move(s);
    }

    const u32 exec_model = (st.stage == MaxwellStage::Vertex) ? spv::ExecModelVertex : spv::ExecModelFragment;
    out.spirv = st.sb.finish(exec_model, main_fn, st.iface_vars);
    return true;
}

}  // namespace b2::gfx
