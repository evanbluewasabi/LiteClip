#pragma once
// Minimal self-registering test framework (no third-party dependencies).

#include <cstdio>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace lctest {

struct Case {
    const char* name;
    void (*fn)();
};
std::vector<Case>& Registry();
void Fail(const char* file, int line, const std::string& what);
int CurrentFailures();

struct Registrar {
    Registrar(const char* name, void (*fn)()) { Registry().push_back({name, fn}); }
};

template <class T>
std::string Show(const T& v) {
    if constexpr (std::is_same_v<T, std::wstring>) {
        std::string s;
        for (wchar_t c : v) s.push_back(c < 128 ? static_cast<char>(c) : '?');
        return "\"" + s + "\"";
    } else if constexpr (std::is_same_v<T, std::string>) {
        return "\"" + v + "\"";
    } else if constexpr (std::is_enum_v<T>) {
        return std::to_string(static_cast<long long>(v));
    } else if constexpr (std::is_arithmetic_v<T>) {
        std::ostringstream o;
        o << +v;
        return o.str();
    } else {
        return "<value>";
    }
}

}  // namespace lctest

#define LC_CAT2(a, b) a##b
#define LC_CAT(a, b) LC_CAT2(a, b)
#define TEST(name)                                                              \
    static void LC_CAT(test_, name)();                                          \
    static lctest::Registrar LC_CAT(reg_, name)(#name, &LC_CAT(test_, name));   \
    static void LC_CAT(test_, name)()

#define CHECK(expr)                                                             \
    do {                                                                        \
        if (!(expr)) lctest::Fail(__FILE__, __LINE__, "CHECK(" #expr ")");       \
    } while (0)

#define CHECK_EQ(a, b)                                                                                  \
    do {                                                                                                \
        const auto& lc_a = (a);                                                                         \
        const auto& lc_b = (b);                                                                         \
        if (!(lc_a == lc_b))                                                                            \
            lctest::Fail(__FILE__, __LINE__,                                                            \
                         "CHECK_EQ(" #a ", " #b "): " + lctest::Show(lc_a) + " != " + lctest::Show(lc_b)); \
    } while (0)

#define REQUIRE(expr)                                                           \
    do {                                                                        \
        if (!(expr)) {                                                          \
            lctest::Fail(__FILE__, __LINE__, "REQUIRE(" #expr ")");              \
            return;                                                             \
        }                                                                       \
    } while (0)
