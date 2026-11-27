#include "als-dimmer/config.hpp"
#include "json.hpp"
#include <cctype>
#include <fstream>
#include <iostream>
#include <sstream>

using json = nlohmann::json;

namespace als_dimmer {

Config Config::loadFromFile(const std::string& filename) {
    std::ifstream file(filename);
    if (!file.is_open()) {
        throw ConfigError("Failed to open config file: " + filename);
    }

    json j;
    try {
        file >> j;
    } catch (const json::parse_error& e) {
        throw ConfigError("JSON parse error: " + std::string(e.what()));
    }

    Config config;

    // Parse sensor configuration
    if (!j.contains("sensor")) {
        throw ConfigError("Missing required field: sensor");
    }
    auto& sensor_json = j["sensor"];

    if (!sensor_json.contains("type")) {
        throw ConfigError("Missing required field: sensor.type");
    }
    config.sensor.type = sensor_json["type"].get<std::string>();

    if (sensor_json.contains("device")) {
        config.sensor.device = sensor_json["device"].get<std::string>();
    }
    if (sensor_json.contains("address")) {
        config.sensor.address = sensor_json["address"].get<std::string>();
    }
    if (sensor_json.contains("file_path")) {
        config.sensor.file_path = sensor_json["file_path"].get<std::string>();
    }
    if (sensor_json.contains("can_interface")) {
        config.sensor.can_interface = sensor_json["can_interface"].get<std::string>();
    }
    if (sensor_json.contains("can_id")) {
        config.sensor.can_id = sensor_json["can_id"].get<std::string>();
    }
    if (sensor_json.contains("timeout_ms")) {
        config.sensor.timeout_ms = sensor_json["timeout_ms"].get<int>();
    }
    if (sensor_json.contains("scale_factor")) {
        config.sensor.scale_factor = sensor_json["scale_factor"].get<float>();
    } else if (config.sensor.type == "fpga_opti4001_lux") {
        config.sensor.scale_factor = 1.0f;
    } else if (config.sensor.type == "ioc_opt5001") {
        // The IOC publishes raw ADC codes, and the OLED zones are expressed in
        // those codes (no lux conversion anywhere on this path), so the default
        // is a pass-through. See als-management-plan.md D5.2.
        config.sensor.scale_factor = 1.0f;
    }

    // Parse output configuration
    if (!j.contains("output")) {
        throw ConfigError("Missing required field: output");
    }
    auto& output_json = j["output"];

    if (!output_json.contains("type")) {
        throw ConfigError("Missing required field: output.type");
    }
    config.output.type = output_json["type"].get<std::string>();

    if (output_json.contains("device")) {
        config.output.device = output_json["device"].get<std::string>();
    }
    if (output_json.contains("display_number")) {
        config.output.display_number = output_json["display_number"].get<int>();
    }
    if (output_json.contains("address")) {
        config.output.address = output_json["address"].get<std::string>();
    }
    if (output_json.contains("file_path")) {
        config.output.file_path = output_json["file_path"].get<std::string>();
    }
    if (output_json.contains("value_range")) {
        config.output.value_range = output_json["value_range"].get<std::vector<int>>();
    } else if (config.output.type == "ioc_tcon") {
        // The panel TCON's own scale for register 0x054C: 13 (0x000D, 5 nits)
        // to 2047 (0x07FF, 800 nits). The generic [0, 100] default would be
        // both wrong and, with a floor of 0, below what the TCON accepts.
        config.output.value_range = { 13, 2047 };
    } else if (config.output.type == "dimmer200") {
        config.output.value_range = { 0, 200 };
    } else if (config.output.type == "dimmer800") {
        config.output.value_range = { 0, 800 };
    } else if (config.output.type == "dimmer2048") {
        // The FPGA global-dimming register behind command 0x35. 0x800 = 2048
        // is the documented full scale; a panel whose bitstream differs sets
        // its own value_range rather than needing a new output type.
        config.output.value_range = { 0, 2048 };
    } else if (config.output.type == "qvue") {
        // The QVue MCU's 12-bit dimming value. 0 is "backlight off"; 40 (0x028)
        // is the lowest value measured to light it, so 0 % stays visible.
        config.output.value_range = { 40, 4095 };
    } else if (config.output.type == "qvue_ioc") {
        // display_manager's FPGA level 1:1 (MAX 0x07FF), half the stock host
        // scale; 20 is the stock floor 40 on this scale (the backlight lights
        // from about 12-16 counts).
        config.output.value_range = { 20, 2047 };
    }
    if (output_json.contains("internal_range")) {
        config.output.internal_range = output_json["internal_range"].get<std::vector<int>>();
    }

    // qvue-specific fields (optional)
    if (output_json.contains("displays")) {
        config.output.qvue_displays = output_json["displays"].get<std::vector<int>>();
    }
    if (output_json.contains("response_exponent")) {
        config.output.qvue_response_exponent = output_json["response_exponent"].get<double>();
    }
    if (output_json.contains("off_at_zero")) {
        config.output.qvue_off_at_zero = output_json["off_at_zero"].get<bool>();
    }

    // boe_pwm-specific fields (all optional with sane defaults)
    if (output_json.contains("pwm_chip")) {
        config.output.pwm_chip = output_json["pwm_chip"].get<std::string>();
    }
    if (output_json.contains("pwm_channel")) {
        config.output.pwm_channel = output_json["pwm_channel"].get<int>();
    }
    if (output_json.contains("pwm_gpio")) {
        config.output.pwm_gpio = output_json["pwm_gpio"].get<int>();
    }
    if (output_json.contains("pwm_alt_func")) {
        config.output.pwm_alt_func = output_json["pwm_alt_func"].get<std::string>();
    }
    if (output_json.contains("period_ns")) {
        config.output.period_ns = output_json["period_ns"].get<int>();
    }
    if (output_json.contains("response_curve")) {
        config.output.response_curve = output_json["response_curve"].get<std::string>();
    }
    if (output_json.contains("skip_chip_config")) {
        config.output.skip_chip_config = output_json["skip_chip_config"].get<bool>();
    }

    // i2c_pwm-specific fields (all optional with sane defaults for the
    // i2c-tiny-usb-pwm Digispark dongle).
    if (output_json.contains("duty_register")) {
        config.output.i2c_pwm_duty_register = output_json["duty_register"].get<std::string>();
    }
    if (output_json.contains("enable_register")) {
        config.output.i2c_pwm_enable_register = output_json["enable_register"].get<std::string>();
    }
    if (output_json.contains("enable_value")) {
        config.output.i2c_pwm_enable_value = output_json["enable_value"].get<int>();
    }
    if (output_json.contains("skip_pwm_enable")) {
        config.output.i2c_pwm_skip_enable = output_json["skip_pwm_enable"].get<bool>();
    }

    // Parse control configuration (with defaults)
    if (j.contains("control")) {
        auto& control_json = j["control"];

        // Parse TCP socket configuration (new format)
        if (control_json.contains("tcp_socket")) {
            auto& tcp_json = control_json["tcp_socket"];
            if (tcp_json.contains("enabled")) {
                config.control.tcp_socket.enabled = tcp_json["enabled"].get<bool>();
            }
            if (tcp_json.contains("listen_address")) {
                config.control.tcp_socket.listen_address = tcp_json["listen_address"].get<std::string>();
            }
            if (tcp_json.contains("listen_port")) {
                config.control.tcp_socket.listen_port = tcp_json["listen_port"].get<int>();
            }
        }

        // Parse Unix socket configuration (new format)
        if (control_json.contains("unix_socket")) {
            auto& unix_json = control_json["unix_socket"];
            if (unix_json.contains("enabled")) {
                config.control.unix_socket.enabled = unix_json["enabled"].get<bool>();
            }
            if (unix_json.contains("path")) {
                config.control.unix_socket.path = unix_json["path"].get<std::string>();
            }
            if (unix_json.contains("permissions")) {
                config.control.unix_socket.permissions = unix_json["permissions"].get<std::string>();
            }
            if (unix_json.contains("owner")) {
                config.control.unix_socket.owner = unix_json["owner"].get<std::string>();
            }
            if (unix_json.contains("group")) {
                config.control.unix_socket.group = unix_json["group"].get<std::string>();
            }
        }

        // Backward compatibility: Parse legacy listen_address and listen_port
        // If new tcp_socket config is not present, use legacy fields
        if (!control_json.contains("tcp_socket")) {
            if (control_json.contains("listen_address")) {
                config.control.listen_address = control_json["listen_address"].get<std::string>();
                config.control.tcp_socket.listen_address = config.control.listen_address;
            }
            if (control_json.contains("listen_port")) {
                config.control.listen_port = control_json["listen_port"].get<int>();
                config.control.tcp_socket.listen_port = config.control.listen_port;
            }
        } else {
            // New format exists, copy to legacy fields for compatibility
            config.control.listen_address = config.control.tcp_socket.listen_address;
            config.control.listen_port = config.control.tcp_socket.listen_port;
        }

        if (control_json.contains("update_interval_ms")) {
            config.control.update_interval_ms = control_json["update_interval_ms"].get<int>();
        }
        if (control_json.contains("sensor_error_timeout_sec")) {
            config.control.sensor_error_timeout_sec = control_json["sensor_error_timeout_sec"].get<int>();
        }
        if (control_json.contains("sensor_failure_timeout_sec")) {
            config.control.sensor_failure_timeout_sec = control_json["sensor_failure_timeout_sec"].get<int>();
        }
        if (control_json.contains("fallback_brightness")) {
            config.control.fallback_brightness = control_json["fallback_brightness"].get<int>();
        }
        if (control_json.contains("hysteresis_percent")) {
            config.control.hysteresis_percent = control_json["hysteresis_percent"].get<float>();
        }
        if (control_json.contains("state_file")) {
            config.control.state_file = control_json["state_file"].get<std::string>();
        }
        if (control_json.contains("auto_resume_timeout_sec")) {
            config.control.auto_resume_timeout_sec = control_json["auto_resume_timeout_sec"].get<int>();
        }
        if (control_json.contains("log_level")) {
            config.control.log_level = control_json["log_level"].get<std::string>();
        }
        if (control_json.contains("minimal_i2c")) {
            config.control.minimal_i2c = control_json["minimal_i2c"].get<bool>();
        }
    }

    // Parse zones
    if (!j.contains("zones")) {
        throw ConfigError("Missing required field: zones");
    }
    if (!j["zones"].is_array() || j["zones"].empty()) {
        throw ConfigError("zones must be a non-empty array");
    }

    for (auto& zone_json : j["zones"]) {
        Zone zone;

        if (!zone_json.contains("name")) {
            throw ConfigError("Zone missing required field: name");
        }
        zone.name = zone_json["name"].get<std::string>();

        if (!zone_json.contains("lux_range")) {
            throw ConfigError("Zone '" + zone.name + "' missing required field: lux_range");
        }
        zone.lux_range = zone_json["lux_range"].get<std::vector<float>>();

        if (!zone_json.contains("brightness_range")) {
            throw ConfigError("Zone '" + zone.name + "' missing required field: brightness_range");
        }
        zone.brightness_range = zone_json["brightness_range"].get<std::vector<int>>();

        if (zone_json.contains("curve")) {
            zone.curve = zone_json["curve"].get<std::string>();
        }

        // Parse step sizes (with defaults)
        if (zone_json.contains("step_sizes")) {
            auto& step_json = zone_json["step_sizes"];

            // Parse legacy symmetric fields (backward compatibility)
            if (step_json.contains("large")) {
                zone.step_sizes.large = step_json["large"].get<int>();
            }
            if (step_json.contains("medium")) {
                zone.step_sizes.medium = step_json["medium"].get<int>();
            }
            if (step_json.contains("small")) {
                zone.step_sizes.small = step_json["small"].get<int>();
            }

            // Parse asymmetric fields (override defaults if specified)
            if (step_json.contains("large_up")) {
                zone.step_sizes.large_up = step_json["large_up"].get<int>();
            }
            if (step_json.contains("medium_up")) {
                zone.step_sizes.medium_up = step_json["medium_up"].get<int>();
            }
            if (step_json.contains("small_up")) {
                zone.step_sizes.small_up = step_json["small_up"].get<int>();
            }
            if (step_json.contains("large_down")) {
                zone.step_sizes.large_down = step_json["large_down"].get<int>();
            }
            if (step_json.contains("medium_down")) {
                zone.step_sizes.medium_down = step_json["medium_down"].get<int>();
            }
            if (step_json.contains("small_down")) {
                zone.step_sizes.small_down = step_json["small_down"].get<int>();
            }
        }

        // Parse error thresholds (with defaults)
        if (zone_json.contains("error_thresholds")) {
            auto& threshold_json = zone_json["error_thresholds"];
            if (threshold_json.contains("large")) {
                zone.error_thresholds.large = threshold_json["large"].get<int>();
            }
            if (threshold_json.contains("small")) {
                zone.error_thresholds.small = threshold_json["small"].get<int>();
            }
        }

        config.zones.push_back(zone);
    }

    // Parse notification configuration (optional)
    if (j.contains("notification")) {
        auto& notif_json = j["notification"];

        if (notif_json.contains("enabled")) {
            config.notification.enabled = notif_json["enabled"].get<bool>();
        }
        if (notif_json.contains("on_change_script")) {
            config.notification.on_change_script = notif_json["on_change_script"].get<std::string>();
        }
    }

    // Parse brightness_to_nits configuration (optional - daemon runs identically
    // when this block is absent, just without absolute-brightness API support).
    if (j.contains("brightness_to_nits")) {
        auto& b2n_json = j["brightness_to_nits"];
        if (b2n_json.contains("enabled")) {
            config.brightness_to_nits.enabled = b2n_json["enabled"].get<bool>();
        }
        if (b2n_json.contains("sweep_table")) {
            config.brightness_to_nits.sweep_table = b2n_json["sweep_table"].get<std::string>();
        }

        // Resolve relative paths against the config file's directory so the
        // shipped configs work regardless of CMAKE_INSTALL_PREFIX. Absolute
        // paths are passed through unchanged. Note: only sweep_table gets this
        // treatment; existing path fields keep their CWD-relative semantics
        // for backward compatibility.
        if (!config.brightness_to_nits.sweep_table.empty() &&
            config.brightness_to_nits.sweep_table[0] != '/') {
            size_t slash = filename.find_last_of('/');
            if (slash != std::string::npos) {
                config.brightness_to_nits.sweep_table =
                    filename.substr(0, slash + 1) + config.brightness_to_nits.sweep_table;
            }
        }
    }

    // Parse thermal_compensation configuration (optional). Like
    // brightness_to_nits this is purely additive - existing configs without
    // this block parse identically and the daemon behaves as before.
    if (j.contains("thermal_compensation")) {
        auto& tc_json = j["thermal_compensation"];
        if (tc_json.contains("enabled")) {
            config.thermal_compensation.enabled = tc_json["enabled"].get<bool>();
        }
        if (tc_json.contains("factor_table")) {
            config.thermal_compensation.factor_table = tc_json["factor_table"].get<std::string>();
        }
        if (tc_json.contains("temp_command")) {
            config.thermal_compensation.temp_command = tc_json["temp_command"].get<std::string>();
        }
        if (tc_json.contains("poll_interval_sec")) {
            config.thermal_compensation.poll_interval_sec =
                tc_json["poll_interval_sec"].get<int>();
        }

        // Optional direct-I2C temperature source (preferred over temp_command
        // when both are present; temp_command serves as the per-cycle fallback).
        if (tc_json.contains("i2c_temp_source")) {
            auto& i2c_json = tc_json["i2c_temp_source"];
            auto& i2c = config.thermal_compensation.i2c_temp_source;
            if (i2c_json.contains("device")) {
                i2c.device = i2c_json["device"].get<std::string>();
            }
            if (i2c_json.contains("address")) {
                i2c.address = i2c_json["address"].get<std::string>();
            }
            if (i2c_json.contains("register")) {
                i2c.register_addr = i2c_json["register"].get<std::string>();
            }
            if (i2c_json.contains("scale")) {
                i2c.scale = i2c_json["scale"].get<double>();
            }
        }

        // Same config-file-relative path resolution as brightness_to_nits
        // so the shipped factor tables work without CMAKE_INSTALL_PREFIX
        // surgery. Absolute paths pass through unchanged.
        if (!config.thermal_compensation.factor_table.empty() &&
            config.thermal_compensation.factor_table[0] != '/') {
            size_t slash = filename.find_last_of('/');
            if (slash != std::string::npos) {
                config.thermal_compensation.factor_table =
                    filename.substr(0, slash + 1) + config.thermal_compensation.factor_table;
            }
        }
    }

    // Parse white_point_calibration configuration (optional). Existing
    // deployments get the default file path used by disp-tester's white-point
    // matching flow; a missing file is handled at runtime as "nothing to do".
    if (j.contains("white_point_calibration")) {
        auto& wp_json = j["white_point_calibration"];
        if (wp_json.contains("enabled")) {
            config.white_point_calibration.enabled = wp_json["enabled"].get<bool>();
        }
        if (wp_json.contains("file_path")) {
            config.white_point_calibration.file_path = wp_json["file_path"].get<std::string>();
        }

        // Optional wp_adjust (pixelpipe FPGA) restore block. The feature is ON
        // by default and gated by the runtime 0x1E probe (not this flag); set
        // enabled=false only to force the legacy path. Accepts integers or hex
        // strings for address/page.
        if (wp_json.contains("wp_adjust")) {
            auto& wpa_json = wp_json["wp_adjust"];
            auto& wpa = config.white_point_calibration.wp_adjust;
            auto parse_int_auto = [](const json& item) -> int {
                if (item.is_string()) {
                    return static_cast<int>(
                        std::stol(item.get<std::string>(), nullptr, 0));
                }
                return item.get<int>();
            };
            if (wpa_json.contains("enabled")) {
                wpa.enabled = wpa_json["enabled"].get<bool>();
            }
            if (wpa_json.contains("file_path")) {
                wpa.file_path = wpa_json["file_path"].get<std::string>();
            }
            if (wpa_json.contains("i2c_device")) {
                wpa.i2c_device = wpa_json["i2c_device"].get<std::string>();
            }
            if (wpa_json.contains("i2c_address")) {
                wpa.i2c_address = parse_int_auto(wpa_json["i2c_address"]);
            }
            if (wpa_json.contains("page")) {
                wpa.page = parse_int_auto(wpa_json["page"]);
            }
            if (wpa_json.contains("commit_timeout_ms")) {
                wpa.commit_timeout_ms = wpa_json["commit_timeout_ms"].get<int>();
            }
        }
    }

    // Parse privacy_light (optional; on by default, detected at run time).
    if (j.contains("privacy_light")) {
        auto& pj = j["privacy_light"];
        auto& pl = config.privacy_light;
        if (pj.contains("enabled")) pl.enabled = pj["enabled"].get<bool>();
        if (pj.contains("i2c_device")) pl.i2c_device = pj["i2c_device"].get<std::string>();
        if (pj.contains("i2c_address")) {
            pl.i2c_address = pj["i2c_address"].is_string()
                ? static_cast<int>(std::stol(pj["i2c_address"].get<std::string>(), nullptr, 0))
                : pj["i2c_address"].get<int>();
        }
        if (pj.contains("poll_interval_sec")) pl.poll_interval_sec = pj["poll_interval_sec"].get<int>();
        if (pl.i2c_address < 0x03 || pl.i2c_address > 0x77 || pl.poll_interval_sec < 1) {
            throw ConfigError("privacy_light: i2c_address must be 0x03..0x77 and poll_interval_sec >= 1");
        }
    }

    // Parse display_hub (optional; off by default; see DisplayHubConfig).
    if (j.contains("display_hub")) {
        auto& dj = j["display_hub"];
        auto& dh = config.display_hub;
        if (dj.contains("enabled")) dh.enabled = dj["enabled"].get<bool>();
        if (dj.contains("socket")) dh.socket = dj["socket"].get<std::string>();
        if (dj.contains("timeout_ms")) dh.timeout_ms = dj["timeout_ms"].get<int>();
        if (dj.contains("startup_wait_ms")) dh.startup_wait_ms = dj["startup_wait_ms"].get<int>();
        if (dj.contains("reply_grace_ms")) dh.reply_grace_ms = dj["reply_grace_ms"].get<int>();
        if (dh.socket.empty() || dh.timeout_ms < 1 || dh.startup_wait_ms < 0 || dh.reply_grace_ms < 0) {
            throw ConfigError("display_hub: socket must be set, timeout_ms >= 1, startup_wait_ms >= 0, "
                              "reply_grace_ms >= 0");
        }
    }

    // Parse privacy_mode (optional; on by default, detected at run time).
    if (j.contains("privacy_mode")) {
        auto& pj = j["privacy_mode"];
        auto& pm = config.privacy_mode;
        if (pj.contains("enabled")) pm.enabled = pj["enabled"].get<bool>();
        if (pj.contains("i2c_device")) pm.i2c_device = pj["i2c_device"].get<std::string>();
        if (pj.contains("poll_interval_sec")) pm.poll_interval_sec = pj["poll_interval_sec"].get<int>();
        if (pj.contains("require_ota_slot")) pm.require_ota_slot = pj["require_ota_slot"].get<bool>();
        if (pm.poll_interval_sec < 1) {
            throw ConfigError("privacy_mode: poll_interval_sec must be >= 1");
        }
        if (pj.contains("supported")) {
            if (!pj["supported"].is_array()) {
                throw ConfigError("privacy_mode.supported must be an array");
            }
            pm.supported.clear();
            for (const auto& row : pj["supported"]) {
                PrivacyModeImage img;
                img.chip_id = row.value("chip_id", std::string());
                for (auto& c : img.chip_id) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                const auto& mv = row.contains("min_version") ? row["min_version"] : json(0);
                img.min_version = mv.is_string()
                    ? static_cast<int>(std::stol(mv.get<std::string>(), nullptr, 0))
                    : mv.get<int>();
                img.name = row.value("name", img.chip_id);
                if (img.chip_id.size() != 8 ||
                    img.chip_id.find_first_not_of("0123456789ABCDEF") != std::string::npos ||
                    img.min_version < 0 || img.min_version > 0xFF) {
                    throw ConfigError("privacy_mode.supported: chip_id must be 8 hex digits and "
                                      "min_version 0..0xFF");
                }
                pm.supported.push_back(img);
            }
        }
    }

    // Parse local_dimming_profiles (optional, pixelpipe FPGA day/night LD profile).
    // Values are raw register bytes (integers or hex strings); see ld_profile.hpp.
    if (j.contains("local_dimming_profiles")) {
        auto& ld_json = j["local_dimming_profiles"];
        auto& ld = config.ld_profiles;
        auto parse_int_auto = [](const json& item) -> int {
            if (item.is_string()) {
                return static_cast<int>(std::stol(item.get<std::string>(), nullptr, 0));
            }
            return item.get<int>();
        };
        if (ld_json.contains("enabled")) ld.enabled = ld_json["enabled"].get<bool>();
        if (ld_json.contains("i2c_device")) ld.i2c_device = ld_json["i2c_device"].get<std::string>();
        if (ld_json.contains("i2c_address")) ld.i2c_address = parse_int_auto(ld_json["i2c_address"]);
        if (ld_json.contains("min_dwell_sec")) ld.min_dwell_sec = ld_json["min_dwell_sec"].get<int>();
        if (ld_json.contains("verify_interval_sec")) ld.verify_interval_sec = ld_json["verify_interval_sec"].get<int>();
        if (ld_json.contains("nits_gain_exponent")) ld.nits_gain_exponent = ld_json["nits_gain_exponent"].get<double>();
        if (ld_json.contains("nits_gain_ref")) ld.nits_gain_ref = parse_int_auto(ld_json["nits_gain_ref"]);
        if (ld.nits_gain_exponent < 0.0 || ld.nits_gain_exponent > 2.0 || ld.nits_gain_ref <= 0)
            throw std::runtime_error("local_dimming_profiles: nits_gain_exponent must be 0..2 and nits_gain_ref > 0");
        static const char* const keys[LD_REGISTER_COUNT] = {
            "ld_alpha", "pc_tune", "led_gain", "bl_boost", "bl_rise"};
        if (ld_json.contains("transition_steps")) {
            for (auto f = ld_json["transition_steps"].begin(); f != ld_json["transition_steps"].end(); ++f) {
                if (f.key().rfind("_", 0) == 0) continue;
                int idx = -1;
                for (int k = 0; k < LD_REGISTER_COUNT; ++k) {
                    if (f.key() == keys[k]) idx = k;
                }
                if (idx < 0) {
                    throw ConfigError("local_dimming_profiles.transition_steps: unknown field '" + f.key() + "'");
                }
                ld.transition_step[idx] = parse_int_auto(f.value());
            }
        }
        if (ld_json.contains("profiles")) {
            for (auto it = ld_json["profiles"].begin(); it != ld_json["profiles"].end(); ++it) {
                if (!it.value().is_object()) {
                    throw ConfigError("local_dimming_profiles.profiles." + it.key() + " must be an object");
                }
                LdProfile prof;
                for (auto f = it.value().begin(); f != it.value().end(); ++f) {
                    if (f.key().rfind("_", 0) == 0) continue;            // "_comment" etc.
                    int idx = -1;
                    for (int k = 0; k < LD_REGISTER_COUNT; ++k) {
                        if (f.key() == keys[k]) idx = k;
                    }
                    if (idx < 0) {
                        throw ConfigError("local_dimming_profiles.profiles." + it.key() +
                                          ": unknown field '" + f.key() +
                                          "' (ld_alpha, pc_tune, led_gain, bl_boost, bl_rise)");
                    }
                    prof.value[idx] = parse_int_auto(f.value());
                }
                ld.profiles[it.key()] = prof;
            }
        }
        if (ld_json.contains("static_profile")) {
            LdProfile prof;
            for (auto f = ld_json["static_profile"].begin(); f != ld_json["static_profile"].end(); ++f) {
                if (f.key().rfind("_", 0) == 0) continue;
                int idx = -1;
                for (int k = 0; k < LD_REGISTER_COUNT; ++k) {
                    if (f.key() == keys[k]) idx = k;
                }
                if (idx < 0) {
                    throw ConfigError("local_dimming_profiles.static_profile: unknown field '" + f.key() + "'");
                }
                prof.value[idx] = parse_int_auto(f.value());
            }
            ld.static_profile = prof;
        }
    }

    // Parse thermal_limit (optional)
    if (j.contains("thermal_limit")) {
        auto& tl_json = j["thermal_limit"];
        auto& tl = config.thermal_limit;
        if (tl_json.contains("enabled")) tl.enabled = tl_json["enabled"].get<bool>();
        if (tl_json.contains("start_c")) tl.start_c = tl_json["start_c"].get<double>();
        if (tl_json.contains("hysteresis_c")) tl.hysteresis_c = tl_json["hysteresis_c"].get<double>();
        if (tl_json.contains("step_percent")) tl.step_percent = tl_json["step_percent"].get<int>();
        if (tl_json.contains("min_percent")) tl.min_percent = tl_json["min_percent"].get<int>();
        if (tl_json.contains("suppress_boost")) tl.suppress_boost = tl_json["suppress_boost"].get<bool>();
        if (tl_json.contains("gain_percent_per_c")) tl.gain_percent_per_c = tl_json["gain_percent_per_c"].get<double>();
        if (tl_json.contains("valid_min_c")) tl.valid_min_c = tl_json["valid_min_c"].get<double>();
        if (tl_json.contains("valid_max_c")) tl.valid_max_c = tl_json["valid_max_c"].get<double>();
    }

    // Parse calibration configuration (optional)
    if (j.contains("calibration")) {
        auto& calib_json = j["calibration"];

        if (calib_json.contains("enabled")) {
            config.calibration.enabled = calib_json["enabled"].get<bool>();
        }
        if (calib_json.contains("sample_duration_sec")) {
            config.calibration.sample_duration_sec = calib_json["sample_duration_sec"].get<int>();
        }
        if (calib_json.contains("auto_adjust_zones")) {
            config.calibration.auto_adjust_zones = calib_json["auto_adjust_zones"].get<bool>();
        }
    }

    // Validate the loaded configuration
    config.validate();

    return config;
}

void Config::validate() const {
    // Validate sensor configuration
    if (sensor.type.empty()) {
        throw ConfigError("sensor.type cannot be empty");
    }

    // Type-specific validation
    if (sensor.type == "opti4001" || sensor.type == "veml7700" || sensor.type == "custom_i2c" || sensor.type == "fpga_opti4001" || sensor.type == "fpga_opti4001_lux" || sensor.type == "ioc_opt5001") {
        if (sensor.device.empty()) {
            throw ConfigError("sensor.device is required for I2C sensor types");
        }
        if (sensor.address.empty()) {
            throw ConfigError("sensor.address is required for I2C sensor types");
        }
        if (sensor.type == "fpga_opti4001_lux" &&
            (sensor.scale_factor < 0.999f || sensor.scale_factor > 1.001f)) {
            throw ConfigError("sensor.scale_factor must be 1.0 for fpga_opti4001_lux");
        }
    } else if (sensor.type == "file") {
        if (sensor.file_path.empty()) {
            throw ConfigError("sensor.file_path is required for file sensor type");
        }
    } else if (sensor.type == "can_als") {
        if (sensor.can_interface.empty()) {
            throw ConfigError("sensor.can_interface is required for CAN sensor type");
        }
        if (sensor.can_id.empty()) {
            throw ConfigError("sensor.can_id is required for CAN sensor type");
        }
    } else if (sensor.type == "fpga_opti4001_sysfs") {
        if (sensor.device.empty()) {
            throw ConfigError("sensor.device is required for fpga_opti4001_sysfs sensor type");
        }
    } else if (sensor.type == "null") {
        // Explicit "no sensor" — daemon boots straight into MANUAL mode via
        // the standard sensor-init-failure fallback path. No sub-fields required.
    } else {
        throw ConfigError("Unknown sensor type: " + sensor.type);
    }

    // Validate output configuration
    if (output.type.empty()) {
        throw ConfigError("output.type cannot be empty");
    }

    if (output.type == "ddcutil" || output.type == "custom_i2c" || output.type == "dimmer200" || output.type == "dimmer800" || output.type == "dimmer2048") {
        if (output.device.empty()) {
            throw ConfigError("output.device is required for " + output.type + " output type");
        }
        if (output.type == "dimmer200" || output.type == "dimmer800" || output.type == "dimmer2048" || output.type == "custom_i2c") {
            if (output.address.empty()) {
                throw ConfigError("output.address is required for " + output.type + " output type");
            }
        }
    } else if (output.type == "boe_pwm") {
        if (output.device.empty()) {
            throw ConfigError("output.device is required for boe_pwm output type (I2C bus for MPQ3367, e.g. /dev/i2c-22)");
        }
        if (output.address.empty()) {
            throw ConfigError("output.address is required for boe_pwm output type (MPQ3367 I2C address, e.g. 0x38)");
        }
        if (output.period_ns < 1000) {
            throw ConfigError("output.period_ns must be >= 1000 for boe_pwm output type");
        }
        if (output.pwm_chip.empty()) {
            throw ConfigError("output.pwm_chip cannot be empty for boe_pwm output type");
        }
        if (output.pwm_channel < 0) {
            throw ConfigError("output.pwm_channel must be >= 0 for boe_pwm output type");
        }
        if (output.pwm_alt_func.empty()) {
            throw ConfigError("output.pwm_alt_func cannot be empty for boe_pwm output type");
        }
    } else if (output.type == "file") {
        if (output.file_path.empty()) {
            throw ConfigError("output.file_path is required for file output type");
        }
    } else if (output.type == "fpga_sysfs_dimmer") {
        if (output.device.empty()) {
            throw ConfigError("output.device is required for fpga_sysfs_dimmer output type");
        }
        if (output.value_range.size() != 2 || output.value_range[1] <= 0) {
            throw ConfigError("output.value_range must be [min, max] with max > 0 for fpga_sysfs_dimmer output type");
        }
    } else if (output.type == "ioc_tcon") {
        if (output.device.empty()) {
            throw ConfigError("output.device is required for ioc_tcon output type (the I2C bus the IOC is on, e.g. /dev/i2c-1)");
        }
        if (output.address.empty()) {
            throw ConfigError("output.address is required for ioc_tcon output type (the IOC slave, e.g. 0x66)");
        }
        // value_range is the TCON's own scale, not a percentage: its floor is
        // the panel's documented 5-nit minimum, not "off". The plugin checks
        // it again at init against the range the firmware publishes.
        if (output.value_range.size() != 2 ||
            output.value_range[0] < 0 ||
            output.value_range[0] >= output.value_range[1] ||
            output.value_range[1] > 65535) {
            throw ConfigError("output.value_range must be [min, max] with 0 <= min < max <= 65535 for ioc_tcon output type (default [13, 2047])");
        }
    } else if (output.type == "qvue_ioc") {
        if (output.device.empty()) {
            throw ConfigError("output.device is required for qvue_ioc output type (the I2C bus the 983 is on, e.g. /dev/i2c-1)");
        }
        if (output.address.empty()) {
            throw ConfigError("output.address is required for qvue_ioc output type (the display_manager IOC slave, 0x66)");
        }
        if (output.value_range.size() != 2 ||
            output.value_range[0] < 0 ||
            output.value_range[0] >= output.value_range[1] ||
            output.value_range[1] > 2047) {
            throw ConfigError("output.value_range must be [min, max] with 0 <= min < max <= 2047 for qvue_ioc output type (default [20, 2047])");
        }
        if (output.qvue_displays.empty()) {
            throw ConfigError("output.displays must list at least one display (1-4) for qvue_ioc output type");
        }
        for (int d : output.qvue_displays) {
            if (d < 1 || d > 4) {
                throw ConfigError("output.displays entries must be 1-4 (display n = FPGA output n-1) for qvue_ioc output type");
            }
        }
        if (!(output.qvue_response_exponent >= 0.5 && output.qvue_response_exponent <= 4.0)) {
            throw ConfigError("output.response_exponent must be 0.5-4.0 for qvue_ioc output type (1.0 = linear)");
        }
    } else if (output.type == "qvue") {
        if (output.device.empty()) {
            throw ConfigError("output.device is required for qvue output type (the I2C bus the 983 is on, e.g. /dev/i2c-1)");
        }
        if (output.address.empty()) {
            throw ConfigError("output.address is required for qvue output type (the QVue MCU slave, e.g. 0x32)");
        }
        if (output.value_range.size() != 2 ||
            output.value_range[0] < 0 ||
            output.value_range[0] >= output.value_range[1] ||
            output.value_range[1] > 4095) {
            throw ConfigError("output.value_range must be [min, max] with 0 <= min < max <= 4095 for qvue output type (default [40, 4095])");
        }
        if (output.qvue_displays.empty()) {
            throw ConfigError("output.displays must list at least one display (1-4) for qvue output type");
        }
        for (int d : output.qvue_displays) {
            if (d < 1 || d > 4) {
                throw ConfigError("output.displays entries must be 1-4 (1 = main, 2..4 = sub 1..3) for qvue output type");
            }
        }
        if (!(output.qvue_response_exponent >= 0.5 && output.qvue_response_exponent <= 4.0)) {
            throw ConfigError("output.response_exponent must be 0.5-4.0 for qvue output type (1.0 = linear)");
        }
    } else if (output.type == "dimmer200" || output.type == "dimmer800" ||
               output.type == "dimmer2048") {
        if (output.device.empty()) {
            throw ConfigError("output.device is required for " + output.type +
                              " output type (the I2C bus, e.g. /dev/i2c-1)");
        }
        if (output.address.empty()) {
            throw ConfigError("output.address is required for " + output.type +
                              " output type (the dimmer slave, e.g. 0x1D)");
        }
        // Only the maximum is configurable. These types scale 0-100% onto
        // 0..max and have never had a floor, so a non-zero minimum would be
        // silently ignored -- reject it rather than appear to honour it.
        if (output.value_range.size() != 2 ||
            output.value_range[0] != 0 ||
            output.value_range[1] <= 0 ||
            output.value_range[1] > 65535) {
            throw ConfigError("output.value_range must be [0, max] with 0 < max <= 65535 for " +
                              output.type + " output type (defaults: dimmer200 [0,200], "
                              "dimmer800 [0,800], dimmer2048 [0,2048])");
        }
    } else if (output.type == "i2c_pwm") {
        if (output.device.empty()) {
            throw ConfigError("output.device is required for i2c_pwm output type (I2C bus, e.g. /dev/i2c-22)");
        }
        if (output.address.empty()) {
            throw ConfigError("output.address is required for i2c_pwm output type (PWM slave address, e.g. 0x77)");
        }
        if (output.value_range.size() != 2 || output.value_range[1] <= 0) {
            throw ConfigError("output.value_range must be [min, max] with max > 0 for i2c_pwm output type (typically [0, 255] for 8-bit duty)");
        }
        if (output.i2c_pwm_duty_register.empty()) {
            throw ConfigError("output.duty_register cannot be empty for i2c_pwm output type");
        }
        if (output.i2c_pwm_enable_value < 0 || output.i2c_pwm_enable_value > 255) {
            throw ConfigError("output.enable_value must be 0..255 for i2c_pwm output type");
        }
    } else if (output.type == "can") {
        // CAN output validation (Phase 3)
    } else {
        throw ConfigError("Unknown output type: " + output.type);
    }

    // Validate zones
    if (zones.empty()) {
        throw ConfigError("At least one zone must be defined");
    }

    for (const auto& zone : zones) {
        if (zone.lux_range.size() != 2) {
            throw ConfigError("Zone '" + zone.name + "' lux_range must have exactly 2 values [min, max]");
        }
        if (zone.lux_range[0] >= zone.lux_range[1]) {
            throw ConfigError("Zone '" + zone.name + "' lux_range min must be less than max");
        }
        if (zone.brightness_range.size() != 2) {
            throw ConfigError("Zone '" + zone.name + "' brightness_range must have exactly 2 values [min, max]");
        }
        if (zone.brightness_range[0] < 0 || zone.brightness_range[1] > 100) {
            throw ConfigError("Zone '" + zone.name + "' brightness_range must be within 0-100");
        }
        if (zone.curve != "linear" && zone.curve != "logarithmic") {
            throw ConfigError("Zone '" + zone.name + "' curve must be 'linear' or 'logarithmic'");
        }
    }

    // Validate control parameters
    if (control.listen_port < 1 || control.listen_port > 65535) {
        throw ConfigError("control.listen_port must be between 1 and 65535");
    }
    if (control.update_interval_ms < 100 || control.update_interval_ms > 10000) {
        throw ConfigError("control.update_interval_ms must be between 100 and 10000");
    }
    if (control.fallback_brightness < 0 || control.fallback_brightness > 100) {
        throw ConfigError("control.fallback_brightness must be between 0 and 100");
    }
    if (control.hysteresis_percent < 0.0f || control.hysteresis_percent > 50.0f) {
        throw ConfigError("control.hysteresis_percent must be between 0 and 50");
    }
    if (white_point_calibration.enabled &&
        white_point_calibration.file_path.empty()) {
        throw ConfigError("white_point_calibration.file_path cannot be empty when enabled");
    }
    if (ld_profiles.enabled) {
        if (ld_profiles.i2c_address < 0x03 || ld_profiles.i2c_address > 0x77) {
            throw ConfigError("local_dimming_profiles.i2c_address must be a 7-bit address");
        }
        if (ld_profiles.min_dwell_sec < 0 || ld_profiles.verify_interval_sec < 1) {
            throw ConfigError("local_dimming_profiles: min_dwell_sec >= 0, verify_interval_sec >= 1");
        }
        for (int k = 0; k < LD_REGISTER_COUNT; ++k) {
            if (ld_profiles.transition_step[k] < 0 || ld_profiles.transition_step[k] > 255) {
                throw ConfigError("local_dimming_profiles.transition_steps must be 0..255");
            }
        }
        if (ld_profiles.profiles.empty()) {
            throw ConfigError("local_dimming_profiles.enabled but no profiles");
        }
        auto check_profile = [](const std::string& name, const LdProfile& p) {
            for (int k = 0; k < LD_REGISTER_COUNT; ++k) {
                if (p.value[k] < -1 || p.value[k] > 255) {
                    throw ConfigError("local_dimming_profiles." + name + ": register values must be 0..255");
                }
            }
            // 0x33 bit 7 = gamma enable (perceptual LUT, raises the black level): not a profile value.
            if (p.value[PC_TUNE] > 127) {
                throw ConfigError("local_dimming_profiles." + name +
                                  ": pc_tune must be 0..127 (gain/64; bit 7 would enable the gamma LUT)");
            }
        };
        for (const auto& p : ld_profiles.profiles) {
            bool known = false;
            for (const auto& z : zones) known = known || (z.name == p.first);
            if (!known) {
                throw ConfigError("local_dimming_profiles.profiles." + p.first +
                                  ": no zone with that name");
            }
            check_profile("profiles." + p.first, p.second);
        }
        check_profile("static_profile", ld_profiles.static_profile);
    }

    if (thermal_limit.enabled) {
        if (thermal_limit.gain_percent_per_c <= 0 || thermal_limit.valid_max_c <= thermal_limit.valid_min_c) {
            throw ConfigError("thermal_limit: gain_percent_per_c > 0, valid_max_c > valid_min_c");
        }
        if (thermal_limit.hysteresis_c < 0 || thermal_limit.step_percent < 1 ||
            thermal_limit.step_percent > 50 || thermal_limit.min_percent < 10 ||
            thermal_limit.min_percent > 100) {
            throw ConfigError("thermal_limit: hysteresis_c >= 0, step_percent 1..50, min_percent 10..100");
        }
    }

    if (white_point_calibration.wp_adjust.enabled) {
        const auto& wpa = white_point_calibration.wp_adjust;
        if (wpa.file_path.empty()) {
            throw ConfigError("white_point_calibration.wp_adjust.file_path "
                              "cannot be empty when enabled");
        }
        if (wpa.i2c_address < 0x03 || wpa.i2c_address > 0x77) {
            throw ConfigError("white_point_calibration.wp_adjust.i2c_address "
                              "must be a 7-bit I2C address (0x03-0x77)");
        }
        if (wpa.page < 0 || wpa.page > 0xFF) {
            throw ConfigError("white_point_calibration.wp_adjust.page "
                              "must be between 0 and 255");
        }
        if (wpa.commit_timeout_ms < 0) {
            throw ConfigError("white_point_calibration.wp_adjust."
                              "commit_timeout_ms must be >= 0");
        }
    }

    // Validate socket configuration
    if (control.tcp_socket.listen_port < 1 || control.tcp_socket.listen_port > 65535) {
        throw ConfigError("control.tcp_socket.listen_port must be between 1 and 65535");
    }
    if (control.tcp_socket.listen_address.empty()) {
        throw ConfigError("control.tcp_socket.listen_address cannot be empty");
    }
    if (control.unix_socket.path.empty()) {
        throw ConfigError("control.unix_socket.path cannot be empty");
    }
    // Validate Unix socket permissions format (should be octal string like "0660")
    if (!control.unix_socket.permissions.empty()) {
        if (control.unix_socket.permissions.length() < 3 || control.unix_socket.permissions.length() > 4) {
            throw ConfigError("control.unix_socket.permissions must be 3-4 digit octal string (e.g., '0660')");
        }
        for (char c : control.unix_socket.permissions) {
            if (c < '0' || c > '7') {
                throw ConfigError("control.unix_socket.permissions must contain only octal digits (0-7)");
            }
        }
    }
    if (control.unix_socket.owner.empty()) {
        throw ConfigError("control.unix_socket.owner cannot be empty");
    }
    if (control.unix_socket.group.empty()) {
        throw ConfigError("control.unix_socket.group cannot be empty");
    }

    // Validate log level
    if (control.log_level != "trace" && control.log_level != "debug" &&
        control.log_level != "info" && control.log_level != "warn" &&
        control.log_level != "error") {
        throw ConfigError("control.log_level must be one of: trace, debug, info, warn, error");
    }
}

} // namespace als_dimmer
