#pragma once

#include <cstdio>
#include <functional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace rdna4_test {

struct TestCase {
    std::string name;
    std::function<void()> fn;
};

inline std::vector<TestCase>& Registry() {
    static std::vector<TestCase> cases;
    return cases;
}

struct Registrar {
    Registrar(const char* name, std::function<void()> fn) {
        Registry().push_back(TestCase{name, std::move(fn)});
    }
};

#define RDNA4_TEST(Name)                                            \
    static void TestFn_##Name();                                    \
    static ::rdna4_test::Registrar Reg_##Name(#Name, TestFn_##Name); \
    static void TestFn_##Name()

#define EXPECT_TRUE(cond)                                                     \
    do {                                                                      \
        if (!(cond)) {                                                        \
            std::ostringstream oss_;                                          \
            oss_ << __FILE__ << ":" << __LINE__ << " EXPECT_TRUE(" #cond ") failed"; \
            throw std::runtime_error(oss_.str());                             \
        }                                                                     \
    } while (0)

#define EXPECT_FALSE(cond) EXPECT_TRUE(!(cond))

#define EXPECT_EQ(a, b)                                                       \
    do {                                                                      \
        const auto lhs_ = (a);                                                \
        const auto rhs_ = (b);                                                \
        if (!(lhs_ == rhs_)) {                                                \
            std::ostringstream oss_;                                          \
            oss_ << __FILE__ << ":" << __LINE__ << " EXPECT_EQ(" #a ", " #b ") failed"; \
            throw std::runtime_error(oss_.str());                             \
        }                                                                     \
    } while (0)

#define EXPECT_NE(a, b)                                                       \
    do {                                                                      \
        const auto lhs_ = (a);                                                \
        const auto rhs_ = (b);                                                \
        if (lhs_ == rhs_) {                                                   \
            std::ostringstream oss_;                                          \
            oss_ << __FILE__ << ":" << __LINE__ << " EXPECT_NE(" #a ", " #b ") failed"; \
            throw std::runtime_error(oss_.str());                             \
        }                                                                     \
    } while (0)

}  // namespace rdna4_test
