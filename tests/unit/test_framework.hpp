#pragma once

#include <cstdlib>
#include <iostream>
#include <string>

namespace anypsp_test {

inline int g_failures = 0;
inline int g_checks = 0;

inline void expect(bool cond, const char* expr, const char* file, int line) {
    ++g_checks;
    if (!cond) {
        ++g_failures;
        std::cerr << "[FAIL] " << file << ":" << line << ": " << expr << "\n";
    }
}

} // namespace anypsp_test

#define EXPECT_TRUE(expr) ::anypsp_test::expect(static_cast<bool>(expr), #expr, __FILE__, __LINE__)
#define EXPECT_EQ(a, b) ::anypsp_test::expect((a) == (b), #a " == " #b, __FILE__, __LINE__)
