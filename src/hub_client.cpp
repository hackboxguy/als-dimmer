#include "als-dimmer/hub_client.hpp"
#include "als-dimmer/logger.hpp"
#include "json.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <thread>

#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

using json = nlohmann::json;

namespace als_dimmer {

namespace {

const char* devName(HubClient::Device d) {
    switch (d) {
        case HubClient::Device::FpgaLegacy: return "fpga_legacy";
        case HubClient::Device::FpgaNew: return "fpga_new";
        case HubClient::Device::Ioc: return "ioc";
    }
    return "?";
}

std::string hex2(int v) {
    char b[8];
    std::snprintf(b, sizeof b, "0x%02X", v & 0xFF);
    return b;
}

}  // namespace

HubClient::HubClient(std::string socket_path, int timeout_ms, std::string name, int reply_grace_ms)
    : path_(std::move(socket_path)), timeout_ms_(timeout_ms), grace_ms_(reply_grace_ms), name_(std::move(name)) {}

HubClient::~HubClient() {
    if (fd_ >= 0) close(fd_);
}

void HubClient::expect(Device dev, const std::string& who, const std::string& bus_path, int addr) {
    expect_.push_back(Expectation{dev, who, bus_path, addr});
}

bool HubClient::waitForHub(int wait_ms) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms);
    for (;;) {
        if (fd_ >= 0 || connectOnce(true)) return true;
        if (std::chrono::steady_clock::now() >= end) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}

// Connect, then read hub.get_capabilities for the device-map check. quiet: no log line when the
// hub does not answer (the start-up wait polls).
bool HubClient::connectOnce(bool quiet) {
    struct sockaddr_un a;
    std::memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    if (path_.size() >= sizeof a.sun_path) return false;
    std::strcpy(a.sun_path, path_.c_str());
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    if (connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
        const int e = errno;
        close(fd);
        if (!quiet && !ever_connected_ && !unreachable_logged_) {
            unreachable_logged_ = true;
            LOG_ERROR("display_hub", "[" << name_ << "] cannot connect to " << path_ << ": "
                      << std::strerror(e) << "; device calls fail until it answers");
        }
        return false;
    }
    fd_ = fd;
    rbuf_.clear();
    const int64_t id = next_id_++;
    const std::string line = json{{"v", 1}, {"id", id}, {"cmd", "hub.get_capabilities"},
                                  {"deadline_ms", timeout_ms_}}.dump() + "\n";
    std::string rep;
    if (!exchange(line, id, rep) || !checkMap(rep)) {
        if (fd_ >= 0) {
            close(fd_);
            fd_ = -1;
        }
        return false;
    }
    if (!ever_connected_) {
        LOG_INFO("display_hub", "[" << name_ << "] connected to " << path_);
    } else if (lost_logged_) {
        LOG_INFO("display_hub", "[" << name_ << "] connection to " << path_ << " is back");
    }
    ever_connected_ = true;
    lost_logged_ = false;
    return true;
}

// The device map of hub.get_capabilities against the expectations (plan §7.1).
bool HubClient::checkMap(const std::string& caps_line) {
    json r;
    try {
        r = json::parse(caps_line);
    } catch (const json::exception&) {
        return false;
    }
    if (!r.value("ok", false) || !r.contains("data") || !r["data"].contains("devices")) return false;
    const json& devs = r["data"]["devices"];
    blocked_.clear();
    for (const auto& e : expect_) {
        const char* dn = devName(e.dev);
        std::string have_bus = "(none)";
        int have_addr = -1;
        if (devs.contains(dn) && devs[dn].is_object()) {
            have_bus = devs[dn].value("bus_path", std::string("(none)"));
            have_addr = devs[dn].value("addr", -1);
        }
        if (have_bus == e.bus_path && have_addr == e.addr) continue;
        blocked_.insert(static_cast<int>(e.dev));
        const std::string msg = e.who + " expects " + dn + " at " + e.bus_path + " " + hex2(e.addr) +
                                ", the hub has " + have_bus + " " + (have_addr < 0 ? "-" : hex2(have_addr)) +
                                ": every call to " + dn + " fails";
        if (logged_.insert(msg).second) LOG_ERROR("display_hub", "device map mismatch: " << msg);
    }
    return true;
}

