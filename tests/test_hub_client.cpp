// HubClient against a scripted fake hub (display-hub plan §7.1, §9.1): request format, errno
// mapping, timeouts and late replies, events, reconnect, the start-up wait, the device-map check.
#include <cerrno>
#include <chrono>
#include <thread>

#include "test_util.hpp"

using als_dimmer::HubClient;
using fake::Action;
using fake::json;
using namespace std::chrono;

namespace {

std::string sock() {
    static int n = 0;
    return t::tmpDir() + "/s" + std::to_string(++n) + ".sock";
}

json ok(const json& req, const json& data) { return json{{"v", 1}, {"id", req["id"]}, {"ok", true}, {"data", data}}; }
json err(const json& req, const json& e) { return json{{"v", 1}, {"id", req["id"]}, {"ok", false}, {"error", e}}; }
bool isCaps(const json& r) { return r.value("cmd", std::string()) == "hub.get_capabilities"; }

}  // namespace

TEST(client_request_format_and_data) {
    fake::Hub hub(sock(), [](const json& r) {
        Action a;
        if (!isCaps(r)) a.reply = ok(r, json{{"data", {0, 0, 0, 52}}});
        return a;
    });
    hub.start();
    HubClient c(hub.path(), 700, "test");
    uint8_t b[4] = {9, 9, 9, 9};
    REQUIRE(c.fpgaRead(HubClient::Slave::Legacy, 0, 0x0C, b, 4));
    CHECK_EQ(int(b[3]), 52);
    uint8_t w[2] = {4, 0};
    CHECK(c.fpgaWrite(HubClient::Slave::Legacy, 0, 0x35, w, 2));
    auto reqs = hub.requests();
    REQUIRE(reqs.size() == 3u);   // capabilities, read, write
    CHECK(isCaps(reqs[0]));
    json r = reqs[1];
    CHECK_EQ(r["v"], 1);
    CHECK_EQ(r["cmd"], "fpga.read");
    CHECK_EQ(r["deadline_ms"], 700);
    CHECK_EQ(r["params"], json::parse(R"({"slave":"legacy","reg":12,"len":4})"));
    CHECK_EQ(reqs[2]["params"], json::parse(R"({"slave":"legacy","reg":53,"data":[4,0]})"));
    CHECK(reqs[1]["id"] != reqs[2]["id"]);
    CHECK_EQ(hub.connections(), 1);   // one connection for the whole life
}

TEST(client_errno_mapping) {
    std::string next;
    fake::Hub hub(sock(), [&next](const json& r) {
        Action a;
        if (isCaps(r)) return a;
        if (next == "io121") a.reply = err(r, {{"code", "io_error"}, {"errno", 121}, {"device", "ioc"}, {"message", "x"}});
        else if (next == "io5") a.reply = err(r, {{"code", "io_error"}, {"errno", 5}, {"device", "ioc"}, {"message", "x"}});
        else a.reply = err(r, {{"code", next}, {"message", "x"}});
        return a;
    });
    hub.start();
    HubClient c(hub.path(), 500, "test");
    uint8_t b[2];
    for (const char* code : {"io121", "io5", "bad_params", "busy", "timeout", "unsupported", "device_absent", "internal"}) {
        next = code;
        errno = 0;
        CHECK(!c.iocRead(0x0202, b, 2));
        const int want = next == "io121" ? 121 : EIO;
        if (errno != want) t::fail(__FILE__, __LINE__, std::string(code) + ": errno " + std::to_string(errno));
    }
}

TEST(client_split_stage) {
    std::string stage_to_send;
    fake::Hub hub(sock(), [&](const json& r) {
        Action a;
        if (isCaps(r)) return a;
        json e{{"code", "io_error"}, {"errno", 121}, {"device", "fpga_legacy"}, {"message", "x"}};
        if (!stage_to_send.empty()) e["stage"] = stage_to_send;
        a.reply = err(r, e);
        return a;
    });
    hub.start();
    HubClient c(hub.path(), 500, "test");
    uint8_t b[4];
    for (const char* s : {"pointer", "read", ""}) {
        stage_to_send = s;
        std::string got = "unset";
        CHECK(!c.fpgaRead(HubClient::Slave::Legacy, 0, 0x0C, b, 4, true, &got));
        CHECK_EQ(got, std::string(s));
        CHECK_EQ(errno, 121);
    }
    CHECK_EQ(hub.requests().back()["params"]["split"], true);
}

