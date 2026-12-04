#include "test_framework.h"

#include "common/shader_module_table.h"

#include <atomic>
#include <thread>
#include <vector>

using namespace rdna4;

namespace {

VkDevice FakeDevice(uintptr_t v) { return reinterpret_cast<VkDevice>(v); }
VkShaderModule FakeModule(uintptr_t v) { return reinterpret_cast<VkShaderModule>(v); }
VkPipeline FakePipeline(uintptr_t v) { return reinterpret_cast<VkPipeline>(v); }

ShaderModuleRecord MakeModRec(size_t sz, uint64_t h, const char* tag) {
    ShaderModuleRecord r;
    r.code_size_bytes = sz;
    r.code_hash_fnv1a64 = h;
    r.debug_tag = tag;
    return r;
}

PipelineRecord MakePipeRec(uint64_t mh, const char* ep) {
    PipelineRecord r;
    r.module_handle = mh;
    r.entry_point = ep;
    return r;
}

}  // namespace

RDNA4_TEST(ShaderModuleTable_RegistersOnlyOnVkSuccess) {
    ShaderModuleTable table;
    VkDevice dev = FakeDevice(0x1000);
    VkShaderModule mod = FakeModule(0x2000);

    EXPECT_FALSE(table.RegisterModuleOnResult(
        VK_ERROR_OUT_OF_HOST_MEMORY, dev, mod, MakeModRec(128, 0xAAAULL, "fail")));
    EXPECT_EQ(table.ModuleCount(), size_t{0});
    EXPECT_FALSE(table.FindModule(dev, mod).has_value());

    EXPECT_FALSE(table.RegisterModuleOnResult(
        VK_SUCCESS, dev, VK_NULL_HANDLE, MakeModRec(128, 0xAAAULL, "null_mod")));
    EXPECT_EQ(table.ModuleCount(), size_t{0});

    EXPECT_TRUE(table.RegisterModuleOnResult(
        VK_SUCCESS, dev, mod, MakeModRec(256, 0xBBBULL, "ok")));
    EXPECT_EQ(table.ModuleCount(), size_t{1});
    auto found = table.FindModule(dev, mod);
    EXPECT_TRUE(found.has_value());
    EXPECT_EQ(found->code_size_bytes, size_t{256});
    EXPECT_EQ(found->code_hash_fnv1a64, 0xBBBULL);
}

RDNA4_TEST(ShaderModuleTable_CrossDeviceHandleReuseAndDestroyLifecycle) {
    ShaderModuleTable table;
    VkDevice devA = FakeDevice(0xA000);
    VkDevice devB = FakeDevice(0xB000);
    // Identical raw VkShaderModule handle value on two distinct VkDevices!
    VkShaderModule reused_handle = FakeModule(0x4242);

    EXPECT_TRUE(table.RegisterModuleOnResult(
        VK_SUCCESS, devA, reused_handle, MakeModRec(100, 0x111ULL, "devA")));
    EXPECT_TRUE(table.RegisterModuleOnResult(
        VK_SUCCESS, devB, reused_handle, MakeModRec(200, 0x222ULL, "devB")));
    EXPECT_EQ(table.ModuleCount(), size_t{2});

    EXPECT_EQ(table.FindModule(devA, reused_handle)->debug_tag, std::string("devA"));
    EXPECT_EQ(table.FindModule(devB, reused_handle)->debug_tag, std::string("devB"));

    // Destroy devA -> devA entry cleared, devB entry untouched.
    const size_t removed = table.RemoveDevice(devA);
    EXPECT_EQ(removed, size_t{1});
    EXPECT_FALSE(table.FindModule(devA, reused_handle).has_value());
    EXPECT_TRUE(table.FindModule(devB, reused_handle).has_value());
    EXPECT_EQ(table.FindModule(devB, reused_handle)->debug_tag, std::string("devB"));

    // Same-device destroy + handle reuse with new shader content.
    EXPECT_TRUE(table.RemoveModule(devB, reused_handle));
    EXPECT_FALSE(table.FindModule(devB, reused_handle).has_value());
    EXPECT_TRUE(table.RegisterModuleOnResult(
        VK_SUCCESS, devB, reused_handle, MakeModRec(300, 0x333ULL, "devB_v2")));
    EXPECT_EQ(table.FindModule(devB, reused_handle)->code_hash_fnv1a64, 0x333ULL);
}

RDNA4_TEST(ShaderModuleTable_BatchComputePipelinesPartialSuccess) {
    ShaderModuleTable table;
    VkDevice dev = FakeDevice(0xC000);

    // Simulate a batch of 3 pipelines where index 1 failed and returned VK_NULL_HANDLE.
    VkPipeline outputs[3] = {FakePipeline(0x5001), VK_NULL_HANDLE, FakePipeline(0x5003)};
    std::vector<PipelineRecord> recs = {
        MakePipeRec(0x101, "entry_0"),
        MakePipeRec(0x102, "entry_1_failed"),
        MakePipeRec(0x103, "entry_2"),
    };

    const size_t recorded = table.RecordComputePipelinesBatch(dev, 3, outputs, recs);
    EXPECT_EQ(recorded, size_t{2});
    EXPECT_EQ(table.PipelineCount(), size_t{2});

    EXPECT_TRUE(table.FindPipeline(dev, outputs[0]).has_value());
    EXPECT_EQ(table.FindPipeline(dev, outputs[0])->entry_point, std::string("entry_0"));
    EXPECT_FALSE(table.FindPipeline(dev, VK_NULL_HANDLE).has_value());
    EXPECT_TRUE(table.FindPipeline(dev, outputs[2]).has_value());
    EXPECT_EQ(table.FindPipeline(dev, outputs[2])->entry_point, std::string("entry_2"));

    // Destroying device clears remaining pipelines too.
    EXPECT_EQ(table.RemoveDevice(dev), size_t{2});
    EXPECT_EQ(table.PipelineCount(), size_t{0});
}

RDNA4_TEST(ShaderModuleTable_ConcurrentAccessThreadSafety) {
    ShaderModuleTable table;
    constexpr int kWorkers = 4;
    constexpr int kIterations = 200;

    std::vector<std::thread> threads;
    threads.reserve(kWorkers * 2);

    for (int t = 0; t < kWorkers; ++t) {
        threads.emplace_back([&table, t]() {
            VkDevice dev = FakeDevice(static_cast<uintptr_t>(0x10000 + t * 0x100));
            for (int i = 1; i <= kIterations; ++i) {
                VkShaderModule mod = FakeModule(static_cast<uintptr_t>(i));
                table.RegisterModuleOnResult(
                    VK_SUCCESS, dev, mod,
                    MakeModRec(static_cast<size_t>(i * 4), static_cast<uint64_t>(i), "mt"));
                (void)table.FindModule(dev, mod);
                if (i % 3 == 0) {
                    table.RemoveModule(dev, mod);
                }
            }
            table.RemoveDevice(dev);
        });
        threads.emplace_back([&table, t]() {
            VkDevice dev = FakeDevice(static_cast<uintptr_t>(0x10000 + t * 0x100));
            for (int i = 1; i <= kIterations; ++i) {
                (void)table.FindModule(dev, FakeModule(static_cast<uintptr_t>(i)));
                (void)table.ModuleCount();
            }
        });
    }

    for (auto& th : threads) {
        th.join();
    }

    EXPECT_EQ(table.ModuleCount(), size_t{0});
}
