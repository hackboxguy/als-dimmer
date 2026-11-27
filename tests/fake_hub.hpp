// A stand-in for the display-hub service in the tests: a unix stream socket server speaking the
// protocol of display-hub docs/protocol.md, one thread per connection.
//  - device mode: fpga.read / fpga.write / ioc.read / ioc.write run on fake::Display with the
//    framing of display-hub (protocol.md §5, devices.md §1); hub.get_capabilities answers the device
//    map of the simulated bus (/dev/fake-i2c-1, 0x1D, 0x1E, 0x66, 0x67).
//  - scripted mode: a handler decides every reply (timeouts, late replies, events, errors,
//    dropped connections).
#pragma once

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "json.hpp"

namespace fake {

using json = nlohmann::json;

struct Action {
    std::vector<json> before;   // sent before the reply (events, stale replies)
    json reply;                 // null: no reply
    int delay_ms = 0;           // before sending
    bool close_after = false;   // close the connection after sending
};

class Hub {
public:
    using Handler = std::function<Action(const json& request)>;

    explicit Hub(std::string path);   // device mode
    Hub(std::string path, Handler h);  // scripted mode
    ~Hub();

    void start();
    void stop();
    const std::string& path() const { return path_; }

    std::vector<json> requests();      // every request received, in order
    int connections() const { return connections_; }
    void closeAll();                   // drop every open connection (a hub restart)

    // The device map hub.get_capabilities reports (device mode and the default of scripted mode).
    json capabilities = json::parse(R"({"protocol":1,"devices":{
        "fpga_legacy":{"bus":"main","bus_path":"/dev/fake-i2c-1","addr":29,"addr_hex":"0x1D"},
        "fpga_new":{"bus":"main","bus_path":"/dev/fake-i2c-1","addr":30,"addr_hex":"0x1E"},
        "ioc":{"bus":"main","bus_path":"/dev/fake-i2c-1","addr":102,"addr_hex":"0x66"},
        "ser_mgr":{"bus":"main","bus_path":"/dev/fake-i2c-1","addr":103,"addr_hex":"0x67"}}})");

    static Action device(const json& request);   // the device-mode handler

private:
    void acceptLoop();
    void serve(int fd);

    std::string path_;
    Handler handler_;
    int listen_fd_ = -1;
    std::atomic<bool> stop_{false};
    std::thread th_;
    std::mutex mu_;
    std::vector<json> requests_;
    std::vector<int> open_fds_;
    std::vector<std::thread> workers_;
    std::atomic<int> connections_{0};
};

}  // namespace fake
