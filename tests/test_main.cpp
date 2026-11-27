#include <signal.h>
#include <stdlib.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>

#include "als-dimmer/logger.hpp"
#include "test.hpp"

namespace t {

std::vector<Case>& registry() {
    static std::vector<Case> r;
    return r;
}

int g_failures = 0;

void fail(const char* file, int line, const std::string& msg) {
    ++g_failures;
    std::fprintf(stderr, "    %s:%d: %s\n", file, line, msg.c_str());
}

std::string tmpDir() {
    static std::string dir;
    if (dir.empty()) {
        char tmpl[] = "/tmp/als-dh-XXXXXX";   // short: unix socket paths are limited to 108 bytes
        if (!mkdtemp(tmpl)) {
            std::perror("mkdtemp");
            std::exit(2);
        }
        dir = tmpl;
    }
    return dir;
}

}  // namespace t

int main(int argc, char** argv) {
    signal(SIGPIPE, SIG_IGN);
    als_dimmer::Logger::getInstance().setLevel(als_dimmer::LogLevel::INFO);
    const char* filter = argc > 1 ? argv[1] : nullptr;
    int pass = 0, failed = 0;
    for (auto& c : t::registry()) {
        if (filter && !std::strstr(c.name, filter)) continue;
        const int before = t::g_failures;
        try {
            c.fn();
        } catch (const t::Fail&) {
        } catch (const std::exception& e) {
            t::fail("(exception)", 0, e.what());
        }
        if (t::g_failures != before) {
            ++failed;
            std::fprintf(stdout, "FAIL %s\n", c.name);
        } else {
            ++pass;
            std::fprintf(stdout, "ok   %s\n", c.name);
        }
        std::fflush(stdout);
    }
    std::fprintf(stdout, "\n%d passed, %d failed\n", pass, failed);
    return failed ? 1 : 0;
}
