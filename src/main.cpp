#include "als-dimmer/config.hpp"
#include "als-dimmer/interfaces.hpp"
#include "als-dimmer/state_manager.hpp"
#include "als-dimmer/command_hold.hpp"
#include "als-dimmer/control_interface.hpp"
#include "als-dimmer/privacy_light.hpp"
#include "als-dimmer/privacy_mode.hpp"
#include "als-dimmer/zone_mapper.hpp"
#include "als-dimmer/brightness_controller.hpp"
#include "als-dimmer/csv_logger.hpp"
#include "als-dimmer/logger.hpp"
#include "als-dimmer/json_protocol.hpp"
#include "als-dimmer/notifier.hpp"
#include "als-dimmer/sensors/can_als_sensor.hpp"
#include "als-dimmer/sensors/null_sensor.hpp"
#include "als-dimmer/brightness_to_nits_lut.hpp"
#include "als-dimmer/thermal_compensation.hpp"
#include "als-dimmer/wp_adjust_restore.hpp"
#include "als-dimmer/ld_profile.hpp"
#include "als-dimmer/hub_client.hpp"
#include "als-dimmer/thermal_limit.hpp"
#include "json.hpp"
#include <iostream>
#include <fstream>
#include <memory>
#include <thread>
#include <chrono>
#include <iomanip>
#include <unistd.h>
#include <csignal>
#include <atomic>
#include <cerrno>
#include <cstring>

using json = nlohmann::json;

// Signal handler for clean shutdown (SIGTERM from systemd, SIGINT from Ctrl+C)
static std::atomic<bool> g_shutdown_requested(false);

static void signalHandler(int signum) {
    (void)signum;
    g_shutdown_requested.store(true);
}

namespace {

struct WhitePointCalibration {
    int wpx = 256;
    int wpy = 256;
    int wpz = 256;
    std::string status;
    std::string schema;
};

bool parseWhitePointValue(const json& data,
                          const char* key,
                          int& value,
                          std::string& error) {
    if (!data.contains(key)) {
        error = std::string("missing field: ") + key;
        return false;
    }

    const json& item = data[key];
    if (!item.is_number_integer() && !item.is_number_unsigned()) {
        error = std::string("field is not an integer: ") + key;
        return false;
    }

    value = item.get<int>();
    if (value < 0 || value > 256) {
        error = std::string("field out of range 0..256: ") + key;
        return false;
    }

    return true;
}

bool loadWhitePointCalibration(const std::string& path,
                               WhitePointCalibration& calibration) {
    if (path.empty()) {
        LOG_WARN("main", "White-point calibration path is empty; skipping restore");
        return false;
    }

    if (access(path.c_str(), F_OK) != 0) {
        if (errno == ENOENT) {
            LOG_INFO("main", "No white-point calibration file at " << path
                     << "; skipping FPGA white-point restore");
        } else {
            LOG_WARN("main", "Cannot access white-point calibration file "
                     << path << ": " << strerror(errno));
        }
        return false;
    }

    std::ifstream file(path);
    if (!file.is_open()) {
        LOG_WARN("main", "Failed to open white-point calibration file "
                 << path << ": " << strerror(errno));
        return false;
    }

    json data;
    try {
        file >> data;
    } catch (const json::parse_error& e) {
        LOG_WARN("main", "White-point calibration JSON parse error in "
                 << path << ": " << e.what());
        return false;
    }

    if (!data.is_object()) {
        LOG_WARN("main", "White-point calibration JSON must be an object: "
                 << path);
        return false;
    }

    std::string error;
    if (!parseWhitePointValue(data, "wpx", calibration.wpx, error) ||
        !parseWhitePointValue(data, "wpy", calibration.wpy, error) ||
        !parseWhitePointValue(data, "wpz", calibration.wpz, error)) {
        LOG_WARN("main", "Ignoring white-point calibration " << path
                 << ": " << error);
        return false;
    }

    if (data.contains("status") && data["status"].is_string()) {
        calibration.status = data["status"].get<std::string>();
    }
    if (data.contains("schema") && data["schema"].is_string()) {
        calibration.schema = data["schema"].get<std::string>();
    }

    return true;
}

// ---- display-hub transport (display-hub plan §7.1, §7.2) --------------------------------------
//
// The switch: config display_hub.enabled, overridden by ALS_DIMMER_DISPLAY_HUB=1/0 (set by the
// systemd drop-in; the config selector's exec keeps the environment), socket by
// ALS_DIMMER_DISPLAY_HUB_SOCKET. Hub mode is all or nothing for the process: only when the sensor
// and the output are hub-backed types; then the sensor, the output and every module use the hub
// and als-dimmer opens no I2C device. Otherwise one WARN, and direct I2C as always.
bool hubBackedTypes(const als_dimmer::Config& c) {
    const bool s = c.sensor.type == "fpga_opti4001" || c.sensor.type == "fpga_opti4001_lux";
    const bool o = c.output.type == "dimmer200" || c.output.type == "dimmer800" || c.output.type == "dimmer2048";
    return s && o;
}

int parseAddr(const std::string& s, int fallback) {
    try {
        return static_cast<int>(std::stol(s, nullptr, 16));
    } catch (const std::exception&) {
        return fallback;
    }
}

void setupDisplayHub(als_dimmer::Config& config, std::unique_ptr<als_dimmer::HubClient>& main_client,
                     std::unique_ptr<als_dimmer::HubClient>& thermal_client) {
    auto& dh = config.display_hub;
    if (const char* e = std::getenv("ALS_DIMMER_DISPLAY_HUB")) {
        if (std::string(e) == "1") dh.enabled = true;
        else if (std::string(e) == "0") dh.enabled = false;
        else LOG_WARN("transport", "ALS_DIMMER_DISPLAY_HUB=" << e << " ignored (1 or 0)");
    }
    if (const char* e = std::getenv("ALS_DIMMER_DISPLAY_HUB_SOCKET")) {
        if (*e) dh.socket = e;
    }
    if (dh.enabled && !hubBackedTypes(config)) {
        LOG_WARN("transport", "display_hub enabled, but sensor/output type " << config.sensor.type << "/"
                 << config.output.type << " is not hub-backed: running direct");
        dh.enabled = false;
    }
    if (!dh.enabled) {
        LOG_INFO("transport", "direct I2C");
        return;
    }
    LOG_INFO("transport", "display-hub at " << dh.socket << " (timeout " << dh.timeout_ms
             << " ms + grace " << dh.reply_grace_ms
             << " ms): sensor, output and modules over the hub, no I2C device opened");
    main_client.reset(new als_dimmer::HubClient(dh.socket, dh.timeout_ms, "main", dh.reply_grace_ms));
    thermal_client.reset(new als_dimmer::HubClient(dh.socket, dh.timeout_ms, "thermal", dh.reply_grace_ms));

    // The device-map check (plan §7.1): every address als-dimmer would use, against the hub's map.
    using D = als_dimmer::HubClient::Device;
    als_dimmer::HubClient& m = *main_client;
    m.expect(D::FpgaLegacy, "sensor.address", config.sensor.device, parseAddr(config.sensor.address, -1));
    m.expect(D::FpgaLegacy, "output.address", config.output.device, parseAddr(config.output.address, -1));
    if (config.ld_profiles.enabled) {
        const auto& ld = config.ld_profiles;
        m.expect(D::FpgaNew, "local_dimming_profiles.i2c_address",
                 ld.i2c_device.empty() ? config.output.device : ld.i2c_device, ld.i2c_address);
    }
    const auto& wp = config.white_point_calibration.wp_adjust;
    if (wp.enabled) {
        m.expect(D::FpgaNew, "wp_adjust.i2c_address", wp.i2c_device.empty() ? config.output.device : wp.i2c_device,
                 wp.i2c_address);
    }
    if (config.privacy_light.enabled) {
        m.expect(D::Ioc, "privacy_light.i2c_address", config.privacy_light.i2c_device, config.privacy_light.i2c_address);
    }
    if (config.privacy_mode.enabled) {   // privacy_mode.cpp hard-codes 0x1E and 0x1D
        m.expect(D::FpgaNew, "privacy_mode (0x1E)", config.privacy_mode.i2c_device, 0x1E);
        m.expect(D::FpgaLegacy, "privacy_mode (0x1D)", config.privacy_mode.i2c_device, 0x1D);
    }
    const auto& ts = config.thermal_compensation.i2c_temp_source;
    if (!ts.device.empty()) {
        thermal_client->expect(D::Ioc, "i2c_temp_source.address", ts.device, parseAddr(ts.address, -1));
    }

    // Start-up wait (plan §7.1, review R6): the white-point restore runs once, right below; a hub
    // that is a moment late must not cost it for the whole session.
    if (!m.waitForHub(dh.startup_wait_ms)) {
        LOG_ERROR("transport", "display-hub did not answer at " << dh.socket << " within "
                  << dh.startup_wait_ms << " ms; device calls fail until it does (the white-point "
                  "restore of this start is lost)");
    }
}

void restoreWhitePointCalibration(als_dimmer::OutputInterface& output,
                                  const als_dimmer::WhitePointCalibrationConfig& config) {
    if (!config.enabled) {
        LOG_INFO("main", "White-point calibration restore disabled");
        return;
    }

    WhitePointCalibration calibration;
    if (!loadWhitePointCalibration(config.file_path, calibration)) {
        return;
    }

    if (output.setWhitePoint(calibration.wpx, calibration.wpy, calibration.wpz)) {
        LOG_INFO("main", "Restored FPGA white point from " << config.file_path
                 << " (wpx=" << calibration.wpx
                 << " wpy=" << calibration.wpy
                 << " wpz=" << calibration.wpz
                 << (calibration.status.empty() ? "" : " status=")
                 << calibration.status << ")");
    } else {
        LOG_WARN("main", "White-point calibration file exists at "
                 << config.file_path << " but output type '" << output.getType()
                 << "' did not apply it");
    }
}

} // namespace

