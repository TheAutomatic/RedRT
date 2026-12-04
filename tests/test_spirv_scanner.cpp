#include "test_framework.h"

#include "common/spirv_scanner.h"

#include <cstring>
#include <vector>

using namespace rdna4;

namespace {

// Minimal synthetic SPIR-V binary builder for offline unit tests.
class SpirvBuilder {
public:
    SpirvBuilder() {
        words_.push_back(kSpirvMagic);
        words_.push_back(0x00010300u);  // SPIR-V 1.3
        words_.push_back(0u);           // Generator
        words_.push_back(100u);         // Bound
        words_.push_back(0u);           // Schema
    }

    void Emit(uint16_t opcode, const std::vector<uint32_t>& operands) {
        const uint16_t wc = static_cast<uint16_t>(1 + operands.size());
        words_.push_back((static_cast<uint32_t>(wc) << 16) | opcode);
        for (uint32_t w : operands) {
            words_.push_back(w);
        }
    }

    void EmitEntryPoint(uint32_t exec_model, uint32_t func_id, const char* name) {
        std::vector<uint32_t> ops;
        ops.push_back(exec_model);
        ops.push_back(func_id);
        const size_t len = std::strlen(name) + 1;  // Include null terminator
        const size_t str_words = (len + 3) / 4;
        for (size_t i = 0; i < str_words; ++i) {
            uint32_t w = 0;
            for (size_t b = 0; b < 4; ++b) {
                const size_t idx = i * 4 + b;
                if (idx < len) {
                    w |= static_cast<uint32_t>(static_cast<uint8_t>(name[idx])) << (8 * b);
                }
            }
            ops.push_back(w);
        }
        Emit(15 /* OpEntryPoint */, ops);
    }

    void EmitLocalSize(uint32_t ep_id, uint32_t x, uint32_t y, uint32_t z) {
        Emit(16 /* OpExecutionMode */, {ep_id, 17 /* LocalSize */, x, y, z});
    }

    void EmitLocalSizeId(uint32_t ep_id, uint32_t id_x, uint32_t id_y, uint32_t id_z) {
        Emit(331 /* OpExecutionModeId */, {ep_id, 38 /* LocalSizeId */, id_x, id_y, id_z});
    }

    void EmitDecorateSpecId(uint32_t target_id, uint32_t spec_id) {
        Emit(71 /* OpDecorate */, {target_id, 1 /* SpecId */, spec_id});
    }

    void EmitConstantU32(uint32_t type_id, uint32_t result_id, uint32_t val) {
        Emit(43 /* OpConstant */, {type_id, result_id, val});
    }

    void EmitSpecConstantU32(uint32_t type_id, uint32_t result_id, uint32_t default_val) {
        Emit(50 /* OpSpecConstant */, {type_id, result_id, default_val});
    }

    void BeginFunction(uint32_t result_type, uint32_t func_id, uint32_t func_type) {
        Emit(54 /* OpFunction */, {result_type, func_id, 0u, func_type});
    }

    void EmitFunctionCall(uint32_t result_type, uint32_t result_id, uint32_t callee_id) {
        Emit(57 /* OpFunctionCall */, {result_type, result_id, callee_id});
    }

    void EmitGroupNonUniformBallot(uint32_t result_type, uint32_t result_id, uint32_t scope_id, uint32_t pred_id) {
        Emit(339 /* OpGroupNonUniformBallot */, {result_type, result_id, scope_id, pred_id});
    }

    void EndFunction() {
        Emit(56 /* OpFunctionEnd */, {});
    }

    const std::vector<uint32_t>& Words() const { return words_; }

private:
    std::vector<uint32_t> words_;
};

}  // namespace

