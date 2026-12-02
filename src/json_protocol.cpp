#include "als-dimmer/json_protocol.hpp"
#include <sstream>

namespace als_dimmer {
namespace protocol {

ParsedCommand parseCommand(const std::string& json_str) {
    ParsedCommand cmd;

    // Parse JSON string
    json j = json::parse(json_str);

    // Check protocol version
    if (j.contains("version")) {
        cmd.version = j["version"].get<std::string>();
    } else {
        cmd.version = "unknown";
    }

    // Get command type
    if (!j.contains("command")) {
        cmd.type = CommandType::UNKNOWN;
        return cmd;
    }

    std::string command_str = j["command"].get<std::string>();

    // Map command string to CommandType
    if (command_str == "get_status") {
        cmd.type = CommandType::GET_STATUS;
    } else if (command_str == "set_mode") {
        cmd.type = CommandType::SET_MODE;
    } else if (command_str == "set_brightness") {
        cmd.type = CommandType::SET_BRIGHTNESS;
    } else if (command_str == "adjust_brightness") {
        cmd.type = CommandType::ADJUST_BRIGHTNESS;
    } else if (command_str == "get_config") {
        cmd.type = CommandType::GET_CONFIG;
    } else if (command_str == "get_absolute_brightness") {
        cmd.type = CommandType::GET_ABSOLUTE_BRIGHTNESS;
    } else if (command_str == "set_absolute_brightness") {
        cmd.type = CommandType::SET_ABSOLUTE_BRIGHTNESS;
    } else if (command_str == "get_calibration_info") {
        cmd.type = CommandType::GET_CALIBRATION_INFO;
    } else if (command_str == "get_ld_status") {
        cmd.type = CommandType::GET_LD_STATUS;
    } else if (command_str == "set_ld_dynamic") {
        cmd.type = CommandType::SET_LD_DYNAMIC;
    } else if (command_str == "get_privacy_status") {
        cmd.type = CommandType::GET_PRIVACY_STATUS;
    } else if (command_str == "set_privacy_level") {
        cmd.type = CommandType::SET_PRIVACY_LEVEL;
    } else if (command_str == "get_privacy_mode") {
        cmd.type = CommandType::GET_PRIVACY_MODE;
    } else if (command_str == "set_privacy_mode") {
        cmd.type = CommandType::SET_PRIVACY_MODE;
    } else if (command_str == "hold") {
        cmd.type = CommandType::HOLD;
    } else if (command_str == "release") {
        cmd.type = CommandType::RELEASE;
    } else {
        cmd.type = CommandType::UNKNOWN;
    }

    // Extract parameters if present
    if (j.contains("params")) {
        cmd.params = j["params"];
    } else {
        cmd.params = json::object();
    }

    return cmd;
}

std::string generateResponse(ResponseStatus status,
                            const std::string& message,
                            const json& data) {
    json response;
    response["version"] = PROTOCOL_VERSION;
    response["status"] = responseStatusToString(status);
    response["message"] = message;

    if (!data.empty()) {
        response["data"] = data;
    }

    return response.dump();
}

void addLuxAge(json& extra, int64_t lux_age_ms) {
    extra["lux_age_ms"] = lux_age_ms >= 0 ? json(lux_age_ms) : json(nullptr);
    if (lux_age_ms < 0) extra["lux"] = nullptr;
}

std::string generateStatusResponse(const std::string& mode,
                                   int current_brightness,
                                   float current_lux,
                                   const std::string& current_zone,
                                   const std::string& sensor_status,
                                   bool calibrated,
                                   double nits,
                                   bool thermal_enabled,
                                   bool thermal_has_reading,
                                   double backlight_temp_c,
                                   double thermal_factor,
                                   const json& extra) {
    json data;
    data["mode"] = mode;  // Now accepts: "auto", "manual", or "manual_temporary"
    data["brightness"] = current_brightness;
    data["lux"] = current_lux;
    data["zone"] = current_zone;
    data["sensor_status"] = sensor_status;  // "available" or "unavailable"
    data["calibrated"] = calibrated;
    if (calibrated) {
        data["nits"] = nits;
    } else {
        data["nits"] = nullptr;
    }
    // Thermal compensation diagnostics. thermal_enabled tells the client
    // whether the feature is configured; the temp/factor fields surface
    // live data only when there's actually a non-stale reading. Crucially
    // backlight_temp_c stays null (not 0.0) when no reading has succeeded -
    // a 0.0 reading would look like a legitimate sub-freezing measurement.
    data["thermal_enabled"] = thermal_enabled;
    if (thermal_enabled && thermal_has_reading) {
        data["backlight_temp_c"] = backlight_temp_c;
        data["thermal_factor"] = thermal_factor;
    } else {
        data["backlight_temp_c"] = nullptr;
        data["thermal_factor"] = nullptr;
    }
    for (auto it = extra.begin(); it != extra.end(); ++it) {
        data[it.key()] = it.value();
    }

    return generateResponse(ResponseStatus::SUCCESS,
                          "Status retrieved successfully",
                          data);
}

std::string generateConfigResponse(const json& config_data) {
    return generateResponse(ResponseStatus::SUCCESS,
                          "Configuration retrieved successfully",
                          config_data);
}

std::string generateErrorResponse(const std::string& error_message,
                                 const std::string& error_code) {
    json data;
    if (!error_code.empty()) {
        data["error_code"] = error_code;
    }

    return generateResponse(ResponseStatus::ERROR,
                          error_message,
                          data);
}

std::string generateErrorResponse(const std::string& error_message,
                                 const std::string& error_code,
                                 const json& extra) {
    json data = extra.is_object() ? extra : json::object();
    if (!error_code.empty()) data["error_code"] = error_code;
    return generateResponse(ResponseStatus::ERROR, error_message, data);
}

std::string commandTypeToString(CommandType type) {
    switch (type) {
        case CommandType::GET_STATUS:
            return "get_status";
        case CommandType::SET_MODE:
            return "set_mode";
        case CommandType::SET_BRIGHTNESS:
            return "set_brightness";
        case CommandType::ADJUST_BRIGHTNESS:
            return "adjust_brightness";
        case CommandType::GET_CONFIG:
            return "get_config";
        case CommandType::GET_ABSOLUTE_BRIGHTNESS:
            return "get_absolute_brightness";
        case CommandType::SET_ABSOLUTE_BRIGHTNESS:
            return "set_absolute_brightness";
        case CommandType::GET_CALIBRATION_INFO:
            return "get_calibration_info";
        case CommandType::GET_LD_STATUS:
            return "get_ld_status";
        case CommandType::SET_LD_DYNAMIC:
            return "set_ld_dynamic";
        case CommandType::GET_PRIVACY_STATUS:
            return "get_privacy_status";
        case CommandType::SET_PRIVACY_LEVEL:
            return "set_privacy_level";
        case CommandType::GET_PRIVACY_MODE:
            return "get_privacy_mode";
        case CommandType::SET_PRIVACY_MODE:
            return "set_privacy_mode";
        case CommandType::HOLD:
            return "hold";
        case CommandType::RELEASE:
            return "release";
        case CommandType::UNKNOWN:
        default:
            return "unknown";
    }
}

std::string responseStatusToString(ResponseStatus status) {
    switch (status) {
        case ResponseStatus::SUCCESS:
            return "success";
        case ResponseStatus::ERROR:
            return "error";
        case ResponseStatus::INVALID_COMMAND:
            return "invalid_command";
        case ResponseStatus::INVALID_PARAMS:
            return "invalid_params";
        default:
            return "unknown";
    }
}

} // namespace protocol
} // namespace als_dimmer
