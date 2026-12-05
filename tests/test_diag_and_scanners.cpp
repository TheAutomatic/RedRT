#include "test_framework.h"

#include "common/diag_config.h"
#include "common/dxil_scanner.h"
#include "common/logger.h"
#include "common/profile_loader.h"
#include "common/sha256.h"
#include "common/spirv_scanner.h"
#include "common/toml_parser.h"
#include "vk_layer/layer_entry.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

using namespace rdna4;

namespace {

std::string MakeTempPath(const std::string& leaf) {
#if !defined(_WIN32)
    return "/tmp/redrt_test_" + std::to_string(static_cast<unsigned long long>(getpid())) + "_" +
           leaf;
#else
    return "C:\\Temp\\redrt_test_" + leaf;
#endif
}

std::string ReadWholeFile(const std::string& path) {
    std::ifstream ifs(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
}

std::vector<uint8_t> BuildSyntheticDxbc(bool with_dxil, bool with_sfi0, uint64_t feature_flags) {
    std::vector<uint32_t> part_offsets;
    std::vector<uint8_t> payload;

    auto append_u32 = [](std::vector<uint8_t>& buf, uint32_t v) {
        for (int i = 0; i < 4; ++i) {
            buf.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFFu));
        }
    };
    auto append_u64 = [](std::vector<uint8_t>& buf, uint64_t v) {
        for (int i = 0; i < 8; ++i) {
            buf.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFFu));
        }
    };

    const uint32_t part_count = (with_dxil ? 1u : 0u) + (with_sfi0 ? 1u : 0u);
    const uint32_t header_end = 32u + part_count * 4u;

    std::vector<uint8_t> dxbc(header_end, 0u);
    dxbc[0] = 'D';
    dxbc[1] = 'X';
    dxbc[2] = 'B';
    dxbc[3] = 'C';
    // version = 1
    dxbc[20] = 1u;
    // part_count
    std::memcpy(dxbc.data() + 28, &part_count, sizeof(part_count));

    if (with_dxil) {
        part_offsets.push_back(static_cast<uint32_t>(dxbc.size()));
        dxbc.push_back('D');
        dxbc.push_back('X');
        dxbc.push_back('I');
        dxbc.push_back('L');
        append_u32(dxbc, 4u);
        append_u32(dxbc, 0u);
    }
    if (with_sfi0) {
        part_offsets.push_back(static_cast<uint32_t>(dxbc.size()));
        dxbc.push_back('S');
        dxbc.push_back('F');
        dxbc.push_back('I');
        dxbc.push_back('0');
        append_u32(dxbc, 8u);
        append_u64(dxbc, feature_flags);
    }

    const uint32_t total_size = static_cast<uint32_t>(dxbc.size());
    std::memcpy(dxbc.data() + 24, &total_size, sizeof(total_size));
    for (size_t i = 0; i < part_offsets.size(); ++i) {
        std::memcpy(dxbc.data() + 32 + i * 4, &part_offsets[i], sizeof(uint32_t));
    }
    return dxbc;
}

uint32_t MakeSpvInst(uint16_t wc, uint16_t op) {
    return (static_cast<uint32_t>(wc) << 16) | static_cast<uint32_t>(op);
}

void AppendSpvString(std::vector<uint32_t>& words, const char* str) {
    const size_t len = std::strlen(str) + 1;
    const size_t word_len = (len + 3) / 4;
    const size_t base = words.size();
    words.resize(base + word_len, 0u);
    std::memcpy(words.data() + base, str, len);
}