TEST(client_timeout_then_late_reply_discarded) {
    int n = 0;
    json held;
    fake::Hub hub(sock(), [&](const json& r) {
        Action a;
        if (isCaps(r)) return a;
        ++n;
        if (n == 1) {              // no reply in time
            held = r;
            return a;
        }
        // The late reply to the first call arrives first, then an event, then the real one.
        a.before = {ok(held, json{{"data", {1, 1}}}), json{{"v", 1}, {"event", "device.state"}, {"data", json::object()}}};
        a.reply = ok(r, json{{"data", {2, 2}}});
        return a;
    });
    hub.start();
    HubClient c(hub.path(), 200, "test", 100);
    uint8_t b[2] = {0, 0};
    Capture cap;
    const auto t0 = steady_clock::now();
    CHECK(!c.iocRead(0x1002, b, 2));
    const auto ms = duration_cast<milliseconds>(steady_clock::now() - t0).count();
    CHECK_EQ(errno, EIO);
    CHECK(ms >= 290 && ms < 700);   // timeout 200 + grace 100
    CHECK(c.iocRead(0x1002, b, 2));
    CHECK_EQ(int(b[0]), 2);    // not the late reply's 1
    CHECK(c.connected());      // a timeout keeps the connection
    cap.release();
    CHECK(cap.raw().find("no reply within 300 ms (deadline 200 ms + grace 100 ms)") != std::string::npos);
    CHECK(cap.raw().find("the hub answers again") != std::string::npos);
}

TEST(client_reconnect_and_log_once) {
    bool drop = false;
    fake::Hub hub(sock(), [&](const json& r) {
        Action a;
        if (isCaps(r)) return a;
        if (drop) {
            drop = false;
            a.close_after = true;   // the hub goes away mid-request
            return a;
        }
        a.reply = ok(r, json::object());
        return a;
    });
    hub.start();
    HubClient c(hub.path(), 500, "test");
    uint8_t v = 1;
    Capture cap;
    CHECK(c.iocWrite(0x0202, &v, 1));
    drop = true;
    CHECK(!c.iocWrite(0x0202, &v, 1));
    CHECK_EQ(errno, EIO);
    CHECK(c.iocWrite(0x0202, &v, 1));      // reconnects on the next call
    CHECK_EQ(hub.connections(), 2);
    // A hub that is gone: calls fail at once, logged once; then it comes back.
    hub.stop();
    for (int i = 0; i < 5; ++i) {
        const auto t0 = steady_clock::now();
        CHECK(!c.iocWrite(0x0202, &v, 1));
        CHECK(duration_cast<milliseconds>(steady_clock::now() - t0).count() < 100);
    }
    hub.start();
    CHECK(c.iocWrite(0x0202, &v, 1));
    cap.release();
    const std::string s = cap.raw();
    auto count = [&s](const std::string& k) {
        int n = 0;
        for (size_t p = 0; (p = s.find(k, p)) != std::string::npos; ++p) ++n;
        return n;
    };
    CHECK_EQ(count("lost ("), 2);           // the drop, and the stop: one line each
    CHECK_EQ(count(".sock is back"), 2);
}

TEST(client_no_hub_and_startup_wait) {
    const std::string p = sock();
    HubClient c(p, 300, "test");
    uint8_t b[1];
    Capture cap;
    const auto t0 = steady_clock::now();
    CHECK(!c.iocRead(0x0202, b, 1));
    CHECK_EQ(errno, EIO);
    CHECK(duration_cast<milliseconds>(steady_clock::now() - t0).count() < 100);
    CHECK(!c.waitForHub(250));
    // The hub appears after 300 ms: the wait returns once it answers.
    fake::Hub hub(p, [](const json& r) {
        Action a;
        if (!isCaps(r)) a.reply = ok(r, json{{"data", {7}}});
        return a;
    });
    std::thread later([&hub] {
        std::this_thread::sleep_for(milliseconds(300));
        hub.start();
    });
    const auto t1 = steady_clock::now();
    CHECK(c.waitForHub(3000));
    const auto ms = duration_cast<milliseconds>(steady_clock::now() - t1).count();
    CHECK(ms >= 250 && ms < 1500);
    later.join();
    CHECK(c.iocRead(0x0202, b, 1));
    CHECK_EQ(int(b[0]), 7);
    cap.release();
    CHECK(cap.raw().find("cannot connect to") != std::string::npos);
}