namespace als_dimmer {

// Forward declarations - Sensors
std::unique_ptr<SensorInterface> createFileSensor(const std::string& file_path);
std::unique_ptr<SensorInterface> createOPTI4001Sensor(const std::string& device, const std::string& address);
std::unique_ptr<SensorInterface> createFPGAOpti4001Sensor(const std::string& device, const std::string& address, float scale_factor, HubClient* hub = nullptr);
std::unique_ptr<SensorInterface> createFPGAOpti4001LuxSensor(const std::string& device, const std::string& address, HubClient* hub = nullptr);
std::unique_ptr<SensorInterface> createFPGAOpti4001SysfsSensor(const std::string& sysfs_path, float scale_factor);
std::unique_ptr<SensorInterface> createIocOpt5001Sensor(const std::string& device, const std::string& address, float scale_factor);

// Forward declarations - Outputs
std::unique_ptr<OutputInterface> createFileOutput(const std::string& file_path);
#ifdef HAVE_DDCUTIL
std::unique_ptr<OutputInterface> createDDCUtilOutput(int display_number);
#endif
std::unique_ptr<OutputInterface> createI2CDimmerOutput(const std::string& device,
                                                        uint8_t address,
                                                        const std::string& type,
                                                        int max_native,
                                                        HubClient* hub = nullptr);
std::unique_ptr<OutputInterface> createFPGASysfsOutput(const std::string& sysfs_path, int max_value);
std::unique_ptr<OutputInterface> createIocTconOutput(const std::string& device, const std::string& address, int range_lo, int range_hi);
std::unique_ptr<OutputInterface> createQvueOutput(const std::string& device, const std::string& address,
                                                  const std::vector<int>& displays,
                                                  int range_lo, int range_hi, double response_exponent,
                                                  bool off_at_zero);
std::unique_ptr<OutputInterface> createQvueIocOutput(const std::string& device, const std::string& address,
                                                     const std::vector<int>& displays,
                                                     int range_lo, int range_hi, double response_exponent,
                                                     bool off_at_zero);
std::unique_ptr<OutputInterface> createBoePwmOutput(const std::string& i2c_device,
                                                     uint8_t i2c_address,
                                                     const std::string& pwm_chip,
                                                     int pwm_channel,
                                                     int pwm_gpio,
                                                     const std::string& pwm_alt_func,
                                                     int period_ns,
                                                     const std::string& response_curve_path,
                                                     bool skip_chip_config);
std::unique_ptr<OutputInterface> createI2CPwmOutput(const std::string& device,
                                                     uint8_t address,
                                                     uint8_t duty_register,
                                                     uint8_t enable_register,
                                                     uint8_t enable_value,
                                                     bool skip_pwm_enable,
                                                     int max_value,
                                                     bool skip_chip_config);

} // namespace als_dimmer

// Factory functions
std::unique_ptr<als_dimmer::SensorInterface> createSensor(const als_dimmer::Config& config,
                                                         als_dimmer::HubClient* hub = nullptr) {
    if (config.sensor.type == "file") {
        return als_dimmer::createFileSensor(config.sensor.file_path);
    } else if (config.sensor.type == "opti4001") {
        return als_dimmer::createOPTI4001Sensor(config.sensor.device, config.sensor.address);
    } else if (config.sensor.type == "fpga_opti4001") {
        return als_dimmer::createFPGAOpti4001Sensor(config.sensor.device, config.sensor.address, config.sensor.scale_factor, hub);
    } else if (config.sensor.type == "fpga_opti4001_lux") {
        return als_dimmer::createFPGAOpti4001LuxSensor(config.sensor.device, config.sensor.address, hub);
    } else if (config.sensor.type == "ioc_opt5001") {
        return als_dimmer::createIocOpt5001Sensor(config.sensor.device, config.sensor.address, config.sensor.scale_factor);
    } else if (config.sensor.type == "can_als") {
        // Parse CAN ID from hex string (e.g., "0x0A2" -> 0x0A2)
        uint32_t can_id = static_cast<uint32_t>(std::stoul(config.sensor.can_id, nullptr, 16));
        return std::make_unique<als_dimmer::CANALSSensor>(
            config.sensor.can_interface,
            can_id,
            config.sensor.timeout_ms
        );
    } else if (config.sensor.type == "fpga_opti4001_sysfs") {
        return als_dimmer::createFPGAOpti4001SysfsSensor(
            config.sensor.device,
            config.sensor.scale_factor
        );
    } else if (config.sensor.type == "null") {
        // Explicit "no sensor". Returning nullptr routes through the
        // existing init-failure fallback in main(): NullSensor is installed,
        // sensor_available stays false, and MANUAL mode is forced. This
        // keeps a single canonical "no sensor" code path.
        return nullptr;
    }
    LOG_ERROR("factory", "Unsupported sensor type: " << config.sensor.type);
    return nullptr;
}

std::unique_ptr<als_dimmer::OutputInterface> createOutput(const als_dimmer::Config& config,
                                                         als_dimmer::HubClient* hub = nullptr) {
    if (config.output.type == "file") {
        return als_dimmer::createFileOutput(config.output.file_path);
    }
#ifdef HAVE_DDCUTIL
    else if (config.output.type == "ddcutil") {
        return als_dimmer::createDDCUtilOutput(config.output.display_number);
    }
#endif
    else if (config.output.type == "dimmer200" || config.output.type == "dimmer800" || config.output.type == "dimmer2048") {
        // Parse I2C address from hex string (e.g., "0x1D" -> 0x1D)
        uint8_t address = static_cast<uint8_t>(std::stoul(config.output.address, nullptr, 16));
        return als_dimmer::createI2CDimmerOutput(config.output.device, address, config.output.type,
                                                config.output.value_range[1], hub);
    }
    else if (config.output.type == "ioc_tcon") {
        return als_dimmer::createIocTconOutput(
            config.output.device,
            config.output.address,
            config.output.value_range[0],
            config.output.value_range[1]);
    }
    else if (config.output.type == "qvue") {
        return als_dimmer::createQvueOutput(
            config.output.device,
            config.output.address,
            config.output.qvue_displays,
            config.output.value_range[0],
            config.output.value_range[1],
            config.output.qvue_response_exponent,
            config.output.qvue_off_at_zero);
    }
    else if (config.output.type == "qvue_ioc") {
        return als_dimmer::createQvueIocOutput(
            config.output.device,
            config.output.address,
            config.output.qvue_displays,
            config.output.value_range[0],
            config.output.value_range[1],
            config.output.qvue_response_exponent,
            config.output.qvue_off_at_zero);
    }
    else if (config.output.type == "fpga_sysfs_dimmer") {
        return als_dimmer::createFPGASysfsOutput(
            config.output.device,
            config.output.value_range[1]  // max hardware value
        );
    }
    else if (config.output.type == "boe_pwm") {
        uint8_t address = static_cast<uint8_t>(std::stoul(config.output.address, nullptr, 16));
        return als_dimmer::createBoePwmOutput(
            config.output.device,
            address,
            config.output.pwm_chip,
            config.output.pwm_channel,
            config.output.pwm_gpio,
            config.output.pwm_alt_func,
            config.output.period_ns,
            config.output.response_curve,
            config.output.skip_chip_config
        );
    }
    else if (config.output.type == "i2c_pwm") {
        // Parse hex strings; let std::stoul throw if malformed (caught by
        // the daemon's top-level error handling).
        uint8_t address = static_cast<uint8_t>(
            std::stoul(config.output.address, nullptr, 16));
        uint8_t duty_reg = static_cast<uint8_t>(
            std::stoul(config.output.i2c_pwm_duty_register, nullptr, 16));
        uint8_t enable_reg = static_cast<uint8_t>(
            std::stoul(config.output.i2c_pwm_enable_register, nullptr, 16));
        int max_value = (config.output.value_range.size() == 2 &&
                         config.output.value_range[1] > 0)
                        ? config.output.value_range[1]
                        : 255;
        return als_dimmer::createI2CPwmOutput(
            config.output.device,
            address,
            duty_reg,
            enable_reg,
            static_cast<uint8_t>(config.output.i2c_pwm_enable_value),
            config.output.i2c_pwm_skip_enable,
            max_value,
            config.output.skip_chip_config
        );
    }
    LOG_ERROR("factory", "Unsupported output type: " << config.output.type);
    return nullptr;
}

// Legacy simple mapping (kept for backward compatibility with configs without zones)
int mapLuxToBrightnessSimple(float lux) {
    if (lux < 0) return 5;
    if (lux >= 1000) return 100;
    return 5 + static_cast<int>((lux / 1000.0f) * 95.0f);
}

void printUsage(const char* program_name) {
    std::cout << "Usage: " << program_name << " [OPTIONS]\n";
    std::cout << "\nOPTIONS:\n";
    std::cout << "  --config <path>      Path to JSON config file (required)\n";
    std::cout << "  --log-level <level>  Set log level: trace, debug, info, warn, error (default: info)\n";
    std::cout << "  --foreground         Don't daemonize, log to console\n";
    std::cout << "  --csvlog <path>      Enable CSV logging to specified file\n";
    std::cout << "  --help               Show this help message\n";
    std::cout << "\nEXAMPLE:\n";
    std::cout << "  " << program_name << " --config configs/config_simulation.json --foreground\n";
    std::cout << "  " << program_name << " --config configs/config_simulation.json --log-level debug\n";
    std::cout << "  " << program_name << " --config configs/config.json --csvlog /tmp/data.csv --foreground\n";
}