bool HubClient::ensureConnected() {
    if (fd_ >= 0) return true;
    return connectOnce(false);
}

void HubClient::lose(const std::string& why) {
    if (fd_ >= 0) {
        close(fd_);
        fd_ = -1;
    }
    rbuf_.clear();
    if (!lost_logged_) {
        lost_logged_ = true;
        LOG_WARN("display_hub", "[" << name_ << "] connection to " << path_ << " lost (" << why
                 << "); device calls fail until it is back");
    }
}

// Send one request line and wait for the reply with this id. Events and replies with another id
// (late replies to calls that timed out) are discarded. A timeout keeps the connection (the late
// reply is discarded when it comes); EOF or a write error drops it.
//
// The wait is timeout_ms + reply_grace_ms, while the request carries deadline_ms = timeout_ms
// (display-hub plan §7.1, decision of stage 6): the hub runs a request only if it can start it
// before its deadline, and a started transaction always runs to completion, so its real result
// arrives at most one adapter timeout after the deadline (reply_grace_ms, default 1000 ms, the
// adapter's own timeout). Waiting that long means the client reports the errno the direct code
// would have seen, and never reports a write the hub completed as failed. A request the hub could
// not start in time is answered `timeout` (EIO here) by the hub itself.
bool HubClient::exchange(const std::string& line, int64_t id, std::string& reply_line) {
    size_t off = 0;
    while (off < line.size()) {
        const ssize_t w = send(fd_, line.data() + off, line.size() - off, MSG_NOSIGNAL);
        if (w < 0) {
            if (errno == EINTR) continue;
            lose(std::string("send: ") + std::strerror(errno));
            return false;
        }
        off += static_cast<size_t>(w);
    }
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms_ + grace_ms_);
    for (;;) {
        size_t nl;
        while ((nl = rbuf_.find('\n')) != std::string::npos) {
            std::string l = rbuf_.substr(0, nl);
            rbuf_.erase(0, nl + 1);
            json j;
            try {
                j = json::parse(l);
            } catch (const json::exception&) {
                continue;
            }
            if (j.contains("event")) continue;                       // not subscribed; ignore
            if (!j.contains("id") || !j["id"].is_number_integer() || j["id"].get<int64_t>() != id) continue;
            reply_line = l;
            if (timeout_logged_) {
                timeout_logged_ = false;
                LOG_INFO("display_hub", "[" << name_ << "] the hub answers again");
            }
            return true;
        }
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - std::chrono::steady_clock::now()).count();
        if (left <= 0) {                                             // timeout: keep the connection
            if (!timeout_logged_) {
                timeout_logged_ = true;
                LOG_WARN("display_hub", "[" << name_ << "] no reply within " << (timeout_ms_ + grace_ms_)
                         << " ms (deadline " << timeout_ms_ << " ms + grace " << grace_ms_
                         << " ms); the call fails (EIO), a late reply is discarded");
            }
            return false;
        }
        struct pollfd p = {fd_, POLLIN, 0};
        const int n = poll(&p, 1, static_cast<int>(left));
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) continue;   // the deadline check above ends the wait
        char b[4096];
        const ssize_t r = recv(fd_, b, sizeof b, 0);
        if (r <= 0) {
            lose(r == 0 ? "the hub closed the connection" : std::string("recv: ") + std::strerror(errno));
            return false;
        }
        rbuf_.append(b, static_cast<size_t>(r));
    }
}

