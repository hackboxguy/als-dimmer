#include "fake_hub.hpp"

#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>

#include "fake_display.hpp"

namespace fake {

namespace {

json okReply(const json& id, const json& data) { return json{{"v", 1}, {"id", id}, {"ok", true}, {"data", data}}; }
json errReply(const json& id, const json& error) { return json{{"v", 1}, {"id", id}, {"ok", false}, {"error", error}}; }

uint16_t addrOf(const std::string& slave) { return slave == "new" ? 0x1E : 0x1D; }

std::vector<uint8_t> ptr(const std::string& slave, int page, int reg) {
    if (slave == "new") return {static_cast<uint8_t>(page), static_cast<uint8_t>(reg)};
    return {0, 0, 0, static_cast<uint8_t>(reg)};
}

json ioErr(const json& id, int err, const char* dev, const char* stage = nullptr) {
    json e{{"code", "io_error"}, {"errno", err}, {"device", dev}, {"message", std::strerror(err)}};
    if (stage) e["stage"] = stage;
    return errReply(id, e);
}

}  // namespace

Hub::Hub(std::string path) : path_(std::move(path)), handler_(&Hub::device) {}
Hub::Hub(std::string path, Handler h) : path_(std::move(path)), handler_(std::move(h)) {}
Hub::~Hub() { stop(); }

Action Hub::device(const json& req) {
    Action a;
    const json id = req.value("id", json());
    const std::string cmd = req.value("cmd", std::string());
    const json p = req.value("params", json::object());
    Display& d = Display::get();
    if (cmd == "hub.get_capabilities") return a;   // the server answers Hub::capabilities
    if (cmd == "fpga.read" || cmd == "fpga.write") {
        const std::string slave = p.value("slave", std::string("legacy"));
        const char* dev = slave == "new" ? "fpga_new" : "fpga_legacy";
        const int page = p.value("page", 0), reg = p.value("reg", 0);
        std::vector<Msg> m;
        if (cmd == "fpga.write") {
            Msg w;
            w.addr = addrOf(slave);
            w.data = ptr(slave, page, reg);
            for (const auto& b : p["data"]) w.data.push_back(static_cast<uint8_t>(b.get<int>()));
            m.push_back(w);
            const int r = d.transfer(m, "hub");
            a.reply = r < 0 ? ioErr(id, -r, dev) : okReply(id, json::object());
            return a;
        }
        const int len = p.value("len", 1);
        if (p.value("split", false)) {   // two transfers of one message each
            std::vector<Msg> w(1);
            w[0].addr = addrOf(slave);
            w[0].data = ptr(slave, page, reg);
            int r = d.transfer(w, "hub");
            if (r < 0) {
                a.reply = ioErr(id, -r, dev, "pointer");
                return a;
            }
            std::vector<Msg> q(1);
            q[0].addr = addrOf(slave);
            q[0].read = true;
            q[0].len = static_cast<uint16_t>(len);
            r = d.transfer(q, "hub");
            a.reply = r < 0 ? ioErr(id, -r, dev, "read") : okReply(id, json{{"data", q[0].data}});
            return a;
        }
        Msg w, rd;
        w.addr = rd.addr = addrOf(slave);
        w.data = ptr(slave, page, reg);
        rd.read = true;
        rd.len = static_cast<uint16_t>(len);
        m = {w, rd};
        const int r = d.transfer(m, "hub");
        a.reply = r < 0 ? ioErr(id, -r, dev) : okReply(id, json{{"data", m[1].data}});
        return a;
    }
    if (cmd == "ioc.read" || cmd == "ioc.write") {
        const int reg = p.value("reg", 0);
        Msg w;
        w.addr = 0x66;
        w.data = {static_cast<uint8_t>(reg >> 8), static_cast<uint8_t>(reg & 0xFF)};
        std::vector<Msg> m;
        if (cmd == "ioc.write") {
            for (const auto& b : p["data"]) w.data.push_back(static_cast<uint8_t>(b.get<int>()));
            m = {w};
            const int r = d.transfer(m, "hub");
            a.reply = r < 0 ? ioErr(id, -r, "ioc") : okReply(id, json::object());
            return a;
        }
        Msg rd;
        rd.addr = 0x66;
        rd.read = true;
        rd.len = static_cast<uint16_t>(p.value("len", 1));
        m = {w, rd};
        const int r = d.transfer(m, "hub");
        a.reply = r < 0 ? ioErr(id, -r, "ioc") : okReply(id, json{{"data", m[1].data}});
        return a;
    }
    a.reply = errReply(id, json{{"code", "unknown_command"}, {"message", "fake hub: " + cmd}});
    return a;
}

void Hub::start() {
    unlink(path_.c_str());
    listen_fd_ = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_un a;
    std::memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    std::strcpy(a.sun_path, path_.c_str());
    if (bind(listen_fd_, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || listen(listen_fd_, 8) != 0) {
        throw std::runtime_error("fake hub: cannot listen on " + path_ + ": " + std::strerror(errno));
    }
    stop_ = false;
    th_ = std::thread([this] { acceptLoop(); });
}

void Hub::stop() {
    if (listen_fd_ < 0) return;
    stop_ = true;
    shutdown(listen_fd_, SHUT_RDWR);
    if (th_.joinable()) th_.join();
    close(listen_fd_);
    listen_fd_ = -1;
    closeAll();
    for (auto& w : workers_)
        if (w.joinable()) w.join();
    workers_.clear();
    unlink(path_.c_str());
}

void Hub::closeAll() {
    std::lock_guard<std::mutex> lk(mu_);
    for (int fd : open_fds_) shutdown(fd, SHUT_RDWR);
}

std::vector<json> Hub::requests() {
    std::lock_guard<std::mutex> lk(mu_);
    return requests_;
}

void Hub::acceptLoop() {
    while (!stop_) {
        struct pollfd p = {listen_fd_, POLLIN, 0};
        if (poll(&p, 1, 50) <= 0) continue;
        const int fd = accept4(listen_fd_, nullptr, nullptr, SOCK_CLOEXEC);
        if (fd < 0) continue;
        ++connections_;
        std::lock_guard<std::mutex> lk(mu_);
        open_fds_.push_back(fd);
        workers_.emplace_back([this, fd] { serve(fd); });
    }
}

void Hub::serve(int fd) {
    std::string buf;
    auto sendLine = [fd](const json& j) {
        const std::string s = j.dump() + "\n";
        send(fd, s.data(), s.size(), MSG_NOSIGNAL);
    };
    for (;;) {
        char b[4096];
        const ssize_t r = recv(fd, b, sizeof b, 0);
        if (r <= 0) break;
        buf.append(b, static_cast<size_t>(r));
        size_t nl;
        bool closed = false;
        while ((nl = buf.find('\n')) != std::string::npos) {
            const std::string line = buf.substr(0, nl);
            buf.erase(0, nl + 1);
            json req = json::parse(line, nullptr, false);
            {
                std::lock_guard<std::mutex> lk(mu_);
                requests_.push_back(req);
            }
            // A handler that returns no reply for hub.get_capabilities gets Hub::capabilities
            // answered (every client connection starts with it).
            Action a = handler_(req);
            if (req.value("cmd", std::string()) == "hub.get_capabilities" && a.reply.is_null() && !a.close_after)
                a.reply = okReply(req["id"], capabilities);
            if (a.delay_ms) std::this_thread::sleep_for(std::chrono::milliseconds(a.delay_ms));
            for (const auto& j : a.before) sendLine(j);
            if (!a.reply.is_null()) sendLine(a.reply);
            if (a.close_after) {
                closed = true;
                break;
            }
        }
        if (closed) break;
    }
    {
        std::lock_guard<std::mutex> lk(mu_);
        open_fds_.erase(std::remove(open_fds_.begin(), open_fds_.end(), fd), open_fds_.end());
    }
    close(fd);
}

}  // namespace fake
