// Every seam of display-hub plan §7.3 on both transports against the same simulated display: the
// direct code (hub == nullptr, /dev/fake-i2c-1 through the interposed syscalls) and the hub code
// (HubClient -> fake hub -> the same display). Both must put the same bytes on the bus, log the
// same lines and return the same results, including the failure paths (plan §9.1).
#include <cerrno>
#include <fstream>
#include <thread>

#include "als-dimmer/interfaces.hpp"
#include "als-dimmer/ld_profile.hpp"
#include "als-dimmer/outputs/i2c_dimmer_output.hpp"
#include "als-dimmer/privacy_light.hpp"
#include "als-dimmer/privacy_mode.hpp"
#include "als-dimmer/thermal_compensation.hpp"
#include "als-dimmer/wp_adjust_restore.hpp"
#include "test_util.hpp"

namespace als_dimmer {
std::unique_ptr<SensorInterface> createFPGAOpti4001Sensor(const std::string& device, const std::string& address,
                                                          float scale_factor, HubClient* hub);
std::unique_ptr<SensorInterface> createFPGAOpti4001LuxSensor(const std::string& device, const std::string& address,
                                                             HubClient* hub);
std::unique_ptr<OutputInterface> createI2CDimmerOutput(const std::string& device, uint8_t address,
                                                       const std::string& type, int max_native, HubClient* hub);
}  // namespace als_dimmer

using namespace als_dimmer;
using fake::Display;

namespace {
const char* DEV = "/dev/fake-i2c-1";
auto none = [] {};

std::string f2s(float v) {
    std::ostringstream os;
    os << v;
    return os.str();
}
}  // namespace

// ---- sensors -----------------------------------------------------------------------------------

TEST(seam_lux_sensor) {
    auto fn = [](HubClient* hub) {
        std::string r;
        auto s = createFPGAOpti4001LuxSensor(DEV, "0x1D", hub);
        r += s->init() ? "init ok;" : "init fail;";
        for (int i = 0; i < 3; ++i) r += f2s(s->readLux()) + ",";
        Display::get().setReg(0x1D, -1, 0x0C, {0, 0, 1, 44});
        r += f2s(s->readLux()) + ",";
        Display::get().failAt(0, EIO);                       // one EIO: the retry reads again
        r += f2s(s->readLux()) + ",";
        Display::get().setReg(0x1D, -1, 0x0C, {0xFF, 0xFF, 0xFF, 0xFF});   // not ready
        r += f2s(s->readLux()) + (s->isHealthy() ? " healthy," : " unhealthy,");
        Display::get().setReg(0x1D, -1, 0x0C, {0, 0, 0, 60});
        Display::get().setAbsent(0x1D, true, EREMOTEIO);
        for (int i = 0; i < 7; ++i) r += f2s(s->readLux()) + ",";   // bridged by the median, then unhealthy
        r += s->isHealthy() ? " healthy" : " unhealthy";
        Display::get().setAbsent(0x1D, false);
        r += ";" + f2s(s->readLux());
        return r;
    };
    Run d = runOn(false, none, fn), h = runOn(true, none, fn);
    // readLux() logs its first 10 readings through a function-static counter, shared by every
    // sensor object of the process (stage-5 finding f): the second run logs fewer of those lines.
    // They are not a transport difference; compare without them.
    auto noDebug = [](std::string s) {
        std::string out, line;
        std::istringstream in(s);
        while (std::getline(in, line))
            if (line.find("Lux u32:") == std::string::npos) out += line + "\n";
        return out;
    };
    d.log = noDebug(d.log);
    h.log = noDebug(h.log);
    CHECK_SAME(d, h);
    CHECK(d.log.find("Failed to read lux: Remote I/O error") != std::string::npos);
    CHECK(d.log.find("Initialized successfully, initial reading: 55 lux") != std::string::npos);
}

TEST(seam_lux_sensor_init_fails) {
    auto fn = [](HubClient* hub) {
        auto s = createFPGAOpti4001LuxSensor(DEV, "0x1D", hub);
        return std::string(s->init() ? "ok" : "fail");
    };
    Run d = runOn(false, [] { Display::get().setAbsent(0x1D, true, EREMOTEIO); }, fn);
    Run h = runOn(true, [] { Display::get().setAbsent(0x1D, true, EREMOTEIO); }, fn);
    CHECK_SAME(d, h);
    CHECK_EQ(d.result, "fail");
}