TEST(client_device_map_mismatch) {
    fake::Hub hub(sock(), [](const json& r) {
        Action a;
        if (!isCaps(r)) a.reply = ok(r, json{{"data", {1}}});
        return a;
    });
    hub.capabilities["devices"]["fpga_new"]["addr"] = 0x1F;   // not where als-dimmer expects it
    hub.start();
    HubClient c(hub.path(), 500, "test");
    c.expect(HubClient::Device::FpgaNew, "local_dimming_profiles.i2c_address", "/dev/fake-i2c-1", 0x1E);
    c.expect(HubClient::Device::FpgaLegacy, "sensor.address", "/dev/fake-i2c-1", 0x1D);
    c.expect(HubClient::Device::Ioc, "privacy_light.i2c_address", "/dev/i2c-7", 0x66);   // other bus
    Capture cap;
    CHECK(c.waitForHub(1000));
    uint8_t b[1];
    const size_t before = hub.requests().size();
    CHECK(!c.fpgaRead(HubClient::Slave::New, 0, 0x34, b, 1));
    CHECK_EQ(errno, EIO);
    CHECK(!c.iocRead(0x0202, b, 1));
    CHECK_EQ(hub.requests().size(), before);   // never sent
    CHECK(c.fpgaRead(HubClient::Slave::Legacy, 0, 0x34, b, 1));
    // A reconnect checks again and logs no second time.
    hub.closeAll();
    std::this_thread::sleep_for(milliseconds(50));
    c.fpgaRead(HubClient::Slave::Legacy, 0, 0x34, b, 1);
    CHECK(c.fpgaRead(HubClient::Slave::Legacy, 0, 0x34, b, 1));
    CHECK(!c.fpgaRead(HubClient::Slave::New, 0, 0x34, b, 1));
    cap.release();
    const std::string s = cap.raw();
    CHECK(s.find("local_dimming_profiles.i2c_address expects fpga_new at /dev/fake-i2c-1 0x1E, the hub has "
                 "/dev/fake-i2c-1 0x1F") != std::string::npos);
    CHECK(s.find("privacy_light.i2c_address expects ioc at /dev/i2c-7 0x66") != std::string::npos);
    size_t n = 0;
    for (size_t p = 0; (p = s.find("device map mismatch", p)) != std::string::npos; ++p) ++n;
    CHECK_EQ(n, 2u);
}

TEST(client_one_per_thread) {
    // Two clients (main loop, thermal thread) on two threads at once: separate connections, no
    // interference.
    fake::Hub hub(sock(), [](const json& r) {
        Action a;
        if (isCaps(r)) return a;
        a.delay_ms = 2;
        a.reply = ok(r, json{{"data", {r["params"]["reg"].get<int>() & 0xFF}}});
        return a;
    });
    hub.start();
    HubClient a(hub.path(), 1000, "main"), b(hub.path(), 1000, "thermal");
    int bad = 0;
    std::thread ta([&] {
        uint8_t v[1];
        for (int i = 0; i < 100; ++i)
            if (!a.iocRead(0x0202, v, 1) || v[0] != 0x02) ++bad;
    });
    std::thread tb([&] {
        uint8_t v[1];
        for (int i = 0; i < 100; ++i)
            if (!b.iocRead(0x1002, v, 1) || v[0] != 0x02) ++bad;
    });
    ta.join();
    tb.join();
    CHECK_EQ(bad, 0);
    CHECK_EQ(hub.connections(), 2);
}

// The decision of stage 6 (plan §7.1): deadline_ms = timeout_ms, but the reply is awaited
// timeout_ms + reply_grace_ms. A request the hub started before its deadline delivers its real
// result even when that comes after the deadline: the client reports the direct errno, and a
// completed write as done.
TEST(client_reply_after_deadline_within_grace) {
    fake::Hub hub(sock(), [](const json& r) {
        Action a;
        if (isCaps(r)) return a;
        a.delay_ms = 300 + 500;   // timeout_ms + 500
        if (r["cmd"] == "ioc.read")
            a.reply = err(r, {{"code", "io_error"}, {"errno", 121}, {"device", "ioc"}, {"message", "x"}});
        else
            a.reply = ok(r, json::object());
        return a;
    });
    hub.start();
    HubClient c(hub.path(), 300, "test", 1000);
    REQUIRE(c.waitForHub(1000));
    Capture cap;
    uint8_t b[2];
    auto t0 = steady_clock::now();
    CHECK(!c.iocRead(0x0202, b, 2));
    CHECK_EQ(errno, 121);                                   // the real errno, not EIO
    auto ms = duration_cast<milliseconds>(steady_clock::now() - t0).count();
    CHECK(ms >= 780 && ms < 1250);
    const uint8_t v = 3;
    t0 = steady_clock::now();
    CHECK(c.iocWrite(0x0202, &v, 1));                       // a completed write is reported done
    ms = duration_cast<milliseconds>(steady_clock::now() - t0).count();
    CHECK(ms >= 780 && ms < 1250);
    CHECK_EQ(hub.requests()[1]["deadline_ms"], 300);        // the deadline sent is timeout_ms
    cap.release();
    CHECK(cap.raw().find("no reply within") == std::string::npos);
}

TEST(client_no_reply_eio_after_timeout_plus_grace) {
    fake::Hub hub(sock(), [](const json& r) {
        Action a;   // capabilities answered by default; nothing else ever
        (void)r;
        return a;
    });
    hub.start();
    HubClient c(hub.path(), 200, "test", 300);
    REQUIRE(c.waitForHub(1000));
    Capture cap;
    uint8_t b[2];
    const auto t0 = steady_clock::now();
    CHECK(!c.iocRead(0x0202, b, 2));
    const auto ms = duration_cast<milliseconds>(steady_clock::now() - t0).count();
    CHECK_EQ(errno, EIO);
    CHECK(ms >= 490 && ms < 900);                           // 200 + 300
    cap.release();
    CHECK(cap.raw().find("no reply within 500 ms (deadline 200 ms + grace 300 ms)") != std::string::npos);
}
