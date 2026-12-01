// Where a calibration table came from (# provenance=, # unit=): the nits table and the thermal
// factor table. Only "measured" is this unit's calibration; the shipped tables say "reference";
// a table without the line (written before provenance existed) is "unknown".
#include <cstdio>
#include <fstream>
#include <string>

#include <unistd.h>

#include "als-dimmer/brightness_to_nits_lut.hpp"
#include "als-dimmer/json_protocol.hpp"
#include "als-dimmer/thermal_compensation.hpp"
#include "test.hpp"

using namespace als_dimmer;

namespace {

std::string writeTmp(const std::string& name, const std::string& text) {
    const std::string p = std::string("/tmp/als-test-") + std::to_string(getpid()) + "-" + name;
    std::ofstream(p) << text;
    return p;
}

const char* ROWS = "brightness_pct,nits,status\n0,0.5,OK\n50,300,OK\n100,600,OK\n";

}  // namespace

TEST(nits_table_provenance) {
    BrightnessToNitsLut a;
    REQUIRE(a.loadFromFile(writeTmp("m.csv", std::string("# als-dimmer brightness-to-nits sweep\n# label=warm\n"
                                                         "# provenance=measured\n# unit=8EJX-NQTZ-TJB9E\n"
                                                         "# timestamp=2026-12-01T10:00:00+01:00\n") + ROWS)));
    CHECK_EQ(a.provenance(), std::string("measured"));
    CHECK_EQ(a.unit(), std::string("8EJX-NQTZ-TJB9E"));
    CHECK_EQ(a.timestamp(), std::string("2026-12-01T10:00:00+01:00"));
    BrightnessToNitsLut b;
    REQUIRE(b.loadFromFile(writeTmp("r.csv", std::string("# provenance=reference\n") + ROWS)));
    CHECK_EQ(b.provenance(), std::string("reference"));
    CHECK_EQ(b.unit(), std::string(""));
    BrightnessToNitsLut c;   // a table from before provenance existed (the copies seeded on a device)
    REQUIRE(c.loadFromFile(writeTmp("u.csv", std::string("# label=warm\n") + ROWS)));
    CHECK_EQ(c.provenance(), std::string("unknown"));
    BrightnessToNitsLut d;   // a value it does not know is not trusted either
    REQUIRE(d.loadFromFile(writeTmp("x.csv", std::string("# provenance=guessed\n") + ROWS)));
    CHECK_EQ(d.provenance(), std::string("unknown"));
}

TEST(thermal_table_provenance) {
    ThermalCompensation t;
    REQUIRE(t.loadFactorTable(writeTmp("t.csv", "# label=x\n# reference_temp_c=38.0\n# provenance=reference\n"
                                                "# generated_at=2026-04-30T19:50:21+02:00\n"
                                                "backlight_temp_c,factor\n38.0,1.0\n50.0,0.95\n")));
    CHECK_EQ(t.provenance(), std::string("reference"));
    CHECK_EQ(t.generatedAt(), std::string("2026-04-30T19:50:21+02:00"));
    ThermalCompensation u;
    REQUIRE(u.loadFactorTable(writeTmp("t2.csv", "# reference_temp_c=38.0\nbacklight_temp_c,factor\n38.0,1.0\n50.0,0.95\n")));
    CHECK_EQ(u.provenance(), std::string("unknown"));
}

// Every table the image ships, and every one it loads, says where it came from.
TEST(shipped_tables_are_marked_reference) {
    for (const char* f : {"boe_i2c_pwm_2khz_reference.csv", "boe_pwm_2khz_reference.csv", "dimmer_12_3_nq1v1.csv",
                          "dimmer_15_6_0od.csv", "dimmer_15_6_rtk_hg560t34.csv", "dimmer800_12_3_nq5.csv",
                          "dimmer800_14_6_dd.csv", "dimmer800_14_6_ej.csv", "dimmer800.csv", "dimmer_neutral.csv",
                          "oled_ib17.csv", "oled_ots17.csv", "qvue_3x.csv", "qvue_ioc_3x.csv"}) {
        BrightnessToNitsLut l;
        REQUIRE(l.loadFromFile(std::string(ALS_TEST_SOURCE_DIR) + "/calibrations/" + f));
        if (l.provenance() != "reference") t::fail(__FILE__, __LINE__, std::string(f) + ": " + l.provenance());
    }
    for (const char* f : {"dimmer_12_3_nq1v1_thermal_factor.csv", "dimmer_15_6_0od_thermal_factor.csv",
                          "dimmer_neutral_thermal_factor.csv"}) {
        ThermalCompensation th;
        REQUIRE(th.loadFactorTable(std::string(ALS_TEST_SOURCE_DIR) + "/calibrations/" + f));
        if (th.provenance() != "reference") t::fail(__FILE__, __LINE__, std::string(f) + ": " + th.provenance());
    }
}

// get_status's lux before the first valid sensor read: null with a null age (the NQ1 rig, als-dimmer
// started in manual mode with minimal_i2c: it reported lux 0.0, and the USB bridge sent that as a
// valid reading). After a read: the age, and lux as measured.
TEST(lux_null_before_the_first_read) {
    nlohmann::json e = nlohmann::json::object();
    protocol::addLuxAge(e, -1);
    CHECK(e["lux"].is_null());
    CHECK(e["lux_age_ms"].is_null());
    nlohmann::json f = nlohmann::json::object();
    protocol::addLuxAge(f, 1234);
    CHECK_EQ(f["lux_age_ms"].get<int64_t>(), 1234);
    CHECK(!f.contains("lux"));     // the measured value from generateStatusResponse stays
    const std::string s = protocol::generateStatusResponse("manual", 40, 0.0f, "", "available", false, 0.0, false,
                                                           false, 0.0, 1.0, e);
    nlohmann::json r = nlohmann::json::parse(s);
    CHECK(r["data"]["lux"].is_null());
}