// REQUIRED NEGATIVE TEST: Second unrelated entry point in the same SPIR-V module
// contains OpGroupNonUniformBallot -> MUST produce 0 false positives for entry_clean!
RDNA4_TEST(SpirvScanner_UnrelatedEntryPointBallotZeroFalsePositive) {
    SpirvBuilder spv;
    constexpr uint32_t kVoid = 1;
    constexpr uint32_t kFnType = 2;
    constexpr uint32_t kUvec4 = 3;
    constexpr uint32_t kEntryClean = 10;
    constexpr uint32_t kEntryBallot = 20;
    constexpr uint32_t kOrphanHelper = 30;

    spv.EmitEntryPoint(kSpvExecutionModelGLCompute, kEntryClean, "entry_clean");
    spv.EmitEntryPoint(kSpvExecutionModelGLCompute, kEntryBallot, "entry_ballot");
    spv.EmitLocalSize(kEntryClean, 64, 1, 1);
    spv.EmitLocalSize(kEntryBallot, 32, 1, 1);

    // entry_clean: no ballot, no calls to ballot functions.
    spv.BeginFunction(kVoid, kEntryClean, kFnType);
    spv.EndFunction();

    // entry_ballot: directly uses OpGroupNonUniformBallot.
    spv.BeginFunction(kVoid, kEntryBallot, kFnType);
    spv.EmitGroupNonUniformBallot(kUvec4, 21, 4, 5);
    spv.EndFunction();

    // Unreachable orphan helper also uses OpGroupNonUniformBallot.
    spv.BeginFunction(kVoid, kOrphanHelper, kFnType);
    spv.EmitGroupNonUniformBallot(kUvec4, 31, 4, 5);
    spv.EndFunction();

    const auto clean_res = ScanSpirvEntryPoint(
        spv.Words().data(), spv.Words().size(), kSpvExecutionModelGLCompute, "entry_clean");
    EXPECT_TRUE(clean_res.valid_spirv);
    EXPECT_TRUE(clean_res.entry_found);
    EXPECT_FALSE(clean_res.has_group_non_uniform_ballot);  // MUST be 0 false positives!
    EXPECT_EQ(clean_res.reachable_function_count, size_t{1});
    EXPECT_TRUE(clean_res.has_resolved_local_size);
    EXPECT_EQ(clean_res.resolved_local_size_x, 64u);

    const auto ballot_res = ScanSpirvEntryPoint(
        spv.Words().data(), spv.Words().size(), kSpvExecutionModelGLCompute, "entry_ballot");
    EXPECT_TRUE(ballot_res.valid_spirv);
    EXPECT_TRUE(ballot_res.entry_found);
    EXPECT_TRUE(ballot_res.has_group_non_uniform_ballot);
    EXPECT_EQ(ballot_res.resolved_local_size_x, 32u);
}

// REQUIRED POSITIVE TEST: Ballot reachable transitively across OpFunctionCall chain.
RDNA4_TEST(SpirvScanner_TransitiveOpFunctionCallBallotDetected) {
    SpirvBuilder spv;
    constexpr uint32_t kVoid = 1;
    constexpr uint32_t kFnType = 2;
    constexpr uint32_t kUvec4 = 3;
    constexpr uint32_t kMain = 10;
    constexpr uint32_t kHelperA = 11;
    constexpr uint32_t kHelperB = 12;
    constexpr uint32_t kOtherClean = 20;

    spv.EmitEntryPoint(kSpvExecutionModelGLCompute, kMain, "main");
    spv.EmitEntryPoint(kSpvExecutionModelGLCompute, kOtherClean, "other_clean");
    spv.EmitLocalSize(kMain, 32, 1, 1);

    spv.BeginFunction(kVoid, kMain, kFnType);
    spv.EmitFunctionCall(kVoid, 40, kHelperA);
    spv.EndFunction();

    spv.BeginFunction(kVoid, kHelperA, kFnType);
    spv.EmitFunctionCall(kVoid, 41, kHelperB);
    spv.EndFunction();

    spv.BeginFunction(kVoid, kHelperB, kFnType);
    spv.EmitGroupNonUniformBallot(kUvec4, 42, 4, 5);
    spv.EndFunction();

    spv.BeginFunction(kVoid, kOtherClean, kFnType);
    spv.EndFunction();

    const auto main_res = ScanSpirvEntryPoint(
        spv.Words().data(), spv.Words().size(), kSpvExecutionModelGLCompute, "main");
    EXPECT_TRUE(main_res.valid_spirv);
    EXPECT_TRUE(main_res.entry_found);
    EXPECT_TRUE(main_res.has_group_non_uniform_ballot);
    EXPECT_EQ(main_res.reachable_function_count, size_t{3});

    const auto other_res = ScanSpirvEntryPoint(
        spv.Words().data(), spv.Words().size(), kSpvExecutionModelGLCompute, "other_clean");
    EXPECT_TRUE(other_res.valid_spirv);
    EXPECT_TRUE(other_res.entry_found);
    EXPECT_FALSE(other_res.has_group_non_uniform_ballot);
}