std::vector<uint32_t> BuildDualEntryRayQueryComputeSpirv() {
    std::vector<uint32_t> spv = {
        kSpirvMagic,
        0x00010500u,
        0u,
        20u,
        0u,
    };

    // OpEntryPoint GLCompute %1 "rq_main"
    std::vector<uint32_t> ep1 = {0u, kSpvExecutionModelGLCompute, 1u};
    AppendSpvString(ep1, "rq_main");
    ep1[0] = MakeSpvInst(static_cast<uint16_t>(ep1.size()), 15u);
    spv.insert(spv.end(), ep1.begin(), ep1.end());

    // OpEntryPoint GLCompute %2 "plain_main"
    std::vector<uint32_t> ep2 = {0u, kSpvExecutionModelGLCompute, 2u};
    AppendSpvString(ep2, "plain_main");
    ep2[0] = MakeSpvInst(static_cast<uint16_t>(ep2.size()), 15u);
    spv.insert(spv.end(), ep2.begin(), ep2.end());

    // OpExecutionMode %1 LocalSize 8 8 1
    spv.push_back(MakeSpvInst(6u, 16u));
    spv.push_back(1u);
    spv.push_back(17u);
    spv.push_back(8u);
    spv.push_back(8u);
    spv.push_back(1u);

    // OpExecutionMode %2 LocalSize 32 1 1
    spv.push_back(MakeSpvInst(6u, 16u));
    spv.push_back(2u);
    spv.push_back(17u);
    spv.push_back(32u);
    spv.push_back(1u);
    spv.push_back(1u);

    // Function %3 (RayQuery helper): OpFunction, OpRayQueryInitializeKHR, OpFunctionEnd
    spv.push_back(MakeSpvInst(5u, 54u));
    spv.push_back(10u);
    spv.push_back(3u);
    spv.push_back(0u);
    spv.push_back(11u);

    spv.push_back(MakeSpvInst(1u, 4473u));  // OpRayQueryInitializeKHR
    spv.push_back(MakeSpvInst(1u, 56u));    // OpFunctionEnd

    // Function %1 ("rq_main") calls helper %3
    spv.push_back(MakeSpvInst(5u, 54u));
    spv.push_back(10u);
    spv.push_back(1u);
    spv.push_back(0u);
    spv.push_back(11u);
    spv.push_back(MakeSpvInst(4u, 57u));  // OpFunctionCall
    spv.push_back(10u);
    spv.push_back(12u);
    spv.push_back(3u);
    spv.push_back(MakeSpvInst(1u, 56u));

    // Function %2 ("plain_main") uses OpGroupNonUniformBallot only
    spv.push_back(MakeSpvInst(5u, 54u));
    spv.push_back(10u);
    spv.push_back(2u);
    spv.push_back(0u);
    spv.push_back(11u);
    spv.push_back(MakeSpvInst(5u, 339u));  // OpGroupNonUniformBallot
    spv.push_back(13u);
    spv.push_back(14u);
    spv.push_back(15u);
    spv.push_back(16u);
    spv.push_back(MakeSpvInst(1u, 56u));

    return spv;
}

struct VkMockDispatchable {
    void* dispatch_key;
    uint32_t tag;
};

struct VkRtMockState {
    uint64_t next_rt_pipe_calls = 0;
    uint64_t next_build_as_calls = 0;
    uint64_t next_trace_rays_calls = 0;
    uint64_t next_compute_pso_calls = 0;
};

VkRtMockState g_vk_rt_mock;
VkMockDispatchable g_rt_inst{&g_vk_rt_mock, 1};
VkMockDispatchable g_rt_phys{&g_vk_rt_mock, 2};
VkMockDispatchable g_rt_dev{&g_vk_rt_mock, 3};
VkMockDispatchable g_rt_cmd{&g_vk_rt_mock, 4};