TEST(seam_split_sensor) {
    // fpga_opti4001: write() of the pointer, then read(): two transfers in both transports, and the
    // same message for each failing half (protocol.md io_error "stage").
    auto fn = [](HubClient* hub) {
        std::string r;
        auto s = createFPGAOpti4001Sensor(DEV, "0x1D", 1.64f, hub);
        r += s->init() ? "init ok;" : "init fail;";
        r += f2s(s->readLux()) + ",";
        Display::get().failAt(0, EREMOTEIO);                 // the pointer write fails
        r += f2s(s->readLux()) + (s->isHealthy() ? "h," : "u,");
        Display::get().failAt(1, EIO);                       // the read fails
        r += f2s(s->readLux()) + (s->isHealthy() ? "h," : "u,");
        Display::get().setReg(0x1D, -1, 0x0C, {0xFF, 0xFF, 0xFF, 0xFF});
        r += f2s(s->readLux()) + ",";
        Display::get().setReg(0x1D, -1, 0x0C, {0x00, 0x00, 0x01, 0x2C});
        r += f2s(s->readLux());
        return r;
    };
    Run d = runOn(false, none, fn), h = runOn(true, none, fn);
    CHECK_SAME(d, h);
    CHECK(d.log.find("Failed to write command: Remote I/O error") != std::string::npos);
    CHECK(d.log.find("Failed to read response: Input/output error") != std::string::npos);
}

// ---- the I2C dimmer output ------------------------------------------------------------------------

TEST(seam_dimmer_every_percent) {
    // Every percent 0-100 (up, then down) for dimmer200, dimmer800 and dimmer2048, full scales 2048
    // (the type default) and 2800 (12.3-nq1's value_range): byte for byte the same writes.
    struct V { const char* type; int max; };
    const V vs[] = {{"dimmer200", 0}, {"dimmer800", 0}, {"dimmer2048", 0}, {"dimmer2048", 2048}, {"dimmer2048", 2800}};
    for (const auto& v : vs) {
        auto fn = [&v](HubClient* hub) {
            std::string r;
            auto o = createI2CDimmerOutput(DEV, 0x1D, v.type, v.max, hub);
            r += o->init() ? "init ok;" : "init fail;";
            for (int p = 0; p <= 100; ++p) r += o->setBrightness(p) ? "" : "x";
            for (int p = 100; p >= 0; --p) r += o->setBrightness(p) ? "" : "x";
            return r;
        };
        Run d = runOn(false, none, fn), h = runOn(true, none, fn);
        CHECK_SAME(d, h);
        CHECK_EQ(d.bus.size(), 200u);   // 0 is the cached start value: 1..100 up, 99..0 down
    }
}

TEST(seam_dimmer_failures_and_white_point) {
    auto fn = [](HubClient* hub) {
        std::string r;
        auto o = createI2CDimmerOutput(DEV, 0x1D, "dimmer2048", 0, hub);
        r += o->init() ? "init ok;" : "init fail;";
        r += o->setWhitePoint(100, 200, 256) ? "wp ok;" : "wp fail;";
        r += o->setWhitePoint(100, 200, 300) ? "wp ok;" : "wp fail;";     // out of range: refused before the bus
        Display::get().setAbsent(0x1D, true, EIO);
        r += o->setBrightness(50) ? "ok;" : "fail;";
        r += o->setBrightness(50) ? "ok;" : "fail;";                       // not cached: written again
        r += o->setWhitePoint(1, 2, 3) ? "wp ok;" : "wp fail;";
        Display::get().setAbsent(0x1D, false);
        r += o->setBrightness(50) ? "ok;" : "fail;";
        r += std::to_string(o->getCurrentBrightness());
        return r;
    };
    Run d = runOn(false, none, fn), h = runOn(true, none, fn);
    CHECK_SAME(d, h);
    CHECK(d.log.find("I2C write failed (wrote -1 of 6 bytes): Input/output error") != std::string::npos);
    CHECK(d.log.find("White-point I2C write failed for register 0x37 (wrote -1 of 6 bytes)") != std::string::npos);
}

TEST(seam_dimmer_init_needs_no_hub) {
    // Plan §7.6 / R9: in hub mode init() succeeds with the hub down; the writes then fail.
    HubClient c(t::tmpDir() + "/nobody.sock", 200, "test");
    auto o = createI2CDimmerOutput(DEV, 0x1D, "dimmer2048", 0, &c);
    Capture cap;
    CHECK(o->init());
    CHECK(!o->setBrightness(30));
    cap.release();
    CHECK(cap.text().find("I2C write failed (wrote -1 of 6 bytes): Input/output error") != std::string::npos);
}

// ---- ld_profile --------------------------------------------------------------------------------