RDNA4_TEST(SpirvScanner_HandlesCallGraphCycleAndSpecializationLocalSizeId) {
    SpirvBuilder spv;
    constexpr uint32_t kVoid = 1;
    constexpr uint32_t kFnType = 2;
    constexpr uint32_t kU32 = 3;
    constexpr uint32_t kSpecX = 4;
    constexpr uint32_t kConstY = 5;
    constexpr uint32_t kConstZ = 6;
    constexpr uint32_t kMain = 10;
    constexpr uint32_t kHelper = 11;

    spv.EmitEntryPoint(kSpvExecutionModelGLCompute, kMain, "main");
    spv.EmitLocalSizeId(kMain, kSpecX, kConstY, kConstZ);
    spv.EmitDecorateSpecId(kSpecX, 7);
    spv.EmitSpecConstantU32(kU32, kSpecX, 64);  // Default 64
    spv.EmitConstantU32(kU32, kConstY, 2);
    spv.EmitConstantU32(kU32, kConstZ, 1);

    // Cycle: kMain -> kHelper -> kMain (must terminate cleanly).
    spv.BeginFunction(kVoid, kMain, kFnType);
    spv.EmitFunctionCall(kVoid, 50, kHelper);
    spv.EndFunction();

    spv.BeginFunction(kVoid, kHelper, kFnType);
    spv.EmitFunctionCall(kVoid, 51, kMain);
    spv.EndFunction();

    // Default without VkSpecializationInfo -> X = 64
    const auto def_res = ScanSpirvEntryPoint(
        spv.Words().data(), spv.Words().size(), kSpvExecutionModelGLCompute, "main", nullptr);
    EXPECT_TRUE(def_res.valid_spirv);
    EXPECT_TRUE(def_res.has_resolved_local_size);
    EXPECT_EQ(def_res.resolved_local_size_x, 64u);
    EXPECT_EQ(def_res.resolved_local_size_y, 2u);
    EXPECT_EQ(def_res.resolved_local_size_z, 1u);
    EXPECT_FALSE(def_res.has_group_non_uniform_ballot);

    // Override SpecId 7 -> X = 32
    uint32_t override_x = 32;
    VkSpecializationMapEntry map_entry{};
    map_entry.constantID = 7;
    map_entry.offset = 0;
    map_entry.size = sizeof(uint32_t);

    VkSpecializationInfo spec_info{};
    spec_info.mapEntryCount = 1;
    spec_info.pMapEntries = &map_entry;
    spec_info.dataSize = sizeof(uint32_t);
    spec_info.pData = &override_x;

    const auto spec_res = ScanSpirvEntryPoint(
        spv.Words().data(), spv.Words().size(), kSpvExecutionModelGLCompute, "main", &spec_info);
    EXPECT_TRUE(spec_res.valid_spirv);
    EXPECT_TRUE(spec_res.has_resolved_local_size);
    EXPECT_EQ(spec_res.resolved_local_size_x, 32u);
    EXPECT_EQ(spec_res.resolved_local_size_y, 2u);
    EXPECT_EQ(spec_res.resolved_local_size_z, 1u);
}

RDNA4_TEST(SpirvScanner_MalformedInputRejectedSafely) {
    const uint32_t bad_magic[] = {0x12345678u, 0, 0, 0, 0};
    EXPECT_FALSE(ScanSpirvEntryPoint(bad_magic, 5, kSpvExecutionModelGLCompute, "main").valid_spirv);

    // Truncated instruction claiming word count 99.
    const uint32_t truncated[] = {kSpirvMagic, 0x00010300u, 0, 10, 0, (99u << 16) | 15u};
    EXPECT_FALSE(ScanSpirvEntryPoint(truncated, 6, kSpvExecutionModelGLCompute, "main").valid_spirv);

    // Zero word count instruction.
    const uint32_t zero_wc[] = {kSpirvMagic, 0x00010300u, 0, 10, 0, 15u};
    EXPECT_FALSE(ScanSpirvEntryPoint(zero_wc, 6, kSpvExecutionModelGLCompute, "main").valid_spirv);
}

