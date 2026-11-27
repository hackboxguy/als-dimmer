// A minimal test harness (no dependency; the build image has no test framework).
//   TEST(name) { CHECK(cond); CHECK_EQ(a, b); REQUIRE(cond); }
#pragma once

#include <functional>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace t {

struct Case {
    const char* name;
    std::function<void()> fn;
};
std::vector<Case>& registry();
struct Reg {
    Reg(const char* n, std::function<void()> f) { registry().push_back({n, std::move(f)}); }
};
struct Fail {};
void fail(const char* file, int line, const std::string& msg);
std::string tmpDir();   // a fresh directory for this process (short path: unix sockets)

template <typename A, typename B>
std::string show(const A& a, const B& b) {
    std::ostringstream os;
    os << a << " != " << b;
    return os.str();
}

}  // namespace t

#define T_CAT2(a, b) a##b
#define T_CAT(a, b) T_CAT2(a, b)
#define TEST(name)                                              \
    static void T_CAT(test_, name)();                           \
    static t::Reg T_CAT(reg_, name)(#name, T_CAT(test_, name)); \
    static void T_CAT(test_, name)()
#define CHECK(c) \
    do { if (!(c)) t::fail(__FILE__, __LINE__, "CHECK(" #c ")"); } while (0)
#define CHECK_EQ(a, b) \
    do { if (!((a) == (b))) t::fail(__FILE__, __LINE__, "CHECK_EQ(" #a ", " #b "): " + t::show((a), (b))); } while (0)
#define REQUIRE(c) \
    do { if (!(c)) { t::fail(__FILE__, __LINE__, "REQUIRE(" #c ")"); throw t::Fail{}; } } while (0)