namespace {
LdProfileConfig ldConfig() {
    LdProfileConfig c;
    c.enabled = true;
    c.i2c_device = DEV;
    c.min_dwell_sec = 0;
    c.verify_interval_sec = 0;
    c.transition_step[PC_TUNE] = 2;
    c.transition_step[LED_GAIN] = 4;
    c.profiles["indoor"] = LdProfile{{48, 64, 180, 64, -1}};
    c.profiles["outdoor"] = LdProfile{{128, 70, 205, 64, 20}};
    c.static_profile = LdProfile{{16, 64, 160, 64, -1}};
    return c;
}
}  // namespace

TEST(seam_ld_profile) {
    auto fn = [](HubClient* hub) {
        std::string r;
        LdProfileController ld(ldConfig(), "", hub);
        r += ld.available() ? "avail;" : "unavail;";
        ld.update("indoor");                                 // first zone: at once
        for (int i = 0; i < 3; ++i) ld.update("indoor");     // verify every pass (interval 0)
        Display::get().setReg(0x1E, 0, 0x31, {0});           // "FPGA restarted": verify sees it twice, ramps back
        for (int i = 0; i < 3; ++i) ld.update("indoor");
        ld.update("outdoor");                                // dwell 0: adopted, ramps
        for (int i = 0; i < 12; ++i) ld.update("outdoor");
        ld.setDynamicEnabled(false);
        for (int i = 0; i < 12; ++i) ld.update("outdoor");
        r += ld.status().dump();
        return r;
    };
    Run d = runOn(false, none, fn), h = runOn(true, none, fn);
    CHECK_SAME(d, h);
    CHECK(d.log.find("ld_alpha reads 0 instead of 48") != std::string::npos);
}

TEST(seam_ld_profile_unstored_register_and_absent) {
    auto fn = [](HubClient* hub) {
        std::string r;
        LdProfileController ld(ldConfig(), "", hub);
        ld.update("outdoor");
        for (int i = 0; i < 6; ++i) ld.update("outdoor");   // bl_rise reads 0: dropped after 3
        Display::get().setAbsent(0x1E, true, EIO);
        for (int i = 0; i < 3; ++i) ld.update("outdoor");
        r += ld.status().dump();
        return r;
    };
    auto setup = [] {
        Display::get().setReg(0x1E, 0, 0x4A, {0});
        Display::get().setReadOnly(0x1E, 0, 0x4A);
    };
    Run d = runOn(false, setup, fn), h = runOn(true, setup, fn);
    CHECK_SAME(d, h);
    CHECK(d.log.find("not in this bitstream, dropped from the profiles") != std::string::npos);
    // The probe fails when the slave does not answer; retryProbe finds it later.
    auto fn2 = [](HubClient* hub) {
        LdProfileController ld(ldConfig(), "", hub);
        std::string r = ld.probeFailed() ? "probe failed;" : "probe ok;";
        Display::get().setAbsent(0x1E, false);
        r += ld.retryProbe() ? "retry ok" : "retry fail";
        return r;
    };
    auto absent = [] { Display::get().setAbsent(0x1E, true, EREMOTEIO); };
    Run d2 = runOn(false, absent, fn2), h2 = runOn(true, absent, fn2);
    CHECK_SAME(d2, h2);
    CHECK_EQ(d2.result, "probe failed;retry ok");
}

// ---- privacy_mode / privacy_light ----------------------------------------------------------------

TEST(seam_privacy_mode) {
    auto fn = [](HubClient* hub) {
        PrivacyModeConfig c;
        c.i2c_device = DEV;
        c.poll_interval_sec = 1;
        PrivacyMode pm(c, hub);
        std::string r;
        pm.poll();                                           // finds 0x1E, identifies the image
        r += pm.available() ? "avail;" : "unavail;";
        r += pm.apply(true) ? "on;" : "on failed;";
        // The FPGA restarts with another image: film off, the identity changes.
        Display::get().setReg(0x1E, 0, 0x34, {0});
        Display::get().setReg(0x1E, 0, 0x00, {0x11, 0x16, 0x00, 0x8C});
        std::this_thread::sleep_for(std::chrono::milliseconds(1050));
        pm.poll();                                           // restores ON
        r += pm.status().dump();
        // 0x1E gone, 0x1D only: the legacy probe.
        Display::get().setAbsent(0x1E, true, EIO);
        std::this_thread::sleep_for(std::chrono::milliseconds(1050));
        pm.poll();
        r += pm.status().dump();
        return r;
    };
    Run d = runOn(false, none, fn), h = runOn(true, none, fn);
    CHECK_SAME(d, h);
    CHECK(d.log.find("FPGA holds privacy OFF, restoring ON") != std::string::npos);
}

