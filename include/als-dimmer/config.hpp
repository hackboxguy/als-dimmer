#ifndef ALS_DIMMER_CONFIG_HPP
#define ALS_DIMMER_CONFIG_HPP

#include <map>
#include <string>
#include <vector>
#include <stdexcept>

namespace als_dimmer {

// Configuration structures matching JSON schema

struct SensorConfig {
    std::string type;           // opti4001 | veml7700 | can_als | fpga_opti4001 | fpga_opti4001_lux | fpga_opti4001_sysfs | custom_i2c | file
    std::string device;         // For I2C sensors
    std::string address;        // For I2C sensors (hex string)
    std::string file_path;      // For file sensor and sysfs-based sensors

    // CAN-specific fields
    std::string can_interface;  // e.g., "can0"
    std::string can_id;         // e.g., "0x0A2"
    int timeout_ms = 5000;      // Timeout for considering data stale

    // Calibration/scaling factor for sensor readings
    float scale_factor = 0.64f;  // Legacy fpga_opti4001 raw scale; fpga_opti4001_lux requires 1.0
};

struct OutputConfig {
    std::string type;           // ddcutil | dimmer200 | dimmer800 | dimmer2048 | fpga_sysfs_dimmer | boe_pwm | custom_i2c | can | file
    std::string device;         // For I2C/ddcutil (also: I2C bus for MPQ3367 in boe_pwm)
    int display_number = 0;     // For ddcutil
    std::string address;        // For custom I2C, dimmer200, dimmer800 (also: MPQ3367 I2C addr in boe_pwm)
    std::string file_path;      // For file output and sysfs-based outputs

    // Range configuration - value_range[1] is max hardware value (e.g., {0, 800} for fpga_sysfs_dimmer)
    std::vector<int> value_range = {0, 100};      // Device's native range
    std::vector<int> internal_range = {0, 100};   // Internal range (always 0-100)

    // boe_pwm-specific fields (BOE display backlight via MPQ3367 + Pi PWM)
    std::string pwm_chip = "pwmchip0";
    int pwm_channel = 0;
    int pwm_gpio = 18;
    std::string pwm_alt_func = "a5";
    int period_ns = 500000;             // 2 kHz default
    std::string response_curve;         // Optional CSV path (empty = direct duty mapping)
    bool skip_chip_config = false;      // True if MPQ3367 is already initialized externally

    // i2c_pwm-specific fields (i2c-tiny-usb-pwm or similar I2C-to-PWM device)
    // The primary slave is `address` above (e.g. 0x77 for i2c-tiny-usb-pwm).
    // These are hex strings parsed at init time. value_range[1] is the
    // max native duty value (e.g. 255 for 8-bit).
    std::string i2c_pwm_duty_register   = "0x00";   // typically reg 0x00 = duty
    std::string i2c_pwm_enable_register = "0x01";   // typically reg 0x01 = enable
    int i2c_pwm_enable_value            = 1;
    bool i2c_pwm_skip_enable            = false;    // when true, don't write enable on init

    // qvue-specific fields (QVue projection display MCU behind the 983/988).
    // The MCU dims each of its displays separately; the daemon drives all of
    // them with one level. value_range is the MCU's 12-bit dimming scale.
    std::vector<int> qvue_displays      = {1};      // 1 = main, 2..4 = sub 1..3
    double qvue_response_exponent       = 1.0;      // raw = lo + (hi-lo) * (pct/100)^exp
    bool qvue_off_at_zero               = false;    // 0 % sends raw 0 (backlight off) instead of lo
};

struct StepSizes {
    // Asymmetric step sizes (optimized for human vision adaptation)
    // Brightening is faster (light adaptation: 1-2 min)
    // Dimming is slower (dark adaptation: 20-30 min, safety critical)
    int large_up = 10;
    int medium_up = 4;
    int small_up = 2;

    int large_down = 5;    // 50% slower - safer for entering dark areas
    int medium_down = 2;   // 50% slower
    int small_down = 1;    // 50% slower

