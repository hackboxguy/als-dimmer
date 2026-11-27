// A simulated display behind a simulated I2C bus, shared by both transports in the tests:
//  - the direct code reaches it through the interposed open/ioctl/read/write/close of
//    fake_i2c.cpp, for device nodes named /dev/fake-i2c* (nothing else is intercepted);
//  - the hub code reaches it through FakeHub (fake_hub.hpp), which frames each request the way
//    display-hub does (display-hub docs/protocol.md §5, docs/devices.md §1).
// Every transfer is logged, so a test can compare the bytes both transports put on the bus.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace fake {

struct Msg {
    uint16_t addr = 0;
    bool read = false;
    std::vector<uint8_t> data;   // write: bytes sent; read: bytes returned
    uint16_t len = 0;            // read length
};

struct Txn {
    std::vector<Msg> msgs;
    int ret = 0;                 // messages transferred, or -errno
    std::string via;             // "rdwr", "write", "read" (direct) or "hub"
};

enum class Kind { Legacy4, Paged, Reg16 };

class Display {
public:
    static Display& get();

    void reset();                                   // no devices, empty log, no injections
    void addDevice(uint16_t addr, Kind kind);
    void setReg(uint16_t addr, int page, int reg, std::vector<uint8_t> bytes);
    std::vector<uint8_t> getReg(uint16_t addr, int page, int reg, size_t n);
    void setAbsent(uint16_t addr, bool absent, int err = 121);
    // Fail the transfer that is `after` transfers from now (0 = the next one), with err.
    void failAt(int after, int err);
    // A register that does not store writes (reads back what it was set to).
    void setReadOnly(uint16_t addr, int page, int reg);
    // Called after every successful write message: (addr, page, reg, data).
    void onWrite(std::function<void(uint16_t, int, int, const std::vector<uint8_t>&)> f);

    // One transfer: msgs as in an I2C_RDWR. Returns the number of messages or -errno.
    int transfer(std::vector<Msg>& msgs, const char* via);

    std::vector<Txn> log();
    void clearLog();

private:
    struct Dev {
        Kind kind = Kind::Reg16;
        bool absent = false;
        int err = 121;
        std::map<std::pair<int, int>, uint8_t> mem;
        std::map<std::pair<int, int>, bool> readonly;
        int page = 0, reg = 0;   // the slave's pointer
    };
    std::recursive_mutex mu_;
    std::map<uint16_t, Dev> devs_;
    std::vector<Txn> log_;
    std::vector<std::pair<int, int>> fails_;   // (countdown, err)
    std::function<void(uint16_t, int, int, const std::vector<uint8_t>&)> on_write_;
};

// The rig's display (12.3" NQ5, stage-1 traces): 0x1D legacy, 0x1E paged, 0x66 IOC, values as read.
void rigDisplay();

}  // namespace fake
