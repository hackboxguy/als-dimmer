// Shared helpers: log capture, the two transports, transaction formatting.
#pragma once

#include <cstdio>
#include <iostream>
#include <memory>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

#include "als-dimmer/hub_client.hpp"
#include "fake_display.hpp"
#include "fake_hub.hpp"
#include "test.hpp"

// std::cout / std::cerr into a string while alive. text(): with the logger's timestamps removed
// and the hub client's own lines ([display_hub]) dropped, so both transports can be compared.
class Capture {
public:
    Capture() : old_out_(std::cout.rdbuf(out_.rdbuf())), old_err_(std::cerr.rdbuf(out_.rdbuf())) {}
    ~Capture() { release(); }
    void release() {
        if (old_out_) {
            std::cout.rdbuf(old_out_);
            std::cerr.rdbuf(old_err_);
            old_out_ = nullptr;
        }
    }
    std::string raw() const { return out_.str(); }
    std::string text() const {
        static const std::regex ts(R"(^\[\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\] )");
        std::istringstream in(out_.str());
        std::string line, out;
        while (std::getline(in, line)) {
            if (line.find("[display_hub]") != std::string::npos) continue;
            out += std::regex_replace(line, ts, "") + "\n";
        }
        return out;
    }

private:
    std::stringstream out_;
    std::streambuf* old_out_;
    std::streambuf* old_err_;
};

// One transaction as text: "1D W[00 00 00 0C] R4 -> 2". The direct path's write()/read()/I2C_RDWR
// and the hub's I2C_RDWR are the same bytes on the wire; `via` is left out (display-hub plan §5.2).
inline std::string txnText(const fake::Txn& t) {
    std::string s;
    char b[8];
    if (!t.msgs.empty()) {
        std::snprintf(b, sizeof b, "%02X", t.msgs[0].addr);
        s += b;
    }
    for (const auto& m : t.msgs) {
        if (m.read) {
            s += " R" + std::to_string(m.len);
        } else {
            s += " W[";
            for (size_t i = 0; i < m.data.size(); ++i) {
                std::snprintf(b, sizeof b, i ? " %02X" : "%02X", m.data[i]);
                s += b;
            }
            s += "]";
        }
    }
    return s + " -> " + std::to_string(t.ret);
}

inline std::vector<std::string> busLog() {
    std::vector<std::string> v;
    for (const auto& t : fake::Display::get().log()) v.push_back(txnText(t));
    return v;
}

inline std::string joined(const std::vector<std::string>& v) {
    std::string s;
    for (const auto& x : v) s += x + "\n";
    return s;
}

// The hub transport: a fake hub in device mode on its own socket, and a client for it.
struct HubSide {
    explicit HubSide(int timeout_ms = 1000) {
        static int n = 0;
        server.reset(new fake::Hub(t::tmpDir() + "/hub" + std::to_string(++n) + ".sock"));
        server->start();
        client.reset(new als_dimmer::HubClient(server->path(), timeout_ms, "test"));
    }
    std::unique_ptr<fake::Hub> server;
    std::unique_ptr<als_dimmer::HubClient> client;
};

// Run fn(hub) once direct (hub == nullptr) and once through the fake hub, each on a fresh rig
// display prepared by setup(); return {bus log, captured log text, fn's result string}.
struct Run {
    std::vector<std::string> bus;
    std::string log;
    std::string result;
};

template <typename Setup, typename Fn>
Run runOn(bool via_hub, Setup setup, Fn fn) {
    fake::rigDisplay();
    setup();
    std::unique_ptr<HubSide> hs;
    if (via_hub) hs.reset(new HubSide());
    Run r;
    {
        Capture cap;
        r.result = fn(hs ? hs->client.get() : nullptr);
        cap.release();
        r.log = cap.text();
    }
    r.bus = busLog();
    if (hs) hs->server->stop();
    return r;
}

// Both transports must do the same: the same bus transactions, the same log lines, the same result.
#define CHECK_SAME(direct, hub)                                                                    \
    do {                                                                                           \
        if ((direct).bus != (hub).bus)                                                             \
            t::fail(__FILE__, __LINE__, "bus differs:\n--- direct\n" + joined((direct).bus) +      \
                                            "--- hub\n" + joined((hub).bus));                      \
        if ((direct).log != (hub).log)                                                             \
            t::fail(__FILE__, __LINE__, "log differs:\n--- direct\n" + (direct).log + "--- hub\n" + \
                                            (hub).log);                                            \
        if ((direct).result != (hub).result)                                                       \
            t::fail(__FILE__, __LINE__, "result differs: " + (direct).result + " / " + (hub).result); \
    } while (0)