RDNA4_TEST(SpirvScanner_BuiltInWorkgroupSizeTakesPriorityOverLocalSizeAndSpecializes) {
    SpirvBuilder spv;
    constexpr uint32_t kVoid = 1;
    constexpr uint32_t kFnType = 2;
    constexpr uint32_t kU32 = 3;
    constexpr uint32_t kVec3 = 4;
    constexpr uint32_t kSpecX = 5;
    constexpr uint32_t kConstY = 6;
    constexpr uint32_t kConstZ = 7;
    constexpr uint32_t kWgSize = 8;
    constexpr uint32_t kMain = 10;

    spv.EmitEntryPoint(kSpvExecutionModelGLCompute, kMain, "compact_active_pixels");
    // Conflicting fallback LocalSize(8, 8, 1) MUST be overridden by BuiltIn WorkgroupSize!
    spv.EmitLocalSize(kMain, 8, 8, 1);
    spv.EmitDecorateSpecId(kSpecX, 1);
    spv.Emit(71 /* OpDecorate */, {kWgSize, 11 /* BuiltIn */, 25 /* WorkgroupSize */});
    spv.EmitSpecConstantU32(kU32, kSpecX, 64);
    spv.EmitConstantU32(kU32, kConstY, 32);
    spv.EmitConstantU32(kU32, kConstZ, 1);
    spv.Emit(51 /* OpSpecConstantComposite */, {kVec3, kWgSize, kSpecX, kConstY, kConstZ});
    spv.BeginFunction(kVoid, kMain, kFnType);
    spv.EndFunction();

    // Without specialization info -> uses BuiltIn WorkgroupSize default (64, 32, 1), NOT (8, 8, 1).
    const auto def_res = ScanSpirvEntryPoint(
        spv.Words().data(), spv.Words().size(), kSpvExecutionModelGLCompute, "compact_active_pixels");
    EXPECT_TRUE(def_res.valid_spirv);
    EXPECT_TRUE(def_res.entry_found);
    EXPECT_TRUE(def_res.used_builtin_workgroup_size);
    EXPECT_TRUE(def_res.has_resolved_local_size);
    EXPECT_EQ(def_res.resolved_local_size_x, 64u);
    EXPECT_EQ(def_res.resolved_local_size_y, 32u);
    EXPECT_EQ(def_res.resolved_local_size_z, 1u);

    // With specialization override SpecId 1 -> 32 => (32, 32, 1).
    uint32_t override_x = 32;
    VkSpecializationMapEntry entry{1, 0, sizeof(uint32_t)};
    VkSpecializationInfo spec_info{1, &entry, sizeof(uint32_t), &override_x};
    const auto spec_res = ScanSpirvEntryPoint(
        spv.Words().data(), spv.Words().size(), kSpvExecutionModelGLCompute,
        "compact_active_pixels", &spec_info);
    EXPECT_TRUE(spec_res.used_builtin_workgroup_size);
    EXPECT_TRUE(spec_res.has_resolved_local_size);
    EXPECT_EQ(spec_res.resolved_local_size_x, 32u);
    EXPECT_EQ(spec_res.resolved_local_size_y, 32u);
    EXPECT_EQ(spec_res.resolved_local_size_z, 1u);
}

RDNA4_TEST(SpirvScanner_UnresolvableBuiltInWorkgroupSizeDoesNotFallbackToLocalSize) {
    SpirvBuilder spv;
    constexpr uint32_t kVoid = 1;
    constexpr uint32_t kFnType = 2;
    constexpr uint32_t kOpaqueWgId = 9;  // Decorated as BuiltIn WorkgroupSize, e.g. OpSpecConstantOp
    constexpr uint32_t kMain = 10;

    spv.EmitEntryPoint(kSpvExecutionModelGLCompute, kMain, "compact_active_pixels");
    spv.EmitLocalSize(kMain, 32, 32, 1);
    spv.Emit(71 /* OpDecorate */, {kOpaqueWgId, 11 /* BuiltIn */, 25 /* WorkgroupSize */});
    spv.BeginFunction(kVoid, kMain, kFnType);
    spv.EndFunction();

    const auto res = ScanSpirvEntryPoint(
        spv.Words().data(), spv.Words().size(), kSpvExecutionModelGLCompute, "compact_active_pixels");
    EXPECT_TRUE(res.valid_spirv);
    EXPECT_TRUE(res.entry_found);
    EXPECT_TRUE(res.used_builtin_workgroup_size);
    // MUST conservatively fail resolution rather than falling back to stale LocalSize(32,32,1).
    EXPECT_FALSE(res.has_resolved_local_size);
}
