#include "common/dxil_scanner.h"
#include "common/spirv_scanner.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    rdna4::ScanDxbcShaderFeatures(data, size);
    std::vector<uint32_t> words(size / sizeof(uint32_t));
    if (!words.empty()) {
        std::memcpy(words.data(), data, words.size() * sizeof(uint32_t));
        constexpr uint32_t compute = 5;
        for (const auto& name : rdna4::ListSpirvEntryPoints(words.data(), words.size(), compute)) {
            rdna4::ScanSpirvEntryPoint(words.data(), words.size(), compute, name.c_str());
        }
    }
    return 0;
}