TEST(seam_privacy_light) {
    auto fn = [](HubClient* hub) {
        PrivacyLightConfig c;
        c.i2c_device = DEV;
        c.poll_interval_sec = 1;
        PrivacyLight pl(c, hub);
        pl.setDesired(0);
        std::string r;
        pl.poll();
        r += pl.apply(25) ? "25;" : "25 failed;";
        Display::get().setReg(0x66, -1, 0x0202, {0, 1});    // the MCU reset: level 0
        std::this_thread::sleep_for(std::chrono::milliseconds(1050));
        pl.poll();                                           // restores 25
        r += pl.status().dump();
        Display::get().setAbsent(0x66, true, EREMOTEIO);
        r += pl.apply(30) ? "30;" : "30 failed;";
        r += pl.status().dump();
        return r;
    };
    Run d = runOn(false, none, fn), h = runOn(true, none, fn);
    CHECK_SAME(d, h);
    CHECK(d.log.find("MCU holds 0 %, restoring 25 %") != std::string::npos);
}

// ---- wp_adjust restore ------------------------------------------------------------------------------

namespace {
std::string wpFile(const std::string& body) {
    const std::string p = t::tmpDir() + "/wp-cal.json";
    std::ofstream(p) << body;
    return p;
}
WpAdjustCalibrationConfig wpConfig(const std::string& file) {
    WpAdjustCalibrationConfig c;
    c.enabled = true;
    c.file_path = file;
    c.i2c_device = DEV;
    c.commit_timeout_ms = 200;
    return c;
}
// The commit register: a write of 0xCA1B sets STATUS to "consumed".
void commitConsumes() {
    Display::get().onWrite([](uint16_t a, int page, int reg, const std::vector<uint8_t>& d) {
        if (a == 0x1E && page == 3 && reg == 0xFC && d.size() == 2 && d[0] == 0xCA && d[1] == 0x1B)
            Display::get().setReg(0x1E, 3, 0xE4, {0x0C, 0x02});
    });
}
}  // namespace

TEST(seam_wp_adjust_restore) {
    const std::string f = wpFile(R"({"gains":{"r":3968,"g":4096,"b":3800},"fpga":{"frac_bits":12},
                                    "offsets":{"enabled":true,"r":-3,"g":0,"b":5}})");
    auto fn = [&f](HubClient* hub) {
        auto st = restoreWpAdjustCalibration(wpConfig(f), "", hub);
        return std::string(st == WpAdjustRestoreStatus::Present ? "present" : "not present");
    };
    Run d = runOn(false, commitConsumes, fn), h = runOn(true, commitConsumes, fn);
    CHECK_SAME(d, h);
    CHECK(d.log.find("Applied wp_adjust calibration") != std::string::npos);
    CHECK(d.bus.size() > 15u);
}

TEST(seam_wp_adjust_failed_readback_and_absent) {
    const std::string f = wpFile(R"({"gains":{"r":3968,"g":4096,"b":3800}})");
    auto fn = [&f](HubClient* hub) {
        auto st = restoreWpAdjustCalibration(wpConfig(f), "", hub);
        return std::string(st == WpAdjustRestoreStatus::Present ? "present" : "not present");
    };
    auto corrupt = [] { Display::get().setReadOnly(0x1E, 3, 0x05); };   // gain_g low byte not stored
    Run d = runOn(false, corrupt, fn), h = runOn(true, corrupt, fn);
    CHECK_SAME(d, h);
    CHECK(d.log.find("Shadow readback mismatch on gain g") != std::string::npos);
    auto absent = [] { Display::get().setAbsent(0x1E, true, EREMOTEIO); };
    Run d2 = runOn(false, absent, fn), h2 = runOn(true, absent, fn);
    CHECK_SAME(d2, h2);
    CHECK_EQ(d2.result, "not present");
}

// ---- the thermal source (its own client on the poll thread) --------------------------------------

TEST(seam_thermal_source) {
    auto fn = [](HubClient* hub) {
        ThermalCompensation th;
        th.configureI2cSource(DEV, 0x66, 0x1002, 0.1);
        th.setHubClient(hub);
        th.startPolling("", 1, false);
        for (int i = 0; i < 100 && !th.hasReading(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        std::ostringstream os;
        os << (th.hasReading() ? "reading " : "none ") << th.lastTempC();
        th.stopPolling();
        return os.str();
    };
    Run d = runOn(false, none, fn), h = runOn(true, none, fn);
    // The poll thread's timing decides how many reads land in the window: compare the first.
    REQUIRE(!d.bus.empty() && !h.bus.empty());
    CHECK_EQ(d.bus[0], h.bus[0]);
    CHECK_EQ(d.result, h.result);
    CHECK_EQ(d.result, "reading 33.2");
}