// Process TCP commands
std::string processCommand(const std::string& command,
                          als_dimmer::StateManager& state_mgr,
                          als_dimmer::ControlInterface& control,
                          float current_lux,
                          int64_t lux_age_ms,
                          int current_brightness,
                          std::chrono::steady_clock::time_point& manual_temp_start,
                          als_dimmer::ZoneMapper* zone_mapper,
                          bool& manual_override_occurred,
                          std::string& manual_override_type,
                          als_dimmer::Notifier& notifier,
                          bool sensor_available,
                          const als_dimmer::BrightnessToNitsLut& b2n_lut,
                          const std::string& output_type,
                          const als_dimmer::ThermalCompensation& thermal,
                          als_dimmer::LdProfileController* ld_profile,
                          const als_dimmer::ThermalLimiter& thermal_limit,
                          als_dimmer::PrivacyLight& privacy,
                          als_dimmer::PrivacyMode& privacy_mode,
                          als_dimmer::CommandHold& hold) {
    (void)control;  // Reserved for future use (broadcasting status updates)

    using namespace als_dimmer::protocol;

    // Check if this is a JSON command (starts with '{')
    if (!command.empty() && command[0] == '{') {
        try {
            // Parse JSON command
            ParsedCommand parsed_cmd = parseCommand(command);

            // The brightness hold (command_hold.hpp): while a calibration holds it, a write that
            // would change what it measures goes ahead only with the hold's token.
            switch (parsed_cmd.type) {
                case CommandType::SET_MODE:
                case CommandType::SET_BRIGHTNESS:
                case CommandType::ADJUST_BRIGHTNESS:
                case CommandType::SET_ABSOLUTE_BRIGHTNESS:
                case CommandType::SET_LD_DYNAMIC:
                case CommandType::SET_PRIVACY_LEVEL:
                case CommandType::SET_PRIVACY_MODE: {
                    const std::string tok = parsed_cmd.params.is_object() && parsed_cmd.params.contains("hold_token") &&
                                            parsed_cmd.params["hold_token"].is_string()
                                                ? parsed_cmd.params["hold_token"].get<std::string>() : std::string();
                    const auto verdict = hold.check(tok);
                    if (verdict == als_dimmer::CommandHold::Check::Lost) {
                        LOG_INFO("main", commandTypeToString(parsed_cmd.type) << " refused: its hold has ended");
                        return generateErrorResponse(
                            "This hold has ended (lease expired, released, or als-dimmer restarted); nothing was changed",
                            "HOLD_LOST");
                    }
                    if (verdict == als_dimmer::CommandHold::Check::Held) {
                        LOG_INFO("main", commandTypeToString(parsed_cmd.type) << " refused: held by " << hold.owner());
                        return generateErrorResponse(
                            "Held by " + hold.owner() + ": a calibration is measuring the display; try again when it has finished",
                            "HELD", json{{"owner", hold.owner()}, {"left_s", hold.leftS()}});
                    }
                    break;
                }
                default:
                    break;
            }

            // Process JSON command based on type
            switch (parsed_cmd.type) {
                case CommandType::GET_STATUS: {
                    std::string zone_name;
                    if (zone_mapper) {
                        // No lux (display off, sensor demoted, minimal_i2c in MANUAL): report the
                        // zone the loop selected last. Selecting with lux = -1 would move the
                        // mapper to its last zone on every status query.
                        zone_name = current_lux >= 0 ? zone_mapper->getCurrentZoneName(current_lux)
                                                     : zone_mapper->lastZoneName();
                    } else {
                        zone_name = "simple";
                    }

                    // Convert internal OperatingMode to string for status response
                    std::string mode_str;
                    als_dimmer::OperatingMode current_mode = state_mgr.getMode();
                    switch (current_mode) {
                        case als_dimmer::OperatingMode::AUTO:
                            mode_str = "auto";
                            break;
                        case als_dimmer::OperatingMode::MANUAL:
                            mode_str = "manual";
                            break;
                        case als_dimmer::OperatingMode::MANUAL_TEMPORARY:
                            mode_str = "manual_temporary";
                            break;
                    }

                    bool calibrated = b2n_lut.is_loaded();
                    double nits = 0.0;
                    if (calibrated) {
                        bool clamped_unused = false;
                        nits = b2n_lut.pctToNits(static_cast<double>(current_brightness),
                                                 clamped_unused);
                        // Apply thermal correction so the reported nits matches
                        // what a colorimeter would actually measure right now.
                        // factor() returns 1.0 when thermal compensation is
                        // disabled or has no temp reading - so when the feature
                        // is off, this multiplication is a no-op and behavior
                        // is bit-identical to before the feature was added.
                        nits *= thermal.factor();
                        // LED gain of the active LD profile (the table is swept at nits_gain_ref)
                        if (ld_profile) nits *= ld_profile->nitsFactor();
                    }

                    bool thermal_has_reading = thermal.hasReading();
                    // Additive fields for status clients: the thermal limiter (when enabled) and
                    // the privacy light (always; "available": false where the display has none,
                    // and absent from older daemons, so a UI shows its slider only when true).
                    json status_extra = json::object();
                    if (thermal_limit.enabled()) {
                        status_extra["backlight_temp_c"] = thermal_has_reading ? json(thermal.lastTempC()) : json(nullptr);
                        status_extra["thermal_limit_percent"] = thermal_limit.factorPercent();
                        status_extra["thermal_limiting"] = thermal_limit.factorPercent() < 100 ||
                                                           thermal_limit.boostSuppressed();
                    }
                    addLuxAge(status_extra, lux_age_ms);
                    status_extra["calibration_source"] = b2n_lut.is_loaded() ? json(b2n_lut.provenance()) : json(nullptr);
                    status_extra["privacy"] = privacy.status();
                    status_extra["privacy_mode"] = privacy_mode.status();
                    status_extra["held"] = hold.status();
                    return generateStatusResponse(
                        mode_str,
                        current_brightness,
                        current_lux,
                        zone_name,
                        sensor_available ? "available" : "unavailable",
                        calibrated,
                        nits,
                        thermal.isEnabled(),
                        thermal_has_reading,
                        thermal_has_reading ? thermal.lastTempC() : 0.0,
                        thermal_has_reading ? thermal.factor() : 1.0,
                        // The backlight temperature is also read when only the thermal limiter
                        // uses it (no compensation table): it is reported, with the limit, here too.
                        status_extra
                    );
                }

                case CommandType::SET_MODE: {
                    if (!parsed_cmd.params.contains("mode")) {
                        return generateErrorResponse("Missing 'mode' parameter", "INVALID_PARAMS");
                    }

                    std::string mode_str = parsed_cmd.params["mode"].get<std::string>();
                    if (mode_str == "manual_temporary") {
                        return generateErrorResponse(
                            "MANUAL_TEMPORARY is managed automatically; clients may only request 'auto' or 'manual'",
                            "INVALID_PARAMS");
                    }
                    if (mode_str != "auto" && mode_str != "manual") {
                        return generateErrorResponse("Mode must be 'auto' or 'manual'", "INVALID_PARAMS");
                    }
                    if (mode_str == "auto" && !sensor_available) {
                        return generateErrorResponse(
                            "Cannot switch to AUTO mode: ALS sensor unavailable",
                            "SENSOR_UNAVAILABLE");
                    }

                    // When switching to MANUAL mode, preserve current brightness
                    // to avoid jarring brightness jumps (smooth handover of control)
                    if (mode_str == "manual") {
                        state_mgr.setManualBrightness(current_brightness);
                        LOG_DEBUG("main", "Preserving current brightness " << current_brightness << "% for MANUAL mode");
                    }

                    auto new_mode = als_dimmer::StateManager::stringToMode(mode_str);
                    state_mgr.setMode(new_mode);
                    state_mgr.save();
                    LOG_INFO("main", "Mode set to: " << mode_str << " (JSON)");
                    notifier.emitModeChanged(mode_str);

                    json data;
                    data["mode"] = mode_str;
                    return generateResponse(ResponseStatus::SUCCESS,
                                           "Mode set successfully", data);
                }

                case CommandType::SET_BRIGHTNESS: {
                    if (!parsed_cmd.params.contains("brightness")) {
                        return generateErrorResponse("Missing 'brightness' parameter", "INVALID_PARAMS");
                    }

                    int brightness = parsed_cmd.params["brightness"].get<int>();
                    if (brightness < 0 || brightness > 100) {
                        return generateErrorResponse("Brightness must be 0-100", "INVALID_PARAMS");
                    }

                    state_mgr.setManualBrightness(brightness);

                    // Set override tracking flags for CSV logging
                    manual_override_occurred = true;
                    manual_override_type = "set_brightness";

                    // If in AUTO mode, switch to MANUAL_TEMPORARY
                    if (state_mgr.getMode() == als_dimmer::OperatingMode::AUTO) {
                        state_mgr.setMode(als_dimmer::OperatingMode::MANUAL_TEMPORARY);
                        manual_temp_start = std::chrono::steady_clock::now();
                        LOG_INFO("main", "Switched to MANUAL_TEMPORARY mode (JSON)");
                        notifier.emitModeChanged("manual_temporary");
                    } else if (state_mgr.getMode() == als_dimmer::OperatingMode::MANUAL_TEMPORARY) {
                        manual_temp_start = std::chrono::steady_clock::now();
                    }
                    notifier.emitBrightnessChanged(brightness);
                    state_mgr.save();

                    json data;
                    data["brightness"] = brightness;
                    return generateResponse(ResponseStatus::SUCCESS,
                                           "Brightness set successfully", data);
                }

                case CommandType::ADJUST_BRIGHTNESS: {
                    if (!parsed_cmd.params.contains("delta")) {
                        return generateErrorResponse("Missing 'delta' parameter", "INVALID_PARAMS");
                    }

                    int delta = parsed_cmd.params["delta"].get<int>();
                    int current = state_mgr.getManualBrightness();
                    int new_brightness = std::max(0, std::min(100, current + delta));

                    state_mgr.setManualBrightness(new_brightness);

                    // Set override tracking flags for CSV logging
                    manual_override_occurred = true;
                    manual_override_type = "adjust_brightness";

                    if (state_mgr.getMode() == als_dimmer::OperatingMode::AUTO) {
                        state_mgr.setMode(als_dimmer::OperatingMode::MANUAL_TEMPORARY);
                        manual_temp_start = std::chrono::steady_clock::now();
                        notifier.emitModeChanged("manual_temporary");
                    } else if (state_mgr.getMode() == als_dimmer::OperatingMode::MANUAL_TEMPORARY) {
                        manual_temp_start = std::chrono::steady_clock::now();
                    }
                    notifier.emitBrightnessChanged(new_brightness);
                    state_mgr.save();

                    json data;
                    data["brightness"] = new_brightness;
                    data["delta"] = delta;
                    return generateResponse(ResponseStatus::SUCCESS,
                                           "Brightness adjusted successfully", data);
                }

                case CommandType::GET_CONFIG: {
                    // Return current configuration
                    json data;
                    data["mode"] = als_dimmer::StateManager::modeToString(state_mgr.getMode());
                    data["manual_brightness"] = state_mgr.getManualBrightness();
                    data["last_auto_brightness"] = state_mgr.getLastAutoBrightness();
                    data["output_type"] = output_type;
                    data["calibrated"] = b2n_lut.is_loaded();
                    if (b2n_lut.is_loaded()) {
                        // LUT-intrinsic min/max - constant for the panel,
                        // does NOT vary with thermal compensation. Slider
                        // UIs reading this can rely on a stable range.
                        data["calibration_min_nits"] = b2n_lut.min_nits();
                        data["calibration_max_nits"] = b2n_lut.max_nits();
                        if (!b2n_lut.label().empty()) {
                            data["calibration_label"] = b2n_lut.label();
                        }
                    }
                    // Thermal-compensation diagnostics (additive).
                    data["thermal_enabled"] = thermal.isEnabled();
                    if (thermal.isEnabled()) {
                        data["thermal_reference_temp_c"] = thermal.referenceTempC();
                        data["thermal_factor_min"] = thermal.minFactor();
                        data["thermal_factor_max"] = thermal.maxFactor();
                        if (!thermal.label().empty()) {
                            data["thermal_label"] = thermal.label();
                        }
                    }
                    return generateConfigResponse(data);
                }

                case CommandType::GET_CALIBRATION_INFO: {
                    json data;
                    data["calibrated"] = b2n_lut.is_loaded();
                    if (b2n_lut.is_loaded()) {
                        // LUT-intrinsic values - constant for the panel.
                        data["min_nits"] = b2n_lut.min_nits();
                        data["max_nits"] = b2n_lut.max_nits();
                        data["label"] = b2n_lut.label();
                        data["output_type"] = b2n_lut.output_type_tag();
                        data["row_count"] = static_cast<int>(b2n_lut.row_count());
                        // Where the table came from: only "measured" is this unit's calibration.
                        data["calibration_source"] = b2n_lut.provenance();
                        data["calibration_unit"] = b2n_lut.unit().empty() ? json(nullptr) : json(b2n_lut.unit());
                        data["calibration_timestamp"] = b2n_lut.timestamp().empty() ? json(nullptr) : json(b2n_lut.timestamp());
                        // Which file: the measured one (calibrations/measured/) or the reference.
                        data["table_path"] = b2n_lut.source_path();
                        data["table_measured_file"] = b2n_lut.source_path().find("/measured/") != std::string::npos;
                    } else {
                        data["calibration_source"] = nullptr;
                        data["calibration_unit"] = nullptr;
                        data["calibration_timestamp"] = nullptr;
                        data["min_nits"] = nullptr;
                        data["max_nits"] = nullptr;
                        data["label"] = "";
                        data["output_type"] = "";
                        data["row_count"] = 0;
                    }
                    // Thermal-compensation diagnostics (additive). Old clients
                    // that don't read these keys are unaffected.
                    data["thermal_enabled"] = thermal.isEnabled();
                    if (thermal.isEnabled()) {
                        data["thermal_label"] = thermal.label();
                        data["thermal_reference_temp_c"] = thermal.referenceTempC();
                        data["thermal_factor_min"] = thermal.minFactor();
                        data["thermal_factor_max"] = thermal.maxFactor();
                        data["thermal_row_count"] = static_cast<int>(thermal.rowCount());
                        data["thermal_source"] = thermal.provenance();
                        data["thermal_unit"] = thermal.unit().empty() ? json(nullptr) : json(thermal.unit());
                        data["thermal_timestamp"] = thermal.generatedAt().empty() ? json(nullptr) : json(thermal.generatedAt());
                        if (thermal.hasReading()) {
                            data["backlight_temp_c"] = thermal.lastTempC();
                            data["thermal_factor"] = thermal.factor();
                        } else {
                            data["backlight_temp_c"] = nullptr;
                            data["thermal_factor"] = nullptr;
                        }
                    }
                    return generateResponse(ResponseStatus::SUCCESS,
                                          "Calibration info retrieved", data);
                }

                case CommandType::GET_ABSOLUTE_BRIGHTNESS: {
                    json data;
                    data["brightness_pct"] = current_brightness;
                    data["calibrated"] = b2n_lut.is_loaded();
                    data["calibration_source"] = b2n_lut.is_loaded() ? json(b2n_lut.provenance()) : json(nullptr);
                    if (b2n_lut.is_loaded()) {
                        bool clamped_unused = false;
                        double nits = b2n_lut.pctToNits(static_cast<double>(current_brightness),
                                                       clamped_unused);
                        // Apply thermal correction. factor() is 1.0 when
                        // thermal compensation is disabled, so this is a
                        // no-op for unaffected configs.
                        data["nits"] = nits * thermal.factor() * (ld_profile ? ld_profile->nitsFactor() : 1.0);
                    } else {
                        data["nits"] = nullptr;
                    }
                    return generateResponse(ResponseStatus::SUCCESS,
                                          "Absolute brightness retrieved",
                                          data);
                }

                case CommandType::SET_ABSOLUTE_BRIGHTNESS: {
                    if (!b2n_lut.is_loaded()) {
                        return generateErrorResponse(
                            "Calibration table not loaded; cannot map nits to brightness",
                            "CALIBRATION_NOT_LOADED");
                    }
                    if (!parsed_cmd.params.contains("nits")) {
                        return generateErrorResponse("Missing 'nits' parameter", "INVALID_PARAMS");
                    }
                    double target_nits = parsed_cmd.params["nits"].get<double>();
                    if (target_nits < 0.0) {
                        return generateErrorResponse("nits must be >= 0", "INVALID_PARAMS");
                    }

                    // Inverse-thermal-correct the target before LUT lookup so
                    // the brightness % we choose is the one that produces the
                    // user-requested nits AT THE CURRENT TEMPERATURE. When
                    // thermal compensation is disabled, factor() == 1.0 and
                    // this is a no-op vs prior behavior.
                    double tc_factor = thermal.factor() * (ld_profile ? ld_profile->nitsFactor() : 1.0);
                    double scaled_target = (tc_factor > 0.0)
                                            ? target_nits / tc_factor
                                            : target_nits;
                    bool clamped = false;
                    double pct = b2n_lut.nitsToPct(scaled_target, clamped);
                    int brightness = std::max(0, std::min(100, static_cast<int>(pct + 0.5)));
                    bool actual_clamped_unused = false;
                    double actual_nits = b2n_lut.pctToNits(static_cast<double>(brightness),
                                                          actual_clamped_unused)
                                         * tc_factor;

                    state_mgr.setManualBrightness(brightness);
                    manual_override_occurred = true;
                    manual_override_type = "set_absolute_brightness";

                    if (state_mgr.getMode() == als_dimmer::OperatingMode::AUTO) {
                        state_mgr.setMode(als_dimmer::OperatingMode::MANUAL_TEMPORARY);
                        manual_temp_start = std::chrono::steady_clock::now();
                        notifier.emitModeChanged("manual_temporary");
                    } else if (state_mgr.getMode() == als_dimmer::OperatingMode::MANUAL_TEMPORARY) {
                        manual_temp_start = std::chrono::steady_clock::now();
                    }
                    notifier.emitBrightnessChanged(brightness);
                    state_mgr.save();

                    json data;
                    data["brightness_pct"] = brightness;
                    data["target_nits"] = target_nits;
                    data["actual_nits"] = actual_nits;
                    data["clamped"] = clamped;
                    return generateResponse(ResponseStatus::SUCCESS,
                                          clamped ? "Absolute brightness set (clamped to LUT range)"
                                                  : "Absolute brightness set successfully",
                                          data);
                }

                case CommandType::GET_LD_STATUS: {
                    json data;
                    if (ld_profile) {
                        data["ld"] = ld_profile->status();
                    } else {
                        data["ld"] = {{"available", false}};
                    }
                    data["thermal_limit"] = thermal_limit.status(thermal);
                    return generateResponse(ResponseStatus::SUCCESS, "LD status", data);
                }

                case CommandType::SET_LD_DYNAMIC: {
                    if (!parsed_cmd.params.contains("enabled") || !parsed_cmd.params["enabled"].is_boolean()) {
                        return generateErrorResponse("set_ld_dynamic needs params.enabled (bool)",
                                                     "INVALID_PARAMS");
                    }
                    if (!ld_profile || !ld_profile->available()) {
                        return generateErrorResponse("local-dimming profiles not available on this display",
                                                     "NOT_AVAILABLE");
                    }
                    const bool en = parsed_cmd.params["enabled"].get<bool>();
                    ld_profile->setDynamicEnabled(en);
                    state_mgr.setLdDynamicEnabled(en);
                    state_mgr.save();
                    json data;
                    data["ld"] = ld_profile->status();
                    return generateResponse(ResponseStatus::SUCCESS,
                                            en ? "Dynamic local dimming on" : "Dynamic local dimming off", data);
                }

                case CommandType::GET_PRIVACY_STATUS: {
                    json data;
                    data["privacy"] = privacy.status();
                    return generateResponse(ResponseStatus::SUCCESS, "Privacy status", data);
                }

                case CommandType::SET_PRIVACY_LEVEL: {
                    // {"level": 0..100} or {"delta": +/-N} (a step from the held level, clamped:
                    // one request, so two quick key presses cannot race)
                    const json& p = parsed_cmd.params;
                    const bool has_level = p.contains("level") && p["level"].is_number_integer();
                    const bool has_delta = p.contains("delta") && p["delta"].is_number_integer();
                    if (has_level == has_delta) {
                        return generateErrorResponse("set_privacy_level needs params.level (0..100) or "
                                                     "params.delta (+/-N)", "INVALID_PARAMS");
                    }
                    if (!privacy.available()) {
                        return generateErrorResponse("no privacy light on this display", "NOT_AVAILABLE");
                    }
                    int level = has_level ? p["level"].get<int>() : privacy.desired() + p["delta"].get<int>();
                    if (has_delta) {
                        level = std::max(0, std::min(100, level));
                    }
                    if (level < 0 || level > 100) {
                        return generateErrorResponse("privacy level must be 0..100", "INVALID_PARAMS");
                    }
                    // persist=false while a slider is being dragged: the level is applied at
                    // once but the state file (fsync'd to /data) is written on release only.
                    const bool persist = !p.contains("persist") || !p["persist"].is_boolean() ||
                                         p["persist"].get<bool>();
                    const bool took = privacy.apply(level);
                    state_mgr.setPrivacyLevel(level);
                    if (persist) {
                        state_mgr.save();
                    }
                    json data;
                    data["privacy"] = privacy.status();
                    return generateResponse(ResponseStatus::SUCCESS,
                                            took ? "Privacy level set" : "Privacy level saved; the display did not take it yet",
                                            data);
                }

                case CommandType::GET_PRIVACY_MODE: {
                    json data;
                    data["privacy_mode"] = privacy_mode.status();
                    return generateResponse(ResponseStatus::SUCCESS, "Privacy mode status", data);
                }

                case CommandType::SET_PRIVACY_MODE: {
                    // {"enabled": true/false} or {"toggle": true}
                    const json& p = parsed_cmd.params;
                    const bool has_enabled = p.contains("enabled") && p["enabled"].is_boolean();
                    const bool toggle = p.contains("toggle") && p["toggle"].is_boolean() &&
                                        p["toggle"].get<bool>();
                    if (has_enabled == toggle) {
                        return generateErrorResponse("set_privacy_mode needs params.enabled (true/false) "
                                                     "or params.toggle (true)", "INVALID_PARAMS");
                    }
                    if (!privacy_mode.available()) {
                        return generateErrorResponse("this display's FPGA image has no privacy drive",
                                                     "NOT_AVAILABLE");
                    }
                    const bool on = toggle ? !privacy_mode.desired() : p["enabled"].get<bool>();
                    const bool took = privacy_mode.apply(on);
                    state_mgr.setPrivacyMode(on);
                    state_mgr.save();
                    json data;
                    data["privacy_mode"] = privacy_mode.status();
                    return generateResponse(ResponseStatus::SUCCESS,
                                            took ? (on ? "Privacy on" : "Privacy off")
                                                 : "Privacy saved; the FPGA did not take it yet",
                                            data);
                }

                case CommandType::HOLD: {
                    const json& pp = parsed_cmd.params;
                    const std::string owner = pp.contains("owner") && pp["owner"].is_string() ? pp["owner"].get<std::string>() : "";
                    const int lease = pp.contains("lease_s") && pp["lease_s"].is_number_integer()
                                          ? pp["lease_s"].get<int>() : als_dimmer::CommandHold::kDefaultLeaseS;
                    const std::string tok = pp.contains("token") && pp["token"].is_string() ? pp["token"].get<std::string>() : "";
                    const bool renew = !tok.empty();
                    auto r = hold.hold(owner, lease, tok);
                    if (!r.ok) {
                        json extra = json::object();
                        if (r.error_code == "HELD") extra = json{{"owner", hold.owner()}, {"left_s", hold.leftS()}};
                        return generateErrorResponse(r.message, r.error_code, extra);
                    }
                    if (!renew)
                        LOG_INFO("main", "Brightness hold taken by " << owner << " (lease " << lease << " s)");
                    json data;
                    data["token"] = hold.token();
                    data["owner"] = hold.owner();
                    data["lease_s"] = lease;
                    data["left_s"] = hold.leftS();
                    return generateResponse(ResponseStatus::SUCCESS, renew ? "Hold renewed" : "Hold taken", data);
                }

                case CommandType::RELEASE: {
                    const json& pp = parsed_cmd.params;
                    const std::string tok = pp.contains("token") && pp["token"].is_string() ? pp["token"].get<std::string>() : "";
                    const std::string owner = hold.owner();
                    if (!hold.release(tok))
                        return generateErrorResponse("No such hold (it has ended already)", "HOLD_LOST");
                    LOG_INFO("main", "Brightness hold released by " << owner);
                    return generateResponse(ResponseStatus::SUCCESS, "Hold released", json::object());
                }

                case CommandType::UNKNOWN:
                default:
                    return generateErrorResponse("Unknown command type", "UNKNOWN_COMMAND");
            }

        } catch (const json::parse_error& e) {
            return generateErrorResponse(
                std::string("JSON parse error: ") + e.what(), "PARSE_ERROR");
        } catch (const std::exception& e) {
            return generateErrorResponse(
                std::string("Internal error: ") + e.what(), "INTERNAL_ERROR");
        }
    }

    // Non-JSON command - return error
    return generateErrorResponse(
        "Invalid command format. Only JSON protocol is supported. "
        "Please send commands in JSON format starting with '{'",
        "INVALID_FORMAT");
}

