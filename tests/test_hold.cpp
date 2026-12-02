// The brightness hold (command_hold.hpp, display-hub-web calibration-plan.md §6.1) and the
// measured-table location (§7.2, decision C6).
#include <sys/stat.h>
#include <unistd.h>

#include <fstream>
#include <string>

#include "als-dimmer/command_hold.hpp"
#include "als-dimmer/json_protocol.hpp"
#include "test.hpp"

using namespace als_dimmer;
using Clock = CommandHold::Clock;

TEST(hold_take_renew_release_and_lease) {
    Clock::time_point t{};
    int n = 0;
    CommandHold h([&] { return t; }, [&] { return "tok" + std::to_string(++n); });
    CHECK(!h.active());
    CHECK(h.allows(""));                                       // nobody holds it: every write goes
    CHECK(h.status().is_null());

    auto r = h.hold("calibration", 30, "");
    REQUIRE(r.ok);
    CHECK_EQ(h.token(), std::string("tok1"));
    CHECK(!h.allows(""));                                      // others are refused
    CHECK(!h.allows("tok9"));
    CHECK(h.check("tok9") == CommandHold::Check::Held);   // someone else's hold: HELD, not lost
    CHECK(h.allows("tok1"));                                   // the holder's own writes go
    CHECK_EQ(h.status()["owner"], "calibration");
    CHECK_EQ(h.status()["left_s"], 30);

    // a second taker, also the same owner without its token: HELD
    CHECK_EQ(h.hold("web", 30, "").error_code, std::string("HELD"));
    CHECK_EQ(h.hold("calibration", 30, "").error_code, std::string("HELD"));
    // renew with the token: the lease restarts
    t += std::chrono::seconds(25);
    CHECK_EQ(h.leftS(), 5);
    REQUIRE(h.hold("calibration", 30, "tok1").ok);
    CHECK_EQ(h.leftS(), 30);
    // a wrong token is HOLD_LOST, not a renewal
    CHECK_EQ(h.hold("calibration", 30, "tok9").error_code, std::string("HOLD_LOST"));

    // the lease runs out: the hold ends by itself, and the old token is lost
    t += std::chrono::seconds(31);
    CHECK(!h.active());
    CHECK(h.allows(""));
    // a write with the old token is not silently let through: HOLD_LOST (rig finding, .19)
    CHECK(h.check("tok1") == CommandHold::Check::Lost);
    CHECK(!h.allows("tok1"));
    CHECK(h.check("") == CommandHold::Check::Ok);
    CHECK_EQ(h.hold("calibration", 30, "tok1").error_code, std::string("HOLD_LOST"));

    // release: only with the token
    REQUIRE(h.hold("calibration", 30, "").ok);
    CHECK(!h.release("tok1"));
    CHECK(h.release(h.token()));
    CHECK(!h.active());
    CHECK(!h.release("tok2"));
}

TEST(hold_parameters) {
    CommandHold h;
    CHECK_EQ(h.hold("", 30, "").error_code, std::string("INVALID_PARAMS"));
    CHECK_EQ(h.hold("a b", 30, "").error_code, std::string("INVALID_PARAMS"));
    CHECK_EQ(h.hold("sixteen-chars-xx", 30, "").error_code, std::string("INVALID_PARAMS"));
    CHECK_EQ(h.hold("calibration", 4, "").error_code, std::string("INVALID_PARAMS"));
    CHECK_EQ(h.hold("calibration", 301, "").error_code, std::string("INVALID_PARAMS"));
    REQUIRE(h.hold("calibration", 5, "").ok);
    CHECK_EQ(h.token().size(), 24u);                            // 12 random bytes as hex
    CommandHold g;
    REQUIRE(g.hold("calibration", 30, "").ok);
    CHECK(g.token() != h.token());
}

TEST(hold_protocol) {
    using namespace protocol;
    CHECK(parseCommand("{\"command\":\"hold\",\"params\":{\"owner\":\"calibration\"}}").type == CommandType::HOLD);
    CHECK(parseCommand("{\"command\":\"release\",\"params\":{\"token\":\"x\"}}").type == CommandType::RELEASE);
    CHECK_EQ(commandTypeToString(CommandType::HOLD), std::string("hold"));
    const json e = json::parse(generateErrorResponse("held", "HELD", json{{"owner", "calibration"}, {"left_s", 12}}));
    CHECK_EQ(e["status"], "error");
    CHECK_EQ(e["data"]["error_code"], "HELD");
    CHECK_EQ(e["data"]["owner"], "calibration");
    CHECK_EQ(e["data"]["left_s"], 12);
}

TEST(measured_table_is_preferred) {
    const std::string dir = std::string("/tmp/als-test-measured-") + std::to_string(getpid());
    mkdir(dir.c_str(), 0755);
    const std::string ref = dir + "/dimmer_12_3_nq1v1.csv";
    std::ofstream(ref) << "brightness_pct,nits,status\n0,0,OK\n100,1187.8,OK\n";
    CHECK_EQ(measuredTablePath(ref), dir + "/measured/dimmer_12_3_nq1v1.csv");
    CHECK_EQ(measuredTablePath("t.csv"), std::string("./measured/t.csv"));
    CHECK_EQ(tableToLoad(ref), ref);                            // no measured table: the reference
    mkdir((dir + "/measured").c_str(), 0755);
    std::ofstream(dir + "/measured/dimmer_12_3_nq1v1.csv") << "# provenance=measured\nbrightness_pct,nits,status\n0,0,OK\n100,1494.7,OK\n";
    CHECK_EQ(tableToLoad(ref), dir + "/measured/dimmer_12_3_nq1v1.csv");
    unlink((dir + "/measured/dimmer_12_3_nq1v1.csv").c_str()); // "revert to reference"
    CHECK_EQ(tableToLoad(ref), ref);
}
