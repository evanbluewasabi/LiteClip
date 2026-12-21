// Unit test runner: runs every registered case, prints failures and a machine-readable summary.
#include "Test.h"

#include <windows.h>

#include <cstring>

namespace lctest {

std::vector<Case>& Registry() {
    static std::vector<Case> r;
    return r;
}

static int g_failures = 0;
static int g_caseFailures = 0;

void Fail(const char* file, int line, const std::string& what) {
    ++g_failures;
    ++g_caseFailures;
    const char* base = std::strrchr(file, '\\');
    std::printf("    FAIL %s:%d %s\n", base ? base + 1 : file, line, what.c_str());
}

int CurrentFailures() { return g_caseFailures; }

}  // namespace lctest

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    bool verbose = false;
    const char* filter = nullptr;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "-v") == 0) verbose = true;
        else filter = argv[i];
    }
    int passed = 0, failed = 0;
    for (const auto& c : lctest::Registry()) {
        if (filter && std::strstr(c.name, filter) == nullptr) continue;
        lctest::g_caseFailures = 0;
        if (verbose) std::printf("  RUN %s\n", c.name);
        try {
            c.fn();
        } catch (const std::exception& e) {
            lctest::Fail(__FILE__, __LINE__, std::string("exception: ") + e.what());
        } catch (...) {
            lctest::Fail(__FILE__, __LINE__, "unknown exception");
        }
        if (lctest::g_caseFailures == 0) {
            ++passed;
        } else {
            ++failed;
            std::printf("  [FAILED] %s\n", c.name);
        }
    }
    std::printf("UNIT RESULT: %d passed, %d failed, %d total\n", passed, failed, passed + failed);
    return failed == 0 ? 0 : 1;
}
