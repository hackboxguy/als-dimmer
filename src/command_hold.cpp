#include "als-dimmer/command_hold.hpp"

#include <unistd.h>

#include <cctype>
#include <cstdio>
#include <fstream>
#include <random>

namespace als_dimmer {

namespace {

std::string randomToken() {
    unsigned char b[12] = {0};
    std::ifstream f("/dev/urandom", std::ios::binary);
    if (!f.read(reinterpret_cast<char*>(b), sizeof b)) {
        std::random_device rd;
        for (auto& c : b) c = static_cast<unsigned char>(rd());
    }
    std::string s;
    char h[3];
    for (unsigned char c : b) {
        std::snprintf(h, sizeof h, "%02x", c);
        s += h;
    }
    return s;
}

}  // namespace

CommandHold::CommandHold(std::function<Clock::time_point()> now, std::function<std::string()> make_token)
    : now_(std::move(now)), make_token_(make_token ? std::move(make_token) : std::function<std::string()>(randomToken)) {}

bool CommandHold::validOwner(const std::string& owner) {
    if (owner.empty() || owner.size() > 15) return false;
    for (char c : owner)
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '_') return false;
    return true;
}

bool CommandHold::active() {
    if (token_.empty()) return false;
    if (now_() >= until_) {   // the lease ran out
        token_.clear();
        owner_.clear();
        return false;
    }
    return true;
}

CommandHold::Result CommandHold::hold(const std::string& owner, int lease_s, const std::string& token) {
    Result r;
    if (!validOwner(owner)) {
        r.error_code = "INVALID_PARAMS";
        r.message = "owner: 1-15 letters, digits, '-' or '_'";
        return r;
    }
    if (lease_s < kMinLeaseS || lease_s > kMaxLeaseS) {
        r.error_code = "INVALID_PARAMS";
        r.message = "lease_s: 5 to 300";
        return r;
    }
    const bool held = active();
    if (!token.empty()) {
        if (!held || token != token_) {
            r.error_code = "HOLD_LOST";
            r.message = "this hold has ended (lease expired, released, or als-dimmer restarted)";
            return r;
        }
        until_ = now_() + std::chrono::seconds(lease_s);
        r.ok = true;
        return r;
    }
    if (held) {
        r.error_code = "HELD";
        r.message = "already held by " + owner_;
        return r;
    }
    token_ = make_token_();
    owner_ = owner;
    until_ = now_() + std::chrono::seconds(lease_s);
    r.ok = true;
    return r;
}

bool CommandHold::release(const std::string& token) {
    if (!active() || token.empty() || token != token_) return false;
    token_.clear();
    owner_.clear();
    return true;
}

CommandHold::Check CommandHold::check(const std::string& token) {
    if (!active()) return token.empty() ? Check::Ok : Check::Lost;
    return !token.empty() && token == token_ ? Check::Ok : Check::Held;
}

int CommandHold::leftS() {
    if (!active()) return 0;
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(until_ - now_()).count();
    return static_cast<int>((ms + 999) / 1000);
}

nlohmann::json CommandHold::status() {
    if (!active()) return nullptr;
    return nlohmann::json{{"owner", owner_}, {"left_s", leftS()}};
}

std::string measuredTablePath(const std::string& table) {
    const size_t slash = table.rfind('/');
    const std::string dir = slash == std::string::npos ? "." : table.substr(0, slash);
    const std::string file = slash == std::string::npos ? table : table.substr(slash + 1);
    return dir + "/measured/" + file;
}

std::string tableToLoad(const std::string& table) {
    const std::string m = measuredTablePath(table);
    return access(m.c_str(), R_OK) == 0 ? m : table;
}

}  // namespace als_dimmer