    // Legacy symmetric fields (for backward compatibility)
    // If config doesn't specify _up/_down, these are used for both directions
    int large = 10;
    int medium = 4;
    int small = 2;
};

struct ErrorThresholds {
    int large = 30;
    int small = 10;
};

struct Zone {
    std::string name;
    std::vector<float> lux_range;           // [min, max]
    std::vector<int> brightness_range;      // [min, max]
    std::string curve = "linear";           // linear | logarithmic
    StepSizes step_sizes;
    ErrorThresholds error_thresholds;
};

struct TcpSocketConfig {
    bool enabled = true;
    std::string listen_address = "127.0.0.1";
    int listen_port = 9000;
};

struct UnixSocketConfig {
    bool enabled = true;
    std::string path = "/tmp/als-dimmer.sock";
    std::string permissions = "0660";
    std::string owner = "root";
    std::string group = "root";
};

struct ControlConfig {
    // Socket configuration
    TcpSocketConfig tcp_socket;
    UnixSocketConfig unix_socket;

    // Legacy fields (for backward compatibility with old configs)
    std::string listen_address = "127.0.0.1";
    int listen_port = 9000;

    // Control settings
    int update_interval_ms = 500;
    int sensor_error_timeout_sec = 300;
    int sensor_failure_timeout_sec = 30;  // Demote to MANUAL after this many seconds of unhealthy sensor reads
    int fallback_brightness = 50;
    float hysteresis_percent = 0.0f;  // Zone boundary hysteresis (0 = disabled, 5-15 typical)
    std::string state_file = "/var/lib/als-dimmer/state.json";
    int auto_resume_timeout_sec = 60;
    std::string log_level = "info";  // trace | debug | info | warn | error
    bool minimal_i2c = false;  // Skip sensor reads in MANUAL modes to reduce I2C traffic
};

struct NotificationConfig {
    bool enabled = false;
    std::string on_change_script;  // Path to callback script (empty = disabled)
};

struct CalibrationConfig {
    bool enabled = false;
    int sample_duration_sec = 60;
    bool auto_adjust_zones = true;
};

struct BrightnessToNitsConfig {
    bool enabled = false;
    std::string sweep_table;  // Path to CSV produced by tools/als-dimmer-sweep.py
};

// Optional direct-I2C temperature source. When `device` is non-empty the daemon
// reads the temperature register via an I2C_RDWR atomic transaction (no
// subprocess, no PATH dependency). The kernel serializes I2C bus access so
// this coexists safely with any other process reading the same slave, as long
// as everyone uses I2C_RDWR (not legacy split write/read).
//
// Format is hardcoded to F1KM-style for v1: 2-byte register subaddress
// (big-endian on the wire), 2-byte signed int16 response (also big-endian),
// final value = raw * scale. Add fields here if a future platform needs
// different widths or byte orders.
struct I2cTempSourceConfig {
    std::string device;            // e.g. "/dev/i2c-1"
    std::string address;           // hex string like "0x66" (7-bit slave address)
    std::string register_addr;     // hex string like "0x1002" (16-bit subaddress)
    double scale = 0.1;            // raw_int16 * scale = degC (F1KM uses 0.1)
};

struct ThermalCompensationConfig {
    bool enabled = false;
    std::string factor_table;          // Path to CSV produced by tools/thermal-factor.py
    std::string temp_command;          // Optional: shell command printing degC on stdout
    I2cTempSourceConfig i2c_temp_source;  // Optional: direct I2C alternative
    int poll_interval_sec = 30;        // How often to read the temperature
};

// wp_adjust (new-generation pixelpipe FPGA) boot restore. ON by default and
// PANEL-AGNOSTIC: at boot the daemon probes the wp_adjust ID on the new slave
// and, ONLY if it answers, applies whatever wp-cal-v1 profile is at file_path -
// the daemon never needs to know the display size, just what answers on the bus
// and what calibration file is present. A legacy display (only 0x1D) NACKs the
// probe and the daemon falls back to the legacy wpx/wpy/wpz replay; the two are
// mutually exclusive (see main.cpp + restoreWpAdjustCalibration). The probe is
// the real gate (a single harmless ID read on a non-pixelpipe display); set
// enabled=false only to suppress the probe and force the legacy path.
struct WpAdjustCalibrationConfig {
    bool enabled = true;
    // Canonical boot-replay profile: BOTH the disp-tester "D65 Calibration" and
    // "White Point Matching New" apps write their wp-cal-v1 profile here, so boot
    // replay is source-agnostic (whichever the user ran last wins; the profile's
    // own metadata records which method). Independent of the legacy wpx/wpy/wpz
    // file (WhitePointCalibrationConfig.file_path) - a different file, format, and
    // code path, selected by the runtime probe.
    std::string file_path = "/home/pi/system-settings/wp-cal.json";
    std::string i2c_device;        // empty = reuse output.device
    int i2c_address = 0x1E;        // FPGA new slave (7-bit)
    int page = 0x03;               // wp_adjust register page on the new slave
    int commit_timeout_ms = 2000;  // STATUS poll budget; pending-until-video is OK
};

struct WhitePointCalibrationConfig {
    bool enabled = true;
    std::string file_path = "/home/pi/system-settings/white-point-calibration.json";
    WpAdjustCalibrationConfig wp_adjust;
};

// Day/night local-dimming profiles (pixelpipe FPGA, new slave 0x1E page 0; see
// ld_profile.hpp). Each profile is keyed by a zone name from "zones" and sets any
// subset of the LD registers; a value of -1 = leave that register alone.
enum LdRegister { LD_ALPHA = 0, PC_TUNE, LED_GAIN, BL_BOOST, BL_RISE, LD_REGISTER_COUNT };

struct LdProfile {
    int value[LD_REGISTER_COUNT] = {-1, -1, -1, -1, -1};
};

struct LdProfileConfig {
    bool enabled = false;              // opt-in per display config
    std::string i2c_device;            // empty = reuse output.device
    int i2c_address = 0x1E;            // FPGA new slave (7-bit)
    int min_dwell_sec = 5;             // a new zone must hold this long before its profile is written
    int verify_interval_sec = 10;      // re-read + rewrite (FPGA reboot / OTA activation)
    // Max change per control-loop iteration when moving to a new profile (0 = at once).
    // Defaults at 500 ms/iteration: alpha 128->16 in 7 s, boost 90->64 in 6.5 s.
    int transition_step[LD_REGISTER_COUNT] = {8, 2, 4, 2, 0};
    std::map<std::string, LdProfile> profiles;   // zone name -> registers
    // Used when the user switches dynamic LD off (set_ld_dynamic): the FPGA's neutral values.
    LdProfile static_profile = {{16, 64, -1, 64, -1}};
    // The nits table is swept at one LED gain (nits_gain_ref, 0x43 = 128 = 1.0x). A profile with another
    // led_gain makes full white brighter by about (led_gain / ref)^exponent (12.3" NQ5: ~0.96, pixelpipe
    // docs §21); the nits API applies that factor to the gain actually in the FPGA. 0 = off (no change).
    double nits_gain_exponent = 0.0;
    int nits_gain_ref = 128;
};

// Thermal limiter (optional): regulates the brightness so that the backlight temperature settles at
// or just above start_c. Reads the temperature through the thermal_compensation poller (its
// i2c_temp_source / temp_command); it needs no factor table. Proportional law on the mean of the
// last two plausible readings: limit = clamp(100 - gain_percent_per_c * (T - start_c), min_percent,
// 100), approached by at most step_percent per reading. The LD boost is off while T >= start_c and
// returns below start_c - hysteresis_c.
struct ThermalLimitConfig {
    bool enabled = false;
    double start_c = 60.0;
    double gain_percent_per_c = 8.0;   // brightness % per degC above start_c (plant: ~9 C per 100 %)
    double hysteresis_c = 1.0;         // boost release band only
    int step_percent = 2;              // slew limit per reading
    int min_percent = 50;
    bool suppress_boost = true;        // LD boost off while hot
    double valid_min_c = -40.0;        // readings outside this range are ignored
    double valid_max_c = 110.0;
};

// Privacy-light level on the display IOC (privacy_light.hpp). On by default: the
// light is detected at run time (0x66 0x0203 answers 0x00/0x01), so no config
// has to name it; "privacy_light": {"enabled": false} stops the probing.
struct PrivacyLightConfig {
    bool enabled = true;
    std::string i2c_device = "/dev/i2c-1";
    int i2c_address = 0x66;
    int poll_interval_sec = 5;             // re-check / re-assert period once found
};

// Privacy film on/off in the display FPGA (privacy_mode.hpp): page-0 reg 0x34
// bit 0. On by default, detected at run time; the switch is offered only on the
// images listed here (chip ID at page-0 0x10, image version = byte 3 of 0x00),
// running their OTA slot. "privacy_mode": {"enabled": false} stops the probing;
// a "supported" array replaces the built-in list.
struct PrivacyModeImage {
    std::string chip_id;     // 8 hex digits, e.g. "00010123"
    int min_version = 0;     // first image (VV) that drives the film
    std::string name;
};

struct PrivacyModeConfig {
    bool enabled = true;
    std::string i2c_device = "/dev/i2c-1";
    int poll_interval_sec = 5;             // re-check / re-assert period
    bool require_ota_slot = true;          // GOLDEN images have no privacy drive
    std::vector<PrivacyModeImage> supported = {
        {"00010123", 0x8B, "12.3\" NQ5"},
        {"01000146", 0x8C, "14.6\" EJ scan"},
        {"00000146", 0x8D, "14.6\" direct"},
    };
};

// The display-hub transport (hub_client.hpp; display-hub plan §7.2). Off by default. The
// environment variables ALS_DIMMER_DISPLAY_HUB (1/0) and ALS_DIMMER_DISPLAY_HUB_SOCKET override
// `enabled` and `socket` (main.cpp): that is how the systemd drop-in switches it, since the config
// selector execs als-dimmer with a fixed config file. Hub mode is used only when the sensor type is
// fpga_opti4001 or fpga_opti4001_lux and the output type is dimmer200/800/2048; otherwise
// als-dimmer runs direct I2C with one WARN. All or nothing: never a mix.
struct DisplayHubConfig {
    bool enabled = false;
    std::string socket = "/run/display-hub/display-hub.sock";
    int timeout_ms = 1500;         // sent as each request's deadline_ms (above the adapter's 1 s)
    int reply_grace_ms = 1000;     // the reply is awaited timeout_ms + this: a request the hub started
                                   // before its deadline completes within one adapter timeout after it
    int startup_wait_ms = 5000;    // at start, before the first device access
};

struct Config {
    SensorConfig sensor;
    OutputConfig output;
    ControlConfig control;
    std::vector<Zone> zones;
    NotificationConfig notification;
    CalibrationConfig calibration;
    BrightnessToNitsConfig brightness_to_nits;
    ThermalCompensationConfig thermal_compensation;
    WhitePointCalibrationConfig white_point_calibration;
    LdProfileConfig ld_profiles;
    ThermalLimitConfig thermal_limit;
    PrivacyLightConfig privacy_light;
    PrivacyModeConfig privacy_mode;
    DisplayHubConfig display_hub;

    // Load configuration from JSON file
    static Config loadFromFile(const std::string& filename);

    // Validate configuration
    void validate() const;

private:
    void setDefaults();
};

class ConfigError : public std::runtime_error {
public:
    explicit ConfigError(const std::string& msg) : std::runtime_error(msg) {}
};

} // namespace als_dimmer

#endif // ALS_DIMMER_CONFIG_HPP
