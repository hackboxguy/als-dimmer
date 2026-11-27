// The protocol contract fixtures from the client side (display-hub docs/protocol.md §10): every
// case with a "client" part, replayed against a fake hub that answers the fixture's reply when the
// request HubClient sent matches the fixture's request (apart from id and deadline_ms).
// tests/contract/fixtures-v1.json is a copy of display-hub's; display-hub's
// tests/contract/check-copy.sh <als-dimmer-dir> checks that the two are identical.
#include <cerrno>
#include <fstream>

#include "test_util.hpp"

using als_dimmer::HubClient;
using fake::Action;
using fake::json;

namespace {

json strip(json r) {
    r.erase("id");
    r.erase("deadline_ms");
    return r;
}

HubClient::Slave slaveOf(const json& args) {
    return args.value("slave", std::string("legacy")) == "new" ? HubClient::Slave::New : HubClient::Slave::Legacy;
}

}  // namespace

TEST(fixtures_client_side) {
    std::ifstream f(std::string(ALS_TEST_SOURCE_DIR) + "/tests/contract/fixtures-v1.json");
    REQUIRE(f.good());
    json fx;
    f >> fx;
    REQUIRE(fx["fixture_version"] == 1);
    int replayed = 0;
    for (const auto& c : fx["cases"]) {
        if (!c.contains("client")) continue;
        const std::string name = c["name"];
        const json want_req = strip(c["request"]);
        bool matched = false;
        static int n = 0;
        fake::Hub hub(t::tmpDir() + "/fx" + std::to_string(++n) + ".sock", [&](const json& r) {
            Action a;
            if (r.value("cmd", std::string()) == "hub.get_capabilities" && c["client"]["call"] != "connect") return a;
            if (strip(r) == want_req) {
                matched = true;
                a.reply = c["reply"];
                a.reply["id"] = r["id"];
            } else {
                a.reply = json{{"v", 1}, {"id", r["id"]}, {"ok", false},
                               {"error", {{"code", "bad_request"}, {"message", "not the fixture's request: " + r.dump()}}}};
            }
            return a;
        });
        hub.start();
        HubClient cl(hub.path(), 500, "fixture");
        const json& cc = c["client"];
        const json& args = cc["args"];
        bool ret = false;
        std::vector<uint8_t> data;
        errno = 0;
        const std::string call = cc["call"];
        if (call == "fpgaRead") {
            data.resize(args["len"].get<size_t>());
            ret = cl.fpgaRead(slaveOf(args), args["page"].is_null() ? 0 : args["page"].get<int>(), args["reg"],
                              data.data(), args["len"], args.value("split", false));
        } else if (call == "fpgaWrite") {
            std::vector<uint8_t> d = args["data"].get<std::vector<uint8_t>>();
            ret = cl.fpgaWrite(slaveOf(args), args["page"].is_null() ? 0 : args["page"].get<int>(), args["reg"],
                               d.data(), static_cast<int>(d.size()));
        } else if (call == "iocRead") {
            data.resize(args["len"].get<size_t>());
            ret = cl.iocRead(args["reg"], data.data(), args["len"]);
        } else if (call == "iocWrite") {
            std::vector<uint8_t> d = args["data"].get<std::vector<uint8_t>>();
            ret = cl.iocWrite(args["reg"], d.data(), static_cast<int>(d.size()));
        } else if (call == "connect") {
            // The fixture's device map, as als-dimmer's configs expect it.
            cl.expect(HubClient::Device::FpgaLegacy, "sensor.address", "/dev/i2c-1", 0x1D);
            cl.expect(HubClient::Device::FpgaNew, "ld", "/dev/i2c-1", 0x1E);
            cl.expect(HubClient::Device::Ioc, "privacy_light", "/dev/i2c-1", 0x66);
            ret = cl.waitForHub(1000);
            matched = true;
            // ... and the map passed: a device call is sent (not blocked).
            uint8_t b[1];
            cl.iocRead(0x0202, b, 1);
            ret = ret && hub.requests().size() == 2;
        } else {
            t::fail(__FILE__, __LINE__, name + ": unknown client call " + call);
            continue;
        }
        const int e = errno;
        hub.stop();
        ++replayed;
        if (!matched) t::fail(__FILE__, __LINE__, name + ": HubClient sent another request than the fixture's");
        if (ret != cc["returns"].get<bool>())
            t::fail(__FILE__, __LINE__, name + ": returned " + (ret ? "true" : "false"));
        if (!ret && e != cc["errno"].get<int>())
            t::fail(__FILE__, __LINE__, name + ": errno " + std::to_string(e) + ", want " + cc["errno"].dump());
        if (ret && cc.contains("data") && !cc["data"].is_null() && json(data) != cc["data"])
            t::fail(__FILE__, __LINE__, name + ": data " + json(data).dump() + ", want " + cc["data"].dump());
    }
    std::cout << "    replayed " << replayed << " client-side fixture cases\n";
    CHECK(replayed >= 30);
}