VKAPI_ATTR VkResult VKAPI_CALL RtMockCreateInstance(const VkInstanceCreateInfo* ci,
                                                    const VkAllocationCallbacks*,
                                                    VkInstance* out) {
    auto* link = const_cast<VkLayerInstanceCreateInfo*>(
        static_cast<const VkLayerInstanceCreateInfo*>(ci->pNext));
    if (link && link->u.pLayerInfo) {
        link->u.pLayerInfo = link->u.pLayerInfo->pNext;
    }
    *out = reinterpret_cast<VkInstance>(&g_rt_inst);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL RtMockDestroyInstance(VkInstance, const VkAllocationCallbacks*) {}

VKAPI_ATTR void VKAPI_CALL RtMockGetPhysProps(VkPhysicalDevice, VkPhysicalDeviceProperties* p) {
    if (p) {
        *p = VkPhysicalDeviceProperties{};
        p->apiVersion = VK_API_VERSION_1_3;
        p->vendorID = 0x1002u;
        p->deviceID = 0x7550u;
        std::snprintf(p->deviceName, VK_MAX_PHYSICAL_DEVICE_NAME_SIZE, "%s",
                      "AMD Radeon RX 9070 XT");
    }
}

VKAPI_ATTR VkResult VKAPI_CALL RtMockCreateDevice(VkPhysicalDevice,
                                                  const VkDeviceCreateInfo*,
                                                  const VkAllocationCallbacks*,
                                                  VkDevice* out) {
    *out = reinterpret_cast<VkDevice>(&g_rt_dev);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL RtMockDestroyDevice(VkDevice, const VkAllocationCallbacks*) {}

VKAPI_ATTR VkResult VKAPI_CALL RtMockCreateShaderModule(VkDevice,
                                                        const VkShaderModuleCreateInfo*,
                                                        const VkAllocationCallbacks*,
                                                        VkShaderModule* out) {
    static uintptr_t seq = 0x100;
    *out = reinterpret_cast<VkShaderModule>(++seq);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL RtMockDestroyShaderModule(VkDevice,
                                                     VkShaderModule,
                                                     const VkAllocationCallbacks*) {}

VKAPI_ATTR VkResult VKAPI_CALL RtMockCreateComputePipelines(VkDevice,
                                                            VkPipelineCache,
                                                            uint32_t count,
                                                            const VkComputePipelineCreateInfo*,
                                                            const VkAllocationCallbacks*,
                                                            VkPipeline* out) {
    g_vk_rt_mock.next_compute_pso_calls++;
    for (uint32_t i = 0; i < count; ++i) {
        out[i] = reinterpret_cast<VkPipeline>(static_cast<uintptr_t>(0x5000 + i));
    }
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL RtMockDestroyPipeline(VkDevice,
                                                 VkPipeline,
                                                 const VkAllocationCallbacks*) {}

VKAPI_ATTR VkResult VKAPI_CALL RtMockCreateRayTracingPipelinesKHR(
    VkDevice,
    VkDeferredOperationKHR,
    VkPipelineCache,
    uint32_t count,
    const VkRayTracingPipelineCreateInfoKHR*,
    const VkAllocationCallbacks*,
    VkPipeline* out) {
    g_vk_rt_mock.next_rt_pipe_calls++;
    for (uint32_t i = 0; i < count; ++i) {
        out[i] = reinterpret_cast<VkPipeline>(static_cast<uintptr_t>(0x9000 + i));
    }
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL RtMockCmdBuildASKHR(
    VkCommandBuffer,
    uint32_t,
    const VkAccelerationStructureBuildGeometryInfoKHR*,
    const VkAccelerationStructureBuildRangeInfoKHR* const*) {
    g_vk_rt_mock.next_build_as_calls++;
}

VKAPI_ATTR void VKAPI_CALL RtMockCmdTraceRaysKHR(
    VkCommandBuffer,
    const VkStridedDeviceAddressRegionKHR*,
    const VkStridedDeviceAddressRegionKHR*,
    const VkStridedDeviceAddressRegionKHR*,
    const VkStridedDeviceAddressRegionKHR*,
    uint32_t,
    uint32_t,
    uint32_t) {
    g_vk_rt_mock.next_trace_rays_calls++;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL RtMockGDPA(VkDevice, const char* name) {
    if (std::strcmp(name, "vkDestroyDevice") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&RtMockDestroyDevice);
    if (std::strcmp(name, "vkCreateShaderModule") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&RtMockCreateShaderModule);
    if (std::strcmp(name, "vkDestroyShaderModule") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&RtMockDestroyShaderModule);
    if (std::strcmp(name, "vkCreateComputePipelines") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&RtMockCreateComputePipelines);
    if (std::strcmp(name, "vkDestroyPipeline") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&RtMockDestroyPipeline);
    if (std::strcmp(name, "vkCreateRayTracingPipelinesKHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&RtMockCreateRayTracingPipelinesKHR);
    if (std::strcmp(name, "vkCmdBuildAccelerationStructuresKHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&RtMockCmdBuildASKHR);
    if (std::strcmp(name, "vkCmdTraceRaysKHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&RtMockCmdTraceRaysKHR);
    return nullptr;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL RtMockGIPA(VkInstance, const char* name) {
    if (std::strcmp(name, "vkCreateInstance") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&RtMockCreateInstance);
    if (std::strcmp(name, "vkDestroyInstance") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&RtMockDestroyInstance);
    if (std::strcmp(name, "vkGetPhysicalDeviceProperties") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&RtMockGetPhysProps);
    if (std::strcmp(name, "vkCreateDevice") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&RtMockCreateDevice);
    if (std::strcmp(name, "vkGetDeviceProcAddr") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&RtMockGDPA);
    if (std::strcmp(name, "vkCmdBuildAccelerationStructuresKHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&RtMockCmdBuildASKHR);
    if (std::strcmp(name, "vkCmdTraceRaysKHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&RtMockCmdTraceRaysKHR);
    return nullptr;
}

VkInstance SetupMockVulkanInstance() {
    VkLayerInstanceLink link{};
    link.pfnNextGetInstanceProcAddr = &RtMockGIPA;

    VkLayerInstanceCreateInfo layer_ci{};
    layer_ci.sType = VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO;
    layer_ci.function = VK_LAYER_LINK_INFO;
    layer_ci.u.pLayerInfo = &link;

    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.apiVersion = VK_API_VERSION_1_3;

    VkInstanceCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ci.pNext = &layer_ci;
    ci.pApplicationInfo = &app;

    auto create_inst =
        reinterpret_cast<PFN_vkCreateInstance>(vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkCreateInstance"));
    VkInstance inst = VK_NULL_HANDLE;
    EXPECT_EQ(create_inst(&ci, nullptr, &inst), VK_SUCCESS);
    return inst;
}

VkDevice SetupMockVulkanDevice(VkInstance inst) {
    VkLayerDeviceLink dev_link{};
    dev_link.pfnNextGetInstanceProcAddr = &RtMockGIPA;
    dev_link.pfnNextGetDeviceProcAddr = &RtMockGDPA;

    VkLayerDeviceCreateInfo dev_layer_ci{};
    dev_layer_ci.sType = VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO;
    dev_layer_ci.function = VK_LAYER_LINK_INFO;
    dev_layer_ci.u.pLayerInfo = &dev_link;

    static const char* kExts[] = {"VK_KHR_acceleration_structure", "VK_KHR_ray_tracing_pipeline",
                                  "VK_KHR_ray_query"};
    VkDeviceCreateInfo dci{};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.pNext = &dev_layer_ci;
    dci.enabledExtensionCount = 3;
    dci.ppEnabledExtensionNames = kExts;

    auto create_dev = reinterpret_cast<PFN_vkCreateDevice>(vkGetInstanceProcAddr(inst, "vkCreateDevice"));
    VkDevice dev = VK_NULL_HANDLE;
    EXPECT_EQ(create_dev(reinterpret_cast<VkPhysicalDevice>(&g_rt_phys), &dci, nullptr, &dev),
              VK_SUCCESS);
    return dev;
}

}  // namespace

RDNA4_TEST(Sha256KnownAnswerVectors) {
    EXPECT_EQ(ComputeSha256Hex(nullptr, 0),
              std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    EXPECT_EQ(ComputeSha256Hex("abc", 3),
              std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    const std::string million_a(1000000, 'a');
    EXPECT_EQ(ComputeSha256Hex(million_a.data(), million_a.size()),
              std::string("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
}

RDNA4_TEST(TomlParserEscapeIntegerAndDepthBoundaries) {
    const auto valid = ParseTomlStrict("basic = \"a\\tb\"\nliteral = 'a\\tb'\n"
                                       "min = -9223372036854775808\n");
    EXPECT_TRUE(valid.ok);
    const auto& root = valid.doc.tables.at("");
    EXPECT_EQ(root.at("basic").str_val, std::string("a\tb"));
    EXPECT_EQ(root.at("literal").str_val, std::string("a\\tb"));
    EXPECT_EQ(root.at("min").int_val, INT64_MIN);
    EXPECT_FALSE(ParseTomlStrict("val = \"\\u1234\"\n").ok);
    EXPECT_FALSE(ParseTomlStrict("val = 9223372036854775808\n").ok);
    EXPECT_FALSE(ParseTomlStrict("val = -9223372036854775809\n").ok);
    EXPECT_TRUE(ParseTomlStrict("val = [[[[[[[[[0]]]]]]]]]\n").ok);
    EXPECT_FALSE(ParseTomlStrict("val = [[[[[[[[[[0]]]]]]]]]]\n").ok);
}

RDNA4_TEST(DiagConfigPrecedenceAndEscaping) {
    ResetLayerStateForTests();
    const std::string cfg_path = MakeTempPath("diag.toml");
    const std::string toml =
        "[diag]\n"
        "mode = \"lite\"\n"
        "output_dir = \"C:\\\\Users\\\\Test\\\\AppData\\\\Local\\\\RedRT\\\\diag\"\n"
        "target_exe = \"afop.exe\"\n"
        "flush_interval_sec = 999\n";
    EXPECT_TRUE(WriteFileAtomic(cfg_path, toml));
    SetDiagConfigPathForTests(cfg_path);

    DiagConfig cfg = LoadDiagConfig();
    EXPECT_EQ(cfg.mode, DiagMode::kLite);
    EXPECT_EQ(cfg.output_dir, std::string("C:\\Users\\Test\\AppData\\Local\\RedRT\\diag"));
    EXPECT_EQ(cfg.target_exe, std::string("afop.exe"));
    EXPECT_EQ(cfg.flush_interval_sec, 300u);  // clamped
    EXPECT_TRUE(DoesDiagTargetMatch(cfg, "D:\\Games\\Avatar\\AFOP.EXE"));
    EXPECT_FALSE(DoesDiagTargetMatch(cfg, "doom.exe"));

    // Verify REDRT_DIAG_CONFIG env path works when test override is cleared.
    SetDiagConfigPathForTests("");
    SetEnvOverrideForTests("REDRT_DIAG_CONFIG", cfg_path);
    DiagConfig env_path_cfg = LoadDiagConfig();
    EXPECT_EQ(env_path_cfg.mode, DiagMode::kLite);
    EXPECT_EQ(env_path_cfg.target_exe, std::string("afop.exe"));

    // Explicit env REDRT_DIAG_MODE=off overrides TOML mode
    SetEnvOverrideForTests("REDRT_DIAG_MODE", "off");
    DiagConfig off_cfg = LoadDiagConfig();
    EXPECT_EQ(off_cfg.mode, DiagMode::kOff);

    EXPECT_EQ(SanitizeDiagFileToken("C:\\Games\\The Great Circle.EXE"),
              std::string("the_great_circle"));
    EXPECT_EQ(EscapeJsonString("a\\b\"c\nd"), std::string("a\\\\b\\\"c\\nd"));

    std::remove(cfg_path.c_str());
    ResetLayerStateForTests();
}

RDNA4_TEST(DiagReportsTomlErrorsAndProfilesRejectOversizedFiles) {
    ResetLayerStateForTests();
    const std::string cfg = MakeTempPath("invalid_diag.toml");
    EXPECT_TRUE(WriteFileAtomic(cfg, "[diag]\noutput_dir = \"C:\\Users\\Test\"\n"));
    SetDiagConfigPathForTests(cfg);
#if !defined(_WIN32)
    const std::string log = MakeTempPath("invalid_diag.log");
    const int saved_stderr = dup(STDERR_FILENO);
    FILE* capture = std::fopen(log.c_str(), "w");
    if (saved_stderr >= 0 && capture) {
        EXPECT_TRUE(dup2(fileno(capture), STDERR_FILENO) >= 0);
        const auto mode = LoadDiagConfig().mode;
        const int restored = dup2(saved_stderr, STDERR_FILENO);
        std::fclose(capture);
        close(saved_stderr);
        EXPECT_TRUE(restored >= 0);
        EXPECT_EQ(mode, DiagMode::kOff);
        EXPECT_TRUE(ReadWholeFile(log).find("at line 2") != std::string::npos);
    } else {
        if (capture) std::fclose(capture);
        if (saved_stderr >= 0) close(saved_stderr);
        EXPECT_TRUE(false);
    }
    std::remove(log.c_str());
#else
    EXPECT_EQ(LoadDiagConfig().mode, DiagMode::kOff);
#endif

    EXPECT_TRUE(WriteFileAtomic(cfg, std::string(1024 * 1024 + 1, ' ')));
    const auto oversized = LoadProfileFromFile(cfg);
    EXPECT_FALSE(oversized.ok);
    EXPECT_TRUE(oversized.error.find("exceeds 1 MiB") != std::string::npos);
    std::remove(cfg.c_str());
    ResetLayerStateForTests();
}

#if !defined(_WIN32)
RDNA4_TEST(LinuxDiagFilesArePrivateAndAuditRejectsSymlinksAndFullFiles) {
    char root[] = "/tmp/redrt_diag_test_XXXXXX";
    if (!mkdtemp(root)) {
        EXPECT_TRUE(false);
        return;
    }
    SetEnvOverrideForTests("XDG_RUNTIME_DIR", root);
    const std::string diag_dir = JoinPathPortable(root, "redrt");
    EXPECT_EQ(ResolveDefaultDiagOutputDir(), diag_dir);
    struct stat st {};
    EXPECT_EQ(stat(diag_dir.c_str(), &st), 0);
    EXPECT_EQ(st.st_mode & 0777, 0700u);

    const std::string target = JoinPathPortable(diag_dir, "target");
    const std::string audit = JoinPathPortable(diag_dir, "audit.jsonl");
    EXPECT_TRUE(WriteFileAtomic(target, "keep"));
    EXPECT_EQ(stat(target.c_str(), &st), 0);
    EXPECT_EQ(st.st_mode & 0777, 0600u);
    EXPECT_EQ(symlink(target.c_str(), audit.c_str()), 0);
    SetAuditFilePathForTests(audit);
    EXPECT_TRUE(WriteAuditJsonlRecord({}).empty());
    EXPECT_EQ(ReadWholeFile(target), std::string("keep"));
    std::remove(audit.c_str());

    EXPECT_EQ(WriteAuditJsonlRecord({}), audit);
    constexpr off_t cap = 16 * 1024 * 1024;
    EXPECT_EQ(truncate(audit.c_str(), cap), 0);
    EXPECT_TRUE(WriteAuditJsonlRecord({}).empty());
    EXPECT_EQ(stat(audit.c_str(), &st), 0);
    EXPECT_EQ(st.st_size, cap);

    std::remove(audit.c_str());
    std::remove(target.c_str());
    rmdir(diag_dir.c_str());
    EXPECT_EQ(symlink(root, diag_dir.c_str()), 0);
    EXPECT_TRUE(ResolveDefaultDiagOutputDir().empty());
    std::remove(diag_dir.c_str());
    rmdir(root);
    ResetLayerStateForTests();
}
#endif

RDNA4_TEST(DxilAndPsoStreamScanners) {
    auto yes = BuildSyntheticDxbc(true, true, kD3dShaderRequiresRaytracingTier11 | 0x4u);
    auto r1 = ScanDxbcShaderFeatures(yes.data(), yes.size());
    EXPECT_TRUE(r1.valid_dxbc);
    EXPECT_TRUE(r1.is_dxil);
    EXPECT_TRUE(r1.has_sfi0);
    EXPECT_TRUE(r1.requires_raytracing_tier_1_1);

    auto no = BuildSyntheticDxbc(true, true, 0x4u);
    auto r2 = ScanDxbcShaderFeatures(no.data(), no.size());
    EXPECT_TRUE(r2.valid_dxbc);
    EXPECT_FALSE(r2.requires_raytracing_tier_1_1);

    // Corrupted/truncated bounds check
    EXPECT_FALSE(ScanDxbcShaderFeatures(yes.data(), 20).valid_dxbc);
    std::vector<uint8_t> absurd_count = yes;
    uint32_t bad_cnt = 0xFFFFFFu;
    std::memcpy(absurd_count.data() + 28, &bad_cnt, 4);
    EXPECT_FALSE(ScanDxbcShaderFeatures(absurd_count.data(), absurd_count.size()).valid_dxbc);

    // Win64 D3D12_PIPELINE_STATE_STREAM_DESC stream:
    //   [0] ROOT_SIGNATURE (total 16)
    //   [8] BLEND (total 336)
    //   [10] RASTERIZER (total 48)
    //   [21] DEPTH_STENCIL1 (total 64)
    //   [22] VIEW_INSTANCING (total 32)
    //   [6] CS (total 24: +0 type=6, +8 ptr, +16 size)
    std::vector<uint8_t> stream(16 + 336 + 48 + 64 + 32 + 24, 0u);
    size_t off = 0;
    auto write_u32 = [&](size_t pos, uint32_t v) { std::memcpy(stream.data() + pos, &v, 4); };
    auto write_u64 = [&](size_t pos, uint64_t v) { std::memcpy(stream.data() + pos, &v, 8); };
    write_u32(off, 0u); off += 16;
    write_u32(off, 8u); off += 336;
    write_u32(off, 10u); off += 48;
    write_u32(off, 21u); off += 64;
    write_u32(off, 22u); off += 32;
    write_u32(off, 6u);
    write_u64(off + 8, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(yes.data())));
    write_u64(off + 16, static_cast<uint64_t>(yes.size()));

    EXPECT_TRUE(ScanD3d12PipelineStateStreamForRayQuery(stream.data(), stream.size()));

    // Point CS at non-RayQuery shader -> false
    write_u64(off + 8, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(no.data())));
    write_u64(off + 16, static_cast<uint64_t>(no.size()));
    EXPECT_FALSE(ScanD3d12PipelineStateStreamForRayQuery(stream.data(), stream.size()));

    // Unknown subobject type stops safely
    write_u32(0, 99u);
    write_u64(off + 8, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(yes.data())));
    EXPECT_FALSE(ScanD3d12PipelineStateStreamForRayQuery(stream.data(), stream.size()));

    // ILDB variant + extended subobjects: AS(24), MS(25), DEPTH_STENCIL2(26), RASTERIZER1(27), RASTERIZER2(28) + CS(6)
    std::vector<uint8_t> ildb = yes;
    const uint32_t dxil_off = 32u + 8u;
    ildb[dxil_off + 0] = 'I';
    ildb[dxil_off + 1] = 'L';
    ildb[dxil_off + 2] = 'D';
    ildb[dxil_off + 3] = 'B';
    auto r_ildb = ScanDxbcShaderFeatures(ildb.data(), ildb.size());
    EXPECT_TRUE(r_ildb.valid_dxbc);
    EXPECT_TRUE(r_ildb.is_dxil);
    EXPECT_TRUE(r_ildb.requires_raytracing_tier_1_1);

    // Truncated SFI0 payload (< 8 bytes) stays bounded and returns false
    std::vector<uint8_t> trunc_sfi0 = ildb;
    trunc_sfi0.resize(trunc_sfi0.size() - 4u);
    uint32_t trunc_total = static_cast<uint32_t>(trunc_sfi0.size());
    std::memcpy(trunc_sfi0.data() + 24, &trunc_total, 4);
    EXPECT_FALSE(ScanDxbcShaderFeatures(trunc_sfi0.data(), trunc_sfi0.size()).requires_raytracing_tier_1_1);

    // Win64 extended stream: AS, MS, DS2, RAST1, RAST2, serialized root signature, CS.
    std::vector<uint8_t> ext_stream(24 + 24 + 64 + 48 + 48 + 24 + 24, 0u);
    size_t eoff = 0;
    auto write_e32 = [&](size_t pos, uint32_t v) { std::memcpy(ext_stream.data() + pos, &v, 4); };
    auto write_e64 = [&](size_t pos, uint64_t v) { std::memcpy(ext_stream.data() + pos, &v, 8); };
    write_e32(eoff, 24u); eoff += 24;
    write_e32(eoff, 25u); eoff += 24;
    write_e32(eoff, 26u); eoff += 64;
    write_e32(eoff, 27u); eoff += 48;
    write_e32(eoff, 28u); eoff += 48;
    write_e32(eoff, 29u); eoff += 24;
    write_e32(eoff, 6u);
    write_e64(eoff + 8, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(ildb.data())));
    write_e64(eoff + 16, static_cast<uint64_t>(ildb.size()));
    EXPECT_TRUE(ScanD3d12PipelineStateStreamForRayQuery(ext_stream.data(), ext_stream.size()));
}

RDNA4_TEST(SpirvRayQueryCallGraphScopedPerEntryPoint) {
    const auto spv = BuildDualEntryRayQueryComputeSpirv();
    const auto rq = ScanSpirvEntryPoint(spv.data(), spv.size(), kSpvExecutionModelGLCompute, "rq_main");
    EXPECT_TRUE(rq.valid_spirv);
    EXPECT_TRUE(rq.entry_found);
    EXPECT_TRUE(rq.has_ray_query);
    EXPECT_FALSE(rq.has_group_non_uniform_ballot);

    const auto plain =
        ScanSpirvEntryPoint(spv.data(), spv.size(), kSpvExecutionModelGLCompute, "plain_main");
    EXPECT_TRUE(plain.valid_spirv);
    EXPECT_TRUE(plain.entry_found);
    EXPECT_FALSE(plain.has_ray_query);
    EXPECT_TRUE(plain.has_group_non_uniform_ballot);
}

RDNA4_TEST(VkLayerZeroOverheadOffAndRtTelemetryLite) {
    ResetLayerStateForTests();
    g_vk_rt_mock = VkRtMockState{};

    // 1. Default diag=off: BOTH vkGetDeviceProcAddr and vkGetInstanceProcAddr must pass RT functions straight through!
    VkInstance inst0 = SetupMockVulkanInstance();
    VkDevice dev0 = SetupMockVulkanDevice(inst0);
    EXPECT_EQ(reinterpret_cast<void*>(vkGetDeviceProcAddr(dev0, "vkCmdTraceRaysKHR")),
              reinterpret_cast<void*>(&RtMockCmdTraceRaysKHR));
    EXPECT_EQ(
        reinterpret_cast<void*>(vkGetDeviceProcAddr(dev0, "vkCmdBuildAccelerationStructuresKHR")),
        reinterpret_cast<void*>(&RtMockCmdBuildASKHR));
    EXPECT_EQ(reinterpret_cast<void*>(vkGetInstanceProcAddr(inst0, "vkCmdTraceRaysKHR")),
              reinterpret_cast<void*>(&RtMockCmdTraceRaysKHR));
    reinterpret_cast<PFN_vkDestroyDevice>(vkGetDeviceProcAddr(dev0, "vkDestroyDevice"))(dev0, nullptr);
    reinterpret_cast<PFN_vkDestroyInstance>(vkGetInstanceProcAddr(inst0, "vkDestroyInstance"))(
        inst0, nullptr);

    // 2. Active REDRT_DIAG_MODE=lite: counts RT pipelines, AS TLAS/BLAS, TraceRays, RayQuery CS & unlocked Ballot CS.
    ResetLayerStateForTests();
    g_vk_rt_mock = VkRtMockState{};
    const std::string diag_dir = MakeTempPath("vk_diag_out");
    SetEnvOverrideForTests("REDRT_DIAG_MODE", "lite");
    SetEnvOverrideForTests("REDRT_DIAG_DIR", diag_dir);
    SetEnvOverrideForTests("REDRT_DIAG_TARGET", "TestVulkanRT.exe");

    ProcessSnapshot clean_snap;
    clean_snap.process_name = "TestVulkanRT.exe";
    clean_snap.process_path = "C:\\Games\\TestVulkanRT.exe";
    SetProcessSnapshotOverrideForTests(clean_snap);

    VkInstance inst = SetupMockVulkanInstance();
    VkDevice dev = SetupMockVulkanDevice(inst);

    auto pfn_create_sm =
        reinterpret_cast<PFN_vkCreateShaderModule>(vkGetDeviceProcAddr(dev, "vkCreateShaderModule"));
    auto pfn_create_cs = reinterpret_cast<PFN_vkCreateComputePipelines>(
        vkGetDeviceProcAddr(dev, "vkCreateComputePipelines"));
    auto pfn_create_rt = reinterpret_cast<PFN_vkCreateRayTracingPipelinesKHR>(
        vkGetDeviceProcAddr(dev, "vkCreateRayTracingPipelinesKHR"));
    auto pfn_build_as = reinterpret_cast<PFN_vkCmdBuildAccelerationStructuresKHR>(
        vkGetDeviceProcAddr(dev, "vkCmdBuildAccelerationStructuresKHR"));
    auto pfn_trace =
        reinterpret_cast<PFN_vkCmdTraceRaysKHR>(vkGetDeviceProcAddr(dev, "vkCmdTraceRaysKHR"));

    EXPECT_NE(reinterpret_cast<void*>(pfn_trace), reinterpret_cast<void*>(&RtMockCmdTraceRaysKHR));

    const auto spv = BuildDualEntryRayQueryComputeSpirv();
    VkShaderModuleCreateInfo smci{};
    smci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    smci.codeSize = spv.size() * sizeof(uint32_t);
    smci.pCode = spv.data();
    VkShaderModule sm = VK_NULL_HANDLE;
    EXPECT_EQ(pfn_create_sm(dev, &smci, nullptr, &sm), VK_SUCCESS);

    VkPipelineShaderStageRequiredSubgroupSizeCreateInfo req_sg32{};
    req_sg32.sType =
        VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO;
    req_sg32.requiredSubgroupSize = 32u;

    VkComputePipelineCreateInfo cpci[3]{};
    cpci[0].sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    cpci[0].stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cpci[0].stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cpci[0].stage.module = sm;
    cpci[0].stage.pName = "rq_main";
    cpci[1] = cpci[0];
    cpci[1].stage.pName = "plain_main";
    cpci[2] = cpci[0];
    cpci[2].stage.pName = "plain_main";
    cpci[2].stage.pNext = &req_sg32;  // Wave32-locked Ballot CS -> NOT counted as unlocked!
    VkPipeline cps[3]{};
    EXPECT_EQ(pfn_create_cs(dev, VK_NULL_HANDLE, 3, cpci, nullptr, cps), VK_SUCCESS);

    VkPipeline rtp = VK_NULL_HANDLE;
    VkRayTracingPipelineCreateInfoKHR rtci{};
    EXPECT_EQ(pfn_create_rt(dev, VK_NULL_HANDLE, VK_NULL_HANDLE, 1, &rtci, nullptr, &rtp),
              VK_SUCCESS);

    VkAccelerationStructureBuildGeometryInfoKHR as_infos[2]{};
    as_infos[0].type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    as_infos[1].type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    pfn_build_as(reinterpret_cast<VkCommandBuffer>(&g_rt_cmd), 2, as_infos, nullptr);

    VkStridedDeviceAddressRegionKHR sbt{};
    pfn_trace(reinterpret_cast<VkCommandBuffer>(&g_rt_cmd), &sbt, &sbt, &sbt, &sbt, 1920, 1080, 1);

    reinterpret_cast<PFN_vkDestroyDevice>(vkGetDeviceProcAddr(dev, "vkDestroyDevice"))(dev, nullptr);
    reinterpret_cast<PFN_vkDestroyInstance>(vkGetInstanceProcAddr(inst, "vkDestroyInstance"))(
        inst, nullptr);

    const std::string json_path = JoinPathPortable(
        diag_dir, "vk_rt_summary_testvulkanrt_" + std::to_string(GetCurrentPidPortable()) + ".json");
    const std::string summary = ReadWholeFile(json_path);
    EXPECT_TRUE(summary.find("\"api\": \"vulkan\"") != std::string::npos);
    EXPECT_TRUE(summary.find("\"adapter_vendor_id\": \"0x1002\"") != std::string::npos);
    EXPECT_TRUE(summary.find("\"as_builds_tlas\": 1") != std::string::npos);
    EXPECT_TRUE(summary.find("\"as_builds_blas\": 1") != std::string::npos);
    EXPECT_TRUE(summary.find("\"rt_pipelines_created\": 1") != std::string::npos);
    EXPECT_TRUE(summary.find("\"trace_rays_calls\": 1") != std::string::npos);
    EXPECT_TRUE(summary.find("\"rayquery_compute_pipelines\": 1") != std::string::npos);
    EXPECT_TRUE(summary.find("\"unlocked_ballot_compute_pipelines\": 1") != std::string::npos);
    EXPECT_TRUE(summary.find("\"verdict\": \"hw_rt_pipeline_and_rayquery\"") != std::string::npos);

    std::remove(json_path.c_str());

    // 3. REDRT_DISABLE=1 & mismatched REDRT_DIAG_TARGET keep pure passthrough + zero output
    ResetLayerStateForTests();
    SetEnvOverrideForTests("REDRT_DIAG_MODE", "lite");
    SetEnvOverrideForTests("REDRT_DIAG_DIR", diag_dir);
    SetEnvOverrideForTests("REDRT_DISABLE", "1");
    SetProcessSnapshotOverrideForTests(clean_snap);
    VkInstance dis_inst = SetupMockVulkanInstance();
    VkDevice dis_dev = SetupMockVulkanDevice(dis_inst);
    EXPECT_EQ(reinterpret_cast<void*>(vkGetDeviceProcAddr(dis_dev, "vkCmdTraceRaysKHR")),
              reinterpret_cast<void*>(&RtMockCmdTraceRaysKHR));
    reinterpret_cast<PFN_vkDestroyDevice>(vkGetDeviceProcAddr(dis_dev, "vkDestroyDevice"))(
        dis_dev, nullptr);
    reinterpret_cast<PFN_vkDestroyInstance>(vkGetInstanceProcAddr(dis_inst, "vkDestroyInstance"))(
        dis_inst, nullptr);
    EXPECT_TRUE(ReadWholeFile(json_path).empty());

    ResetLayerStateForTests();
    SetEnvOverrideForTests("REDRT_DIAG_MODE", "lite");
    SetEnvOverrideForTests("REDRT_DIAG_DIR", diag_dir);
    SetEnvOverrideForTests("REDRT_DIAG_TARGET", "OtherGame.exe");
    SetProcessSnapshotOverrideForTests(clean_snap);
    VkInstance tgt_inst = SetupMockVulkanInstance();
    VkDevice tgt_dev = SetupMockVulkanDevice(tgt_inst);
    EXPECT_EQ(reinterpret_cast<void*>(vkGetDeviceProcAddr(tgt_dev, "vkCmdTraceRaysKHR")),
              reinterpret_cast<void*>(&RtMockCmdTraceRaysKHR));
    reinterpret_cast<PFN_vkDestroyDevice>(vkGetDeviceProcAddr(tgt_dev, "vkDestroyDevice"))(
        tgt_dev, nullptr);
    reinterpret_cast<PFN_vkDestroyInstance>(vkGetInstanceProcAddr(tgt_inst, "vkDestroyInstance"))(
        tgt_inst, nullptr);
    EXPECT_TRUE(ReadWholeFile(json_path).empty());

#if defined(_WIN32)
    RemoveDirectoryA(diag_dir.c_str());
#else
    rmdir(diag_dir.c_str());
#endif
    ResetLayerStateForTests();
}
