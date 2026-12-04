#include "test_framework.h"

#include <cstdio>
#include <exception>

int main() {
    int passed = 0;
    int failed = 0;

    for (const auto& tc : rdna4_test::Registry()) {
        try {
            tc.fn();
            std::printf("[PASS] %s\n", tc.name.c_str());
            ++passed;
        } catch (const std::exception& ex) {
            std::printf("[FAIL] %s: %s\n", tc.name.c_str(), ex.what());
            ++failed;
        } catch (...) {
            std::printf("[FAIL] %s: unknown exception\n", tc.name.c_str());
            ++failed;
        }
    }

    std::printf("\nSummary: %d passed, %d failed, %zu total\n",
                passed, failed, rdna4_test::Registry().size());
    return failed == 0 ? 0 : 1;
}
