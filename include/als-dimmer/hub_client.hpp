#ifndef ALS_DIMMER_HUB_CLIENT_HPP
#define ALS_DIMMER_HUB_CLIENT_HPP

#include <chrono>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace als_dimmer {

// The display-hub transport (display-hub docs/display-hub-implementation-plan.md §7.1; the
// protocol is display-hub docs/protocol.md, API v1).
//
// When als-dimmer runs in hub mode, every I2C transaction of the FPGA sensors, the I2C dimmer
// output and the modules (ld_profile, privacy_mode, privacy_light, wp_adjust restore, the thermal
// temperature source) goes to the display-hub service as one device-tier request (fpga.read,
// fpga.write, ioc.read, ioc.write) instead of to /dev/i2c-* directly. Each of those classes takes
// a HubClient* (null = direct I2C) and has one early `if (hub_)` branch per transaction function;
// the direct code below the branch is unchanged.
//
// A HubClient is synchronous and belongs to one thread (main() owns one for the main loop and one
// for the thermal poll thread, review R5): no locking. Each call is one request; it returns true
// on success and otherwise false with errno set the way the direct code's errno would be: the
// kernel's errno of the failed transaction for an io_error reply, EIO for every other failure
// (no hub, no reply within timeout_ms, busy, timeout, bad_params, ...), so the existing log lines
// that print strerror(errno) keep reading the same.
class HubClient {
public:
    enum class Slave { Legacy, New };            // FPGA 0x1D (legacy) / 0x1E (new {page, reg})
    enum class Device { FpgaLegacy, FpgaNew, Ioc };

    // name: for log lines ("main", "thermal"). timeout_ms is sent as each request's deadline_ms;
    // the reply is awaited for timeout_ms + reply_grace_ms (see exchange() in hub_client.cpp).
    HubClient(std::string socket_path, int timeout_ms, std::string name, int reply_grace_ms = 1000);
    ~HubClient();
    HubClient(const HubClient&) = delete;
    HubClient& operator=(const HubClient&) = delete;

    // The device-map check (plan §7.1): `who` expects `dev` at `bus_path` / `addr`. Checked against
    // hub.get_capabilities at every (re)connect; when the hub's map differs, every call to that
    // device fails (EIO) without being sent, and one ERROR names both values. A mismatch must
    // never end up writing a different device.
    void expect(Device dev, const std::string& who, const std::string& bus_path, int addr);

    // Wait up to wait_ms for the hub to accept a connection (and pass the map check). true when
    // connected. Used once at start (plan §7.1 start-up wait).
    bool waitForHub(int wait_ms);

    // The four device-tier calls (protocol.md §5). page is used for Slave::New only. For a split
    // read, *stage (when given) is set to "pointer" or "read" on an io_error that carries it.
    bool fpgaRead(Slave slave, int page, int reg, uint8_t* buf, int len, bool split = false,
                  std::string* stage = nullptr);
    bool fpgaWrite(Slave slave, int page, int reg, const uint8_t* data, int len);
    bool iocRead(int reg, uint8_t* buf, int len);
    bool iocWrite(int reg, const uint8_t* data, int len);

    bool connected() const { return fd_ >= 0; }
    const std::string& socketPath() const { return path_; }

private:
    struct Expectation {
        Device dev;
        std::string who, bus_path;
        int addr;
    };
    struct Reply {
        bool ok = false;
        std::string code;             // error code when !ok ("" = no reply / no connection)
        int err = 0;                  // errno of an io_error
        std::string stage;            // io_error of a split read
        std::vector<uint8_t> data;    // device-tier read data
    };

    bool ensureConnected();
    bool connectOnce(bool quiet);
    void lose(const std::string& why);
    bool exchange(const std::string& line, int64_t id, std::string& reply_line);
    Reply call(const std::string& cmd, const std::string& params_json, Device dev);
    bool finish(const Reply& r, uint8_t* buf, int len, std::string* stage);
    bool checkMap(const std::string& caps_json);

    std::string path_;
    int timeout_ms_;
    int grace_ms_;
    std::string name_;
    int fd_ = -1;
    std::string rbuf_;
    int64_t next_id_ = 1;
    std::vector<Expectation> expect_;
    std::set<int> blocked_;                // Device values whose map check failed
    std::set<std::string> logged_;         // mismatch messages already logged
    bool ever_connected_ = false;
    bool lost_logged_ = false;             // a loss was logged and no recovery yet
    bool unreachable_logged_ = false;      // "cannot connect" logged before the first connection
    bool timeout_logged_ = false;          // a reply timeout was logged and no reply since
};

}  // namespace als_dimmer

#endif  // ALS_DIMMER_HUB_CLIENT_HPP