HubClient::Reply HubClient::call(const std::string& cmd, const std::string& params_json, Device dev) {
    Reply out;
    if (blocked_.count(static_cast<int>(dev))) {
        out.code = "map_mismatch";
        return out;
    }
    if (!ensureConnected()) return out;
    if (blocked_.count(static_cast<int>(dev))) {   // the map check of this connect
        out.code = "map_mismatch";
        return out;
    }
    const int64_t id = next_id_++;
    std::string line = "{\"v\":1,\"id\":" + std::to_string(id) + ",\"cmd\":\"" + cmd + "\",\"deadline_ms\":" +
                       std::to_string(timeout_ms_) + ",\"params\":" + params_json + "}\n";
    std::string rep;
    if (!exchange(line, id, rep)) return out;
    json r;
    try {
        r = json::parse(rep);
    } catch (const json::exception&) {
        return out;
    }
    if (r.value("ok", false)) {
        out.ok = true;
        if (r.contains("data") && r["data"].contains("data") && r["data"]["data"].is_array())
            for (const auto& b : r["data"]["data"]) out.data.push_back(static_cast<uint8_t>(b.get<int>()));
        return out;
    }
    if (r.contains("error") && r["error"].is_object()) {
        const json& e = r["error"];
        out.code = e.value("code", std::string("internal"));
        if (out.code == "io_error") out.err = e.value("errno", 0);
        if (e.contains("stage") && e["stage"].is_string()) out.stage = e["stage"].get<std::string>();
        if (out.code != "io_error" && out.code != "timeout" && out.code != "busy")
            LOG_DEBUG("display_hub", "[" << name_ << "] " << cmd << " " << params_json << ": " << out.code << " ("
                      << e.value("message", std::string()) << ")");
    }
    return out;
}

// errno for the caller (plan §7.1): io_error -> its errno, anything else -> EIO.
bool HubClient::finish(const Reply& r, uint8_t* buf, int len, std::string* stage) {
    if (r.ok) {
        if (buf) {
            if (static_cast<int>(r.data.size()) != len) {
                errno = EIO;
                return false;
            }
            std::memcpy(buf, r.data.data(), r.data.size());
        }
        return true;
    }
    if (stage) *stage = r.stage;
    errno = (r.code == "io_error" && r.err > 0) ? r.err : EIO;
    return false;
}

namespace {
std::string bytes(const uint8_t* d, int n) {
    std::string s = "[";
    for (int i = 0; i < n; ++i) s += (i ? "," : "") + std::to_string(d[i]);
    return s + "]";
}
}  // namespace

bool HubClient::fpgaRead(Slave slave, int page, int reg, uint8_t* buf, int len, bool split, std::string* stage) {
    std::string p = std::string("{\"slave\":\"") + (slave == Slave::New ? "new" : "legacy") + "\"";
    if (slave == Slave::New) p += ",\"page\":" + std::to_string(page);
    p += ",\"reg\":" + std::to_string(reg) + ",\"len\":" + std::to_string(len);
    if (split) p += ",\"split\":true";
    p += "}";
    const Reply r = call("fpga.read", p, slave == Slave::New ? Device::FpgaNew : Device::FpgaLegacy);
    return finish(r, buf, len, stage);
}

bool HubClient::fpgaWrite(Slave slave, int page, int reg, const uint8_t* data, int len) {
    std::string p = std::string("{\"slave\":\"") + (slave == Slave::New ? "new" : "legacy") + "\"";
    if (slave == Slave::New) p += ",\"page\":" + std::to_string(page);
    p += ",\"reg\":" + std::to_string(reg) + ",\"data\":" + bytes(data, len) + "}";
    const Reply r = call("fpga.write", p, slave == Slave::New ? Device::FpgaNew : Device::FpgaLegacy);
    return finish(r, nullptr, 0, nullptr);
}

bool HubClient::iocRead(int reg, uint8_t* buf, int len) {
    const std::string p = "{\"reg\":" + std::to_string(reg) + ",\"len\":" + std::to_string(len) + "}";
    return finish(call("ioc.read", p, Device::Ioc), buf, len, nullptr);
}

bool HubClient::iocWrite(int reg, const uint8_t* data, int len) {
    const std::string p = "{\"reg\":" + std::to_string(reg) + ",\"data\":" + bytes(data, len) + "}";
    return finish(call("ioc.write", p, Device::Ioc), nullptr, 0, nullptr);
}

}  // namespace als_dimmer