int main(int argc, char* argv[]) {
    std::string config_file;
    std::string log_level_override;
    std::string csv_file;
    bool foreground = false;
    (void)foreground;

    // Parse command line arguments
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--config" && i + 1 < argc) {
            config_file = argv[++i];
        } else if (arg == "--log-level" && i + 1 < argc) {
            log_level_override = argv[++i];
        } else if (arg == "--csvlog" && i + 1 < argc) {
            csv_file = argv[++i];
        } else if (arg == "--foreground") {
            foreground = true;
        } else if (arg == "--help") {
            printUsage(argv[0]);
            return 0;
        } else {
            std::cerr << "Unknown option: " << arg << "\n";
            printUsage(argv[0]);
            return 1;
        }
    }

    if (config_file.empty()) {
        std::cerr << "Error: --config is required\n\n";
        printUsage(argv[0]);
        return 1;
    }

    // Load configuration
    als_dimmer::Config config;
    try {
        config = als_dimmer::Config::loadFromFile(config_file);
    } catch (const als_dimmer::ConfigError& e) {
        std::cerr << "Configuration error: " << e.what() << "\n";
        return 1;
    }

    // Initialize logger (command-line overrides config file)
    std::string log_level_str = log_level_override.empty() ? config.control.log_level : log_level_override;
    als_dimmer::Logger::getInstance().setLevel(als_dimmer::Logger::stringToLevel(log_level_str));

    LOG_INFO("main", "ALS-Dimmer starting (log level: " << log_level_str << ")");
    LOG_INFO("main", "Configuration loaded from " << config_file);

    // Initialize zone mapper (if zones are configured)
    std::unique_ptr<als_dimmer::ZoneMapper> zone_mapper;
    if (!config.zones.empty()) {
        try {
            zone_mapper = std::make_unique<als_dimmer::ZoneMapper>(
                config.zones, config.control.hysteresis_percent);
            LOG_INFO("main", "Zone mapper initialized with " << config.zones.size() << " zones"
                     << " (hysteresis: " << config.control.hysteresis_percent << "%)");
        } catch (const std::exception& e) {
            LOG_ERROR("main", "Failed to initialize zone mapper: " << e.what());
            return 1;
        }
    } else {
        LOG_INFO("main", "No zones configured, using simple linear mapping");
    }

    // Initialize brightness controller for smooth transitions
    als_dimmer::BrightnessController brightness_ctrl;
    LOG_DEBUG("main", "Brightness controller initialized (smooth transitions enabled)");

    // Initialize state manager
    als_dimmer::StateManager state_mgr(config.control.state_file);
    state_mgr.load();

    // display-hub transport (hub_client.hpp): one client for each thread that talks to the
    // display (review R5), the main loop and the thermal poll thread. Null = direct I2C.
    std::unique_ptr<als_dimmer::HubClient> hub_main_client, hub_thermal_client;
    setupDisplayHub(config, hub_main_client, hub_thermal_client);
    als_dimmer::HubClient* hub_main = hub_main_client.get();
    als_dimmer::HubClient* hub_thermal = hub_thermal_client.get();

    // Create sensor. If init fails (no hardware, wrong bus, etc.), fall back to
    // a NullSensor and force MANUAL mode so the daemon stays usable as a
    // slider-controlled brightness service.
    bool sensor_available = false;
    // A failed init is retried from the control loop (sensor_retry_*): after a cold power-up the
    // FPGA-hosted ALS (fpga_opti4001*) can answer only after the daemon has started. The mode the
    // user had saved is restored when the sensor comes back (restore_mode, see the loop).
    als_dimmer::OperatingMode restore_mode = state_mgr.getMode();   // the mode to return to when the sensor is back
    bool sensor_retry = false;
    int fallback_manual_brightness = -1;
    auto sensor = createSensor(config, hub_main);
    if (sensor && sensor->init()) {
        sensor_available = true;
        LOG_INFO("main", "Sensor initialized: " << sensor->getType());
    } else {
        if (config.sensor.type == "null") {
            LOG_INFO("main", "sensor.type=null; running in MANUAL-only mode (external control via socket)");
        } else {
            LOG_WARN("main", "Sensor init failed; running in MANUAL-only mode (slider control), retrying the sensor");
            sensor_retry = true;
        }
        sensor = std::make_unique<als_dimmer::NullSensor>();
        sensor->init();  // no-op, but keeps interface contract clean
        // Force MANUAL mode and ensure manual_brightness is sane.
        state_mgr.setMode(als_dimmer::OperatingMode::MANUAL);
        if (state_mgr.getManualBrightness() <= 0) {
            state_mgr.setManualBrightness(config.control.fallback_brightness);
        }
        fallback_manual_brightness = state_mgr.getManualBrightness();
    }

    // Create output
    auto output = createOutput(config, hub_main);
    if (!output || !output->init()) {
        LOG_ERROR("main", "Failed to initialize output");
        return 1;
    }
    LOG_INFO("main", "Output initialized: " << output->getType());
    // White-point boot restore - MUTUALLY EXCLUSIVE new-vs-legacy selection by
    // hardware probe. White point lives ONLY on the new slave's wp_adjust block
    // (0x1E, page 3); the legacy 0x1D slave carries NO wp_adjust mirror. A
    // pixelpipe display has both slaves (wp_adjust on 0x1E + the legacy 0x1D
    // control slave); a legacy display has only 0x1D. So: try wp_adjust first -
    // if its ID answers on 0x1E (Present) it owns white point and we SKIP the
    // legacy wpx/wpy/wpz replay; if absent (only-0x1D / non-pixelpipe display, or
    // wp_adjust not opted in) we fall back to the legacy replay (unchanged). Both
    // paths are fail-soft.
    const auto wp_status = als_dimmer::restoreWpAdjustCalibration(
        config.white_point_calibration.wp_adjust, config.output.device, hub_main);
    if (wp_status == als_dimmer::WpAdjustRestoreStatus::NotPresent) {
        restoreWhitePointCalibration(*output, config.white_point_calibration);
    } else {
        LOG_INFO("main", "wp_adjust white-point block present on the FPGA new "
                 "slave; skipping legacy wpx/wpy/wpz restore");
    }

    // Day/night local-dimming profile (pixelpipe FPGA, opt-in): the detected lux zone selects
    // the LD alpha / boost / PC registers on the new slave (ld_profile.hpp).
    std::unique_ptr<als_dimmer::LdProfileController> ld_profile;
    if (config.ld_profiles.enabled) {
        ld_profile = std::make_unique<als_dimmer::LdProfileController>(config.ld_profiles,
                                                                       config.output.device,
                                                                       hub_main);
        ld_profile->setDynamicEnabled(state_mgr.getLdDynamicEnabled());
    }

    // Load brightness->nits calibration table (optional). Daemon runs identically
    // when this is absent or fails to load - just without absolute-brightness API.
    als_dimmer::BrightnessToNitsLut b2n_lut;
    if (config.brightness_to_nits.enabled && !config.brightness_to_nits.sweep_table.empty()) {
        // A measured table (calibrations/measured/<name>, written by the calibration sweep) wins
        // over the shipped reference table of the same name; an unreadable one falls back.
        const std::string& ref_table = config.brightness_to_nits.sweep_table;
        const std::string table = als_dimmer::tableToLoad(ref_table);
        bool loaded = b2n_lut.loadFromFile(table);
        if (!loaded && table != ref_table) {
            LOG_WARN("main", "Measured table " << table << " did not load; using the reference table " << ref_table);
            loaded = b2n_lut.loadFromFile(ref_table);
        }
        if (loaded) {
            // Warn (not fail) if the sweep was taken on a different output type.
            const std::string& tag = b2n_lut.output_type_tag();
            if (!tag.empty() && tag != output->getType()) {
                LOG_WARN("main", "Calibration table output_type='" << tag
                         << "' does not match current output.type='" << output->getType()
                         << "' - LUT may be inaccurate. Re-run the sweep.");
            }
        } else {
            LOG_WARN("main", "Calibration enabled but LUT failed to load; "
                     "absolute-brightness API will report uncalibrated.");
        }
    } else {
        LOG_INFO("main", "brightness_to_nits calibration disabled or not configured");
    }

    // Load thermal compensation (optional). Same fail-soft semantics as
    // brightness_to_nits: if anything's wrong, the daemon runs identically
    // to before this feature existed (factor() returns 1.0 always).
    als_dimmer::ThermalCompensation thermal;
    thermal.setHubClient(hub_thermal);   // the poll thread's own client (review R5)
    if (config.thermal_compensation.enabled &&
        !config.thermal_compensation.factor_table.empty()) {
        if (thermal.loadFactorTable(config.thermal_compensation.factor_table)) {
            // Configure direct-I2C source first (if any) so startPolling()
            // can wire up the i2c-primary / command-fallback cascade.
            const auto& i2c = config.thermal_compensation.i2c_temp_source;
            bool i2c_configured = false;
            if (!i2c.device.empty()) {
                try {
                    uint8_t addr = static_cast<uint8_t>(
                        std::stoul(i2c.address, nullptr, 16));
                    uint16_t reg = static_cast<uint16_t>(
                        std::stoul(i2c.register_addr, nullptr, 16));
                    thermal.configureI2cSource(i2c.device, addr, reg, i2c.scale);
                    i2c_configured = true;
                } catch (const std::exception& e) {
                    LOG_WARN("main", "thermal_compensation.i2c_temp_source "
                             "address/register parse failed: " << e.what()
                             << " - direct-I2C source disabled");
                }
            }

            // Polling path. If neither i2c nor command is configured, log
            // a warning - the LUT loaded but compensation can't fire.
            if (i2c_configured ||
                !config.thermal_compensation.temp_command.empty()) {
                thermal.startPolling(config.thermal_compensation.temp_command,
                                     config.thermal_compensation.poll_interval_sec);
            } else {
                LOG_WARN("main", "thermal_compensation.factor_table loaded but "
                         "neither i2c_temp_source nor temp_command is configured "
                         "- polling not started, compensation will not be active");
            }
        } else {
            LOG_WARN("main", "thermal_compensation enabled but factor table "
                     "failed to load; running without thermal correction");
        }
    } else {
        LOG_INFO("main", "thermal_compensation disabled or not configured");
    }

    // Privacy light on the display IOC (privacy_light.hpp): found at run time, holds the saved
    // level (0 % on a fresh unit) and writes it again whenever the MCU has lost it.
    als_dimmer::PrivacyLight privacy(config.privacy_light, hub_main);
    privacy.setDesired(state_mgr.getPrivacyLevel());
    if (!config.privacy_light.enabled) {
        LOG_INFO("main", "Privacy light disabled in the config");
    }

    // Privacy film in the display FPGA (privacy_mode.hpp): 0x1E preferred, 0x1D if that is all
    // that answers; offered on supported images only. Holds the saved choice (OFF on a fresh
    // unit) and writes it again after every FPGA restart.
    als_dimmer::PrivacyMode privacy_mode(config.privacy_mode, hub_main);
    als_dimmer::CommandHold hold;   // the brightness hold (calibration), in memory only
    privacy_mode.setDesired(state_mgr.getPrivacyMode());
    if (!config.privacy_mode.enabled) {
        LOG_INFO("main", "Privacy mode disabled in the config");
    }

    // Thermal limiter: needs temperature readings only. If thermal compensation did not start the
    // poller (no factor table / disabled), start it here from the same temperature source config.
    als_dimmer::ThermalLimiter thermal_limiter(config.thermal_limit,
                                               config.thermal_compensation.poll_interval_sec);
    if (config.thermal_limit.enabled && !thermal.isPolling()) {
        const auto& i2c = config.thermal_compensation.i2c_temp_source;
        bool i2c_configured = false;
        if (!i2c.device.empty()) {
            try {
                thermal.configureI2cSource(i2c.device,
                    static_cast<uint8_t>(std::stoul(i2c.address, nullptr, 16)),
                    static_cast<uint16_t>(std::stoul(i2c.register_addr, nullptr, 16)), i2c.scale);
                i2c_configured = true;
            } catch (const std::exception& e) {
                LOG_WARN("main", "thermal_limit: i2c_temp_source parse failed: " << e.what());
            }
        }
        if (i2c_configured || !config.thermal_compensation.temp_command.empty()) {
            thermal.startPolling(config.thermal_compensation.temp_command,
                                 config.thermal_compensation.poll_interval_sec, false);
        } else {
            LOG_WARN("main", "thermal_limit enabled but thermal_compensation has no i2c_temp_source "
                     "or temp_command: no temperature, no limiting");
        }
    }

    // Initialize control interface (TCP and/or Unix sockets)
    als_dimmer::ControlInterface control(config.control);
    if (!control.start()) {
        LOG_ERROR("main", "Failed to start control interface");
        return 1;
    }

    // Initialize notifier for state change callbacks
    als_dimmer::Notifier notifier(config.notification);
    if (config.notification.enabled && !config.notification.on_change_script.empty()) {
        LOG_INFO("main", "Notification callback enabled: " << config.notification.on_change_script);
    }

    // Initialize CSV logger if requested
    std::unique_ptr<als_dimmer::CSVLogger> csv_logger;
    if (!csv_file.empty()) {
        csv_logger = std::make_unique<als_dimmer::CSVLogger>(csv_file);
        if (!csv_logger->isOpen()) {
            LOG_ERROR("main", "Failed to open CSV log file, continuing without CSV logging");
            csv_logger.reset();
        } else {
            LOG_INFO("main", "CSV logging enabled to: " << csv_file);
        }
    }

    // Restore initial brightness based on saved state
    if (state_mgr.getMode() == als_dimmer::OperatingMode::MANUAL) {
        output->setBrightness(state_mgr.getManualBrightness());
        LOG_INFO("main", "Restored MANUAL mode at " << state_mgr.getManualBrightness() << "%");
    } else {
        // AUTO or MANUAL_TEMPORARY -> start in AUTO
        if (state_mgr.getMode() == als_dimmer::OperatingMode::MANUAL_TEMPORARY) {
            state_mgr.setMode(als_dimmer::OperatingMode::AUTO);
            LOG_INFO("main", "MANUAL_TEMPORARY doesn't persist, starting in AUTO mode");
        }
    }

    // Register signal handlers for clean shutdown
    std::signal(SIGTERM, signalHandler);
    std::signal(SIGINT, signalHandler);

    // Main control loop
    LOG_INFO("main", "Starting control loop (update interval: " << config.control.update_interval_ms << " ms)");
    LOG_INFO("main", "TCP control available on " << config.control.listen_address << ":" << config.control.listen_port);

    auto loop_start = std::chrono::steady_clock::now();
    auto manual_temp_start = std::chrono::steady_clock::now();
    auto last_sensor_healthy_time = std::chrono::steady_clock::now();
    // Retry schedule for a failed sensor init / LD-profile probe: every 5 s for the first 2 minutes,
    // then every 60 s (a rig without the sensor fitted only costs one I2C read a minute).
    auto next_retry = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    int retry_count = 0;
    float current_lux = 0.0f;
    bool lux_read_failing = false;   // the last lux read failed (display off or unreachable)
    // When the sensor last gave a valid lux: get_status's lux_age_ms. A client (the USB bridge's
    // lux event) sees from it that current_lux is stale: manual mode with minimal_i2c (no reads),
    // or reads failing.
    std::chrono::steady_clock::time_point lux_read_at{};
    bool lux_read_ever = false;
    bool should_exit = false;

    // CSV logging state tracking
    uint64_t iteration_seq = 0;
    int previous_brightness = output->getCurrentBrightness();
    std::string previous_zone_name = "";
    auto csv_start_time = std::chrono::steady_clock::now();

    // Manual override tracking for CSV logging
    bool manual_override_occurred = false;
    std::string manual_override_type = "";

    // Privacy state for the on_change_script (Stream Deck keys): the held choice, whoever set it
    // (a key, disp-settings) and whatever re-applied it. The notifier drops repeats.
    auto emitPrivacy = [&]() {
        notifier.emitPrivacyChanged(!privacy_mode.available() ? "unavailable"
                                    : (privacy_mode.desired() ? "on" : "off"));
        notifier.emitPrivacyLevelChanged(!privacy.available() ? "unavailable"
                                         : std::to_string(privacy.desired()));
    };

    // Answer queued control commands. Runs at the top of every loop pass and, between passes,
    // every 10 ms of the update-interval sleep, so a client waits ~10 ms instead of up to a whole
    // interval (500 ms); the control loop itself keeps its rhythm.
    auto drainCommands = [&]() {
        while (control.hasCommand()) {
            als_dimmer::QueuedCommand queued = control.getNextCommand();

            const int64_t lux_age_ms = lux_read_ever
                ? std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - lux_read_at).count()
                : -1;
            std::string response = processCommand(queued.command, state_mgr, control, current_lux, lux_age_ms,
                                                  output->getCurrentBrightness(), manual_temp_start,
                                                  zone_mapper.get(),
                                                  manual_override_occurred, manual_override_type,
                                                  notifier, sensor_available,
                                                  b2n_lut, output->getType(),
                                                  thermal, ld_profile.get(), thermal_limiter,
                                                  privacy, privacy_mode, hold);
            control.sendResponseTo(queued.client_fd, response);
            if (queued.close_after_response && queued.client_fd >= 0) {
                close(queued.client_fd);
            }

            if (queued.command == "SHUTDOWN") {
                should_exit = true;
                break;
            }
        }
        emitPrivacy();
    };

    while (!should_exit && !g_shutdown_requested.load()) {
        // Privacy light: find it / re-assert the level (I2C only when a check is due)
        privacy.poll();
        privacy_mode.poll();
        emitPrivacy();

        // The display came back (power cycle, link loss): the FPGA restarted at its power-up
        // backlight while the output's skip-if-unchanged cache still holds our level, so in a
        // steady MANUAL or AUTO level nothing would write it again. Three signs, whichever the
        // configuration has: the privacy register answers again, the lux read works again
        // (below), a local-dimming register is found changed (below).
        if (privacy_mode.takeBackOnline()) {
            LOG_INFO("main", "Display is back (FPGA answers again); rewriting the backlight");
            output->forceNextWrite();
        }

        // Process TCP commands
        drainCommands();

        // Check for auto-resume from MANUAL_TEMPORARY (skip when sensor is unavailable)
        if (sensor_available &&
            state_mgr.getMode() == als_dimmer::OperatingMode::MANUAL_TEMPORARY) {
            auto now = std::chrono::steady_clock::now();
            auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(now - manual_temp_start).count();

            if (elapsed >= config.control.auto_resume_timeout_sec) {
                LOG_INFO("main", "Auto-resuming AUTO mode (timeout expired)");
                state_mgr.setMode(als_dimmer::OperatingMode::AUTO);
                notifier.emitModeChanged("auto");
            }
        }

        // Retry what failed at startup (cold power-up: the FPGA can answer I2C only after the daemon
        // has started) or what the sensor watchdog demoted.
        if ((sensor_retry || (ld_profile && ld_profile->probeFailed())) &&
            std::chrono::steady_clock::now() >= next_retry) {
            ++retry_count;
            next_retry = std::chrono::steady_clock::now() + std::chrono::seconds(retry_count < 24 ? 5 : 60);
            if (ld_profile && ld_profile->probeFailed()) {
                ld_profile->retryProbe();
            }
            if (sensor_retry) {
                auto fresh = createSensor(config, hub_main);
                // init() plus one healthy reading (a sensor whose init cannot fail, e.g. "file", would
                // otherwise flap between recovered and demoted)
                if (fresh && fresh->init() && (fresh->readLux(), fresh->isHealthy())) {
                    sensor = std::move(fresh);
                    sensor_available = true;
                    sensor_retry = false;
                    last_sensor_healthy_time = std::chrono::steady_clock::now();
                    LOG_INFO("main", "Sensor initialized on retry " << retry_count << ": " << sensor->getType());
                    // Back to the saved AUTO mode, unless the user has taken the slider since the fallback.
                    if (restore_mode != als_dimmer::OperatingMode::MANUAL &&
                        state_mgr.getMode() == als_dimmer::OperatingMode::MANUAL &&
                        state_mgr.getManualBrightness() == fallback_manual_brightness) {
                        state_mgr.setMode(als_dimmer::OperatingMode::AUTO);
                        state_mgr.save();
                        notifier.emitModeChanged("auto");
                        LOG_INFO("main", "Restored AUTO mode (the mode in use before the sensor was unavailable)");
                    }
                }
            }
            if (!sensor_retry && !(ld_profile && ld_profile->probeFailed())) retry_count = 0;
        }

        // Read sensor: skip when sensor isn't available, or in MANUAL modes
        // when minimal_i2c is enabled. Otherwise read and feed the watchdog.
        if (sensor_available &&
            (!config.control.minimal_i2c ||
             state_mgr.getMode() == als_dimmer::OperatingMode::AUTO)) {
            current_lux = sensor->readLux();
            if (current_lux >= 0) {
                lux_read_at = std::chrono::steady_clock::now();
                lux_read_ever = true;
            }
            if (current_lux < 0) {
                lux_read_failing = true;
            } else if (lux_read_failing) {
                lux_read_failing = false;
                LOG_INFO("main", "Lux reads work again; rewriting the backlight");
                output->forceNextWrite();
            }

            // Sensor watchdog: if the sensor stays unhealthy long enough,
            // demote to NullSensor + MANUAL so the user keeps control.
            if (sensor->isHealthy()) {
                last_sensor_healthy_time = std::chrono::steady_clock::now();
            } else {
                auto unhealthy_for = std::chrono::duration_cast<std::chrono::seconds>(
                    std::chrono::steady_clock::now() - last_sensor_healthy_time).count();
                if (unhealthy_for >= config.control.sensor_failure_timeout_sec) {
                    LOG_WARN("main", "Sensor unhealthy for " << unhealthy_for
                             << "s; demoting to NullSensor and forcing MANUAL mode");
                    sensor = std::make_unique<als_dimmer::NullSensor>();
                    sensor->init();
                    sensor_available = false;
                    sensor_retry = true;
                    current_lux = -1.0f;
                    restore_mode = state_mgr.getMode();
                    if (state_mgr.getMode() != als_dimmer::OperatingMode::MANUAL) {
                        if (state_mgr.getManualBrightness() <= 0) {
                            state_mgr.setManualBrightness(config.control.fallback_brightness);
                        }
                        state_mgr.setMode(als_dimmer::OperatingMode::MANUAL);
                        notifier.emitModeChanged("manual");
                    }
                    fallback_manual_brightness = state_mgr.getManualBrightness();
                    state_mgr.save();
                }
            }
        } else if (!sensor_available) {
            current_lux = -1.0f;
        } else {
            // Sensor available but read skipped (minimal_i2c in MANUAL); keep
            // the watchdog timer fresh so it doesn't fire on the next AUTO read.
            last_sensor_healthy_time = std::chrono::steady_clock::now();
        }

        // Thermal limiter (slow; acts once per poll interval), then the LD profile, which follows
        // the ambient zone in every brightness mode ("" = no lux this iteration: keep the zone).
        thermal_limiter.update(thermal);
        if (ld_profile) {
            ld_profile->setBoostSuppressed(thermal_limiter.boostSuppressed());
            ld_profile->update((current_lux >= 0 && zone_mapper)
                                   ? zone_mapper->getCurrentZoneName(current_lux) : std::string());
            if (ld_profile->takeDeviceReset()) {
                LOG_INFO("main", "Local-dimming registers were reset (FPGA restarted); rewriting the backlight");
                output->forceNextWrite();
            }
        }

        // Control logic based on operating mode
        if (state_mgr.getMode() == als_dimmer::OperatingMode::AUTO) {
            if (current_lux >= 0) {
                // Map lux to brightness using zone mapper (or simple mapping as fallback)
                int target_brightness;
                const als_dimmer::Zone* current_zone = nullptr;
                std::string current_zone_name;
                std::string curve_type;

                if (zone_mapper) {
                    target_brightness = zone_mapper->mapLuxToBrightness(current_lux);
                    current_zone = zone_mapper->selectZone(current_lux);
                    current_zone_name = zone_mapper->getCurrentZoneName(current_lux);
                    curve_type = current_zone ? current_zone->curve : "unknown";
                } else {
                    target_brightness = mapLuxToBrightnessSimple(current_lux);
                    current_zone_name = "simple";
                    curve_type = "linear";
                }

                // Thermal limiter: scale the target (not the output) so the smooth transition below
                // walks to the limited level instead of fighting it.
                target_brightness = thermal_limiter.apply(target_brightness);

                // Calculate smooth brightness transition with diagnostics
                int current_brightness = output->getCurrentBrightness();
                auto transition_info = brightness_ctrl.calculateNextBrightnessWithInfo(
                    target_brightness, current_brightness, current_zone);

                // Apply brightness
                output->setBrightness(transition_info.next_brightness);
                state_mgr.setLastAutoBrightness(transition_info.next_brightness);

                // Notify external tools of actual output changes
                notifier.emitBrightnessChanged(transition_info.next_brightness);
                notifier.emitZoneChanged(current_zone_name);

                // CSV logging (AUTO mode)
                if (csv_logger) {
                    auto now = std::chrono::steady_clock::now();
                    double timestamp = std::chrono::duration<double>(now - csv_start_time).count();
                    bool zone_changed = (current_zone_name != previous_zone_name);

                    // Extract time-of-day info for ML
                    auto now_time_t = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
                    std::tm* now_tm = std::localtime(&now_time_t);
                    int hour_of_day = now_tm->tm_hour;  // 0-23
                    int day_of_week = now_tm->tm_wday;  // 0-6 (0=Sunday)

                    als_dimmer::CSVLogger::IterationData log_data;
                    log_data.timestamp = timestamp;
                    log_data.seq = iteration_seq;
                    log_data.lux = current_lux;
                    log_data.sensor_healthy = sensor->isHealthy();
                    log_data.zone_name = current_zone_name;
                    log_data.zone_changed = zone_changed;
                    log_data.curve = curve_type;
                    log_data.target_brightness = target_brightness;
                    log_data.current_brightness = current_brightness;
                    log_data.previous_brightness = previous_brightness;
                    log_data.brightness_change = transition_info.next_brightness - previous_brightness;
                    log_data.error = transition_info.error;
                    log_data.step_category = transition_info.step_category;
                    log_data.step_size = transition_info.step_size;
                    log_data.step_threshold_large = transition_info.step_threshold_large;
                    log_data.step_threshold_small = transition_info.step_threshold_small;
                    log_data.mode = "AUTO";

                    // Manual override tracking
                    log_data.manual_override_event = manual_override_occurred;
                    log_data.auto_target_brightness = target_brightness;  // Same as target in AUTO mode
                    log_data.override_type = manual_override_type;
                    log_data.hour_of_day = hour_of_day;
                    log_data.day_of_week = day_of_week;

                    csv_logger->logIteration(log_data);

                    previous_zone_name = current_zone_name;
                    manual_override_occurred = false;  // Clear flag after logging
                    manual_override_type = "";
                }

                previous_brightness = transition_info.next_brightness;

                // Log with zone name and transition info if available
                if (zone_mapper) {
                    LOG_TRACE("main", "AUTO: Lux=" << current_lux
                              << " Zone=" << current_zone_name
                              << " Target=" << target_brightness << "%"
                              << " Current=" << current_brightness << "%"
                              << " Next=" << transition_info.next_brightness << "%");
                } else {
                    LOG_TRACE("main", "AUTO: Lux=" << current_lux
                              << " Target=" << target_brightness << "%"
                              << " Next=" << transition_info.next_brightness << "%");
                }
            }
            iteration_seq++;
        } else {
            // MANUAL or MANUAL_TEMPORARY: use manual brightness
            int manual_brightness = state_mgr.getManualBrightness();
            int current_brightness_before = output->getCurrentBrightness();
            output->setBrightness(thermal_limiter.apply(manual_brightness));
            notifier.emitBrightnessChanged(manual_brightness);

            std::string mode_str = als_dimmer::StateManager::modeToString(state_mgr.getMode());
            LOG_DEBUG("main", mode_str << ": Brightness=" << manual_brightness << "%");

            // CSV logging (MANUAL mode)
            if (csv_logger) {
                // Calculate what AUTO mode WOULD target (even though we're in MANUAL mode)
                int auto_target_brightness = 0;
                std::string zone_name = "manual";
                std::string curve_type = "manual";

                if (current_lux >= 0 && zone_mapper) {
                    auto_target_brightness = zone_mapper->mapLuxToBrightness(current_lux);
                    zone_name = zone_mapper->getCurrentZoneName(current_lux);
                    const als_dimmer::Zone* zone = zone_mapper->selectZone(current_lux);
                    curve_type = zone ? zone->curve : "unknown";
                } else if (current_lux >= 0) {
                    auto_target_brightness = mapLuxToBrightnessSimple(current_lux);
                    zone_name = "simple";
                    curve_type = "linear";
                }

                auto now = std::chrono::steady_clock::now();
                double timestamp = std::chrono::duration<double>(now - csv_start_time).count();

                // Extract time-of-day info for ML
                auto now_time_t = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
                std::tm* now_tm = std::localtime(&now_time_t);
                int hour_of_day = now_tm->tm_hour;  // 0-23
                int day_of_week = now_tm->tm_wday;  // 0-6 (0=Sunday)

                als_dimmer::CSVLogger::IterationData log_data;
                log_data.timestamp = timestamp;
                log_data.seq = iteration_seq;
                log_data.lux = current_lux;
                log_data.sensor_healthy = sensor->isHealthy();
                log_data.zone_name = zone_name;
                log_data.zone_changed = false;
                log_data.curve = curve_type;
                log_data.target_brightness = manual_brightness;  // What user set
                log_data.current_brightness = current_brightness_before;
                log_data.previous_brightness = previous_brightness;
                log_data.brightness_change = manual_brightness - previous_brightness;
                log_data.error = 0;  // No control error in manual mode
                log_data.step_category = "manual";
                log_data.step_size = 0;
                log_data.step_threshold_large = 0;
                log_data.step_threshold_small = 0;
                log_data.mode = mode_str;

                // Manual override tracking - CRITICAL for ML training
                log_data.manual_override_event = manual_override_occurred;
                log_data.auto_target_brightness = auto_target_brightness;  // What AUTO would have calculated
                log_data.override_type = manual_override_type;
                log_data.hour_of_day = hour_of_day;
                log_data.day_of_week = day_of_week;

                csv_logger->logIteration(log_data);

                manual_override_occurred = false;  // Clear flag after logging
                manual_override_type = "";
            }

            previous_brightness = manual_brightness;
            iteration_seq++;
        }

        // Periodic state save (every 60 seconds if dirty)
        auto now = std::chrono::steady_clock::now();
        auto uptime = std::chrono::duration_cast<std::chrono::seconds>(now - loop_start).count();
        if (uptime % 60 == 0 && state_mgr.isDirty()) {
            state_mgr.save();
        }

        // Sleep for the update interval, answering commands as they arrive
        const auto pass_end = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(config.control.update_interval_ms);
        while (!should_exit && !g_shutdown_requested.load() &&
               std::chrono::steady_clock::now() < pass_end) {
            if (control.hasCommand()) {
                drainCommands();
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        }
    }

    // Cleanup
    if (g_shutdown_requested.load()) {
        LOG_INFO("main", "Shutdown signal received, saving state");
    }
    state_mgr.save();
    control.stop();
    // Explicitly join the thermal polling thread before destructors run, so
    // logs are tidy and we don't risk a race against `thermal` going out of
    // scope while it's still polling. The destructor would do the same, but
    // doing it here makes ordering explicit and lets us log a clean message.
    thermal.stopPolling();

    LOG_INFO("main", "Exiting");
    return 0;
}
