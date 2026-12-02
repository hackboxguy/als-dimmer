#ifndef ALS_DIMMER_COMMAND_HOLD_HPP
#define ALS_DIMMER_COMMAND_HOLD_HPP

#include <chrono>
#include <functional>
#include <string>

#include "json.hpp"

namespace als_dimmer {

// The brightness hold (display-hub-web docs/calibration-plan.md §6.1).
//
// While a calibration sweep measures the panel, every command that would change what it measures
// (set_mode, set_brightness, adjust_brightness, set_absolute_brightness, set_ld_dynamic,
// set_privacy_level, set_privacy_mode) is refused unless it carries the hold's token as
// params.hold_token. Every writer goes through this daemon (the web page via its gateway, the USB
// HAL through fpd-hid-bridge, the Stream Deck, the Qt apps), so one hold here covers them all.
// Reads are never refused.
//
// The hold is a lease: it ends by itself lease_s after it was taken or last renewed, so a sweep
// that was killed (SIGKILL, OOM, power loss of the Pi's side process) frees it without help. It
// lives in memory only: a restart of this daemon clears it, and the sweep then sees its token
// refused (HOLD_LOST) and stops.
class CommandHold {
public:
    using Clock = std::chrono::steady_clock;
    struct Result {
        bool ok = false;
        std::string error_code;   // HELD, HOLD_LOST, INVALID_PARAMS
        std::string message;
    };

    explicit CommandHold(std::function<Clock::time_point()> now = [] { return Clock::now(); },
                         std::function<std::string()> make_token = {});

    // hold: with an empty token, take it (refused with HELD while anyone holds it); with the
    // hold's token, renew the lease (HOLD_LOST when it has ended or is someone else's).
    Result hold(const std::string& owner, int lease_s, const std::string& token);
    // release: true when the token was the hold's (then the hold has ended).
    bool release(const std::string& token);
    // A write carrying `token` (empty: none): may it go ahead now?
    //   Ok       - nobody holds it and no token was given, or the token is the hold's
    //   Held     - someone holds it and the token is not theirs (or none was given)
    //   Lost     - a token was given but no hold is in place (it expired, was released, or the
    //              daemon restarted): the holder learns at its very next write that it has lost
    //              exclusivity, instead of writing on without it
    enum class Check { Ok, Held, Lost };
    Check check(const std::string& token);
    bool allows(const std::string& token) { return check(token) == Check::Ok; }
    bool active();
    const std::string& token() const { return token_; }
    const std::string& owner() const { return owner_; }
    int leftS();
    // {"owner","left_s"} while held, else null (get_status "held").
    nlohmann::json status();

    static bool validOwner(const std::string& owner);
    static constexpr int kMinLeaseS = 5, kMaxLeaseS = 300, kDefaultLeaseS = 30;

private:
    std::function<Clock::time_point()> now_;
    std::function<std::string()> make_token_;
    std::string token_, owner_;
    Clock::time_point until_{};
};

// Where a measured table for `table` lives: <dir>/measured/<file> (calibration-plan.md §7.2,
// decision C6). A sweep installs there and never overwrites the shipped reference table; the
// daemon loads it when it exists. "Revert to reference" deletes it.
std::string measuredTablePath(const std::string& table);
// The table to load: the measured one when it exists and can be read, else `table`.
std::string tableToLoad(const std::string& table);

}  // namespace als_dimmer

#endif  // ALS_DIMMER_COMMAND_HOLD_HPP
