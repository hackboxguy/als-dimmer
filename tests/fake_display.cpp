#include "fake_display.hpp"

#include <cerrno>

namespace fake {

Display& Display::get() {
    static Display d;
    return d;
}

void Display::reset() {
    std::lock_guard<std::recursive_mutex> lk(mu_);
    devs_.clear();
    log_.clear();
    fails_.clear();
    on_write_ = nullptr;
}

void Display::addDevice(uint16_t addr, Kind kind) {
    std::lock_guard<std::recursive_mutex> lk(mu_);
    devs_[addr].kind = kind;
}

void Display::setReg(uint16_t addr, int page, int reg, std::vector<uint8_t> bytes) {
    std::lock_guard<std::recursive_mutex> lk(mu_);
    Dev& d = devs_[addr];
    for (size_t i = 0; i < bytes.size(); ++i) d.mem[{page < 0 ? 0 : page, reg + static_cast<int>(i)}] = bytes[i];
}

std::vector<uint8_t> Display::getReg(uint16_t addr, int page, int reg, size_t n) {
    std::lock_guard<std::recursive_mutex> lk(mu_);
    std::vector<uint8_t> out(n, 0xFF);
    Dev& d = devs_[addr];
    for (size_t i = 0; i < n; ++i) {
        auto it = d.mem.find({page < 0 ? 0 : page, reg + static_cast<int>(i)});
        if (it != d.mem.end()) out[i] = it->second;
    }
    return out;
}

void Display::setAbsent(uint16_t addr, bool absent, int err) {
    std::lock_guard<std::recursive_mutex> lk(mu_);
    devs_[addr].absent = absent;
    devs_[addr].err = err;
}

void Display::failAt(int after, int err) {
    std::lock_guard<std::recursive_mutex> lk(mu_);
    fails_.push_back({after, err});
}

void Display::setReadOnly(uint16_t addr, int page, int reg) {
    std::lock_guard<std::recursive_mutex> lk(mu_);
    devs_[addr].readonly[{page < 0 ? 0 : page, reg}] = true;
}

void Display::onWrite(std::function<void(uint16_t, int, int, const std::vector<uint8_t>&)> f) {
    std::lock_guard<std::recursive_mutex> lk(mu_);
    on_write_ = std::move(f);
}

int Display::transfer(std::vector<Msg>& msgs, const char* via) {
    std::lock_guard<std::recursive_mutex> lk(mu_);
    int r = static_cast<int>(msgs.size());
    // Injected failures count down per transfer.
    int inject = 0;
    for (auto it = fails_.begin(); it != fails_.end();) {
        if (it->first == 0) {
            inject = it->second;
            it = fails_.erase(it);
        } else {
            --it->first;
            ++it;
        }
    }
    std::vector<std::function<void()>> after;
    if (inject) {
        r = -inject;
    } else if (msgs.empty()) {
        r = -EINVAL;
    } else {
        auto dv = devs_.find(msgs[0].addr);
        if (dv == devs_.end()) {
            r = -ENXIO;
        } else if (dv->second.absent) {
            r = -dv->second.err;
        } else {
            Dev& d = dv->second;
            for (auto& m : msgs) {
                if (!m.read) {
                    const auto& b = m.data;
                    size_t p = 0;
                    if (d.kind == Kind::Legacy4) {
                        if (b.size() < 4) { r = -EIO; break; }
                        d.page = 0;
                        d.reg = b[3];
                        p = 4;
                    } else if (d.kind == Kind::Paged) {
                        if (b.empty()) { r = -EIO; break; }
                        if (b.size() == 1) { d.page = 0; d.reg = b[0]; p = 1; }
                        else { d.page = b[0]; d.reg = b[1]; p = 2; }
                    } else {
                        if (b.size() < 2) { r = -EIO; break; }
                        d.page = 0;
                        d.reg = (b[0] << 8) | b[1];
                        p = 2;
                    }
                    if (p < b.size()) {
                        std::vector<uint8_t> data(b.begin() + static_cast<long>(p), b.end());
                        for (size_t i = 0; i < data.size(); ++i) {
                            const std::pair<int, int> k{d.page, d.reg + static_cast<int>(i)};
                            if (!d.readonly.count(k)) d.mem[k] = data[i];
                        }
                        if (on_write_) {
                            auto f = on_write_;
                            const uint16_t a = m.addr;
                            const int pg = d.page, rg = d.reg;
                            after.push_back([f, a, pg, rg, data] { f(a, pg, rg, data); });
                        }
                    }
                } else {
                    m.data.assign(m.len, 0xFF);
                    for (uint16_t i = 0; i < m.len; ++i) {
                        auto it = d.mem.find({d.page, d.reg + i});
                        if (it != d.mem.end()) m.data[i] = it->second;
                    }
                }
            }
        }
    }
    Txn t;
    t.msgs = msgs;
    t.ret = r;
    t.via = via;
    if (r < 0)
        for (auto& m : t.msgs)
            if (m.read) m.data.clear();
    log_.push_back(t);
    for (auto& f : after) f();
    return r;
}

std::vector<Txn> Display::log() {
    std::lock_guard<std::recursive_mutex> lk(mu_);
    return log_;
}

void Display::clearLog() {
    std::lock_guard<std::recursive_mutex> lk(mu_);
    log_.clear();
}

void rigDisplay() {
    Display& d = Display::get();
    d.reset();
    d.addDevice(0x1D, Kind::Legacy4);
    d.addDevice(0x1E, Kind::Paged);
    d.addDevice(0x66, Kind::Reg16);
    d.setReg(0x1D, -1, 0x0C, {0, 0, 0, 55});
    d.setReg(0x1D, -1, 0x34, {0});
    d.setReg(0x1E, 0, 0x00, {0x11, 0x16, 0x00, 0x8B});
    d.setReg(0x1E, 0, 0x10, {0x00, 0x01, 0x01, 0x23});
    d.setReg(0x1E, 0, 0x1A, {0x5A});
    d.setReg(0x1E, 0, 0x31, {16});
    d.setReg(0x1E, 0, 0x33, {64});
    d.setReg(0x1E, 0, 0x34, {0});
    d.setReg(0x1E, 0, 0x43, {128});
    d.setReg(0x1E, 0, 0x46, {0x00, 0x55, 39});
    d.setReg(0x1E, 0, 0x49, {64});
    d.setReg(0x1E, 0, 0x4A, {16});
    d.setReg(0x1E, 3, 0xE0, {0x57, 0xA1, 0x01, 0x13, 0x0C, 0x00});
    d.setReg(0x66, -1, 0x0202, {0, 1});
    d.setReg(0x66, -1, 0x1002, {0x01, 0x4C});
}

}  // namespace fake
