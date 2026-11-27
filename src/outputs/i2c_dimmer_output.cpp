#include "als-dimmer/outputs/i2c_dimmer_output.hpp"
#include <iostream>
#include <memory>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <linux/i2c-dev.h>
#include <cstring>
#include <cerrno>
#include <algorithm>
#include <cstdint>   // uint8_t/uint16_t below; not pulled in transitively by GCC 14+

namespace als_dimmer {

I2CDimmerOutput::I2CDimmerOutput(const std::string& device, uint8_t address, DimmerType type,
                                 int max_native, HubClient* hub)
    : device_(device)
    , address_(address)
    , type_(type)
    , fd_(-1)
    , current_brightness_(0)
    , hub_(hub) {

    // Set parameters based on dimmer type
    if (type_ == DimmerType::DIMMER_200) {
        max_native_brightness_ = 200;
        command_byte_ = 0x28;
    } else if (type_ == DimmerType::DIMMER_800) {
        max_native_brightness_ = 800;
        command_byte_ = 0x35;
    } else {  // DIMMER_2048
        max_native_brightness_ = 2048;
        command_byte_ = 0x35;
    }

    // An explicit output.value_range[1] overrides the type default.  The
    // register behind command 0x35 is a raw PWM duty compare value, and its
    // full scale belongs to the FPGA bitstream, not to this driver: on
    // 12.3"-NQ1.1 the documented range is 0x000-0x800 while the bitstream as
    // measured keeps responding linearly to about 0x0C8F.  Rather than add a
    // type per panel, take the number from the config the way ioc_tcon and
    // fpga_sysfs_dimmer already do.
    //
    // Refuse what an encoding cannot express, instead of clamping silently:
    // decimalToBCD16() saturates at 999, so a DIMMER_800 asked for more would
    // quietly stop at 0x0999 and the panel would sit dimmer than the config
    // says, with nothing to read in a log. DIMMER_200 sends one byte.
    if (max_native > 0 && max_native != max_native_brightness_) {
        int limit = 0;
        if (type_ == DimmerType::DIMMER_200) {
            limit = 255;
        } else if (type_ == DimmerType::DIMMER_800) {
            limit = 999;      // decimalToBCD16 cannot encode more
        } else {
            limit = 65535;    // 2-byte binary
        }

        if (max_native > limit) {
            std::cerr << "[I2CDimmer]  value_range max " << max_native
                      << " exceeds what " << getType() << " can encode (" << limit
                      << "); keeping " << max_native_brightness_ << "\n";
        } else {
            std::cout << "[I2CDimmer]  native full scale overridden: "
                      << max_native_brightness_ << " -> " << max_native
                      << " (from output.value_range)\n";
            max_native_brightness_ = max_native;
        }
    }
}

I2CDimmerOutput::~I2CDimmerOutput() {
    if (fd_ >= 0) {
        close(fd_);
    }
}

bool I2CDimmerOutput::init() {
    if (hub_) return initHub();
    // Open I2C device
    fd_ = open(device_.c_str(), O_RDWR);
    if (fd_ < 0) {
        std::cerr << "[I2CDimmer]  Failed to open " << device_ << ": " << strerror(errno) << "\n";
        return false;
    }

    // Set I2C slave address
    if (ioctl(fd_, I2C_SLAVE, address_) < 0) {
        std::cerr << "[I2CDimmer]  Failed to set I2C slave address 0x"
                  << std::hex << static_cast<int>(address_) << std::dec
                  << ": " << strerror(errno) << "\n";
        close(fd_);
        fd_ = -1;
        return false;
    }

    std::cout << "[I2CDimmer]  Initialized on " << device_
              << " at address 0x" << std::hex << static_cast<int>(address_) << std::dec
              << " (type: " << getType()
              << ", range: 0-" << max_native_brightness_ << ")\n";

    return true;
}

bool I2CDimmerOutput::setBrightness(int brightness) {
    // Clamp to valid range
    brightness = std::max(0, std::min(100, brightness));

    // Skip redundant I2C writes if value hasn't changed
    if (brightness == current_brightness_ && !force_write_) {
        return true;
    }

    // Scale to native brightness
    int native_value = scaleToNative(brightness);

    // Write to I2C dimmer
    if (writeI2CBrightness(native_value)) {
        current_brightness_ = brightness;
        force_write_ = false;
        return true;
    }

    return false;
}

int I2CDimmerOutput::getCurrentBrightness() {
    // Return cached brightness (hardware doesn't support readback)
    return current_brightness_;
}

std::string I2CDimmerOutput::getType() const {
    switch (type_) {
        case DimmerType::DIMMER_200:  return "dimmer200";
        case DimmerType::DIMMER_800:  return "dimmer800";
        case DimmerType::DIMMER_2048: return "dimmer2048";
    }
    return "unknown";
}

// Static helper function to convert decimal to BCD format (16-bit)
// Converts 0-999 decimal to two BCD bytes
// Example: 456 -> msb=0x04 (thousands=0, hundreds=4), lsb=0x56 (tens=5, ones=6)
static void decimalToBCD16(int value, uint8_t& msb, uint8_t& lsb) {
    // Clamp to valid range (0-999 for 3-digit BCD)
    value = std::max(0, std::min(999, value));

    // Extract decimal digits
    int thousands = (value / 1000) % 10;
    int hundreds = (value / 100) % 10;
    int tens = (value / 10) % 10;
    int ones = value % 10;

    // Pack into BCD bytes
    // MSB: [thousands:4bits][hundreds:4bits]
    // LSB: [tens:4bits][ones:4bits]
    msb = static_cast<uint8_t>((thousands << 4) | hundreds);
    lsb = static_cast<uint8_t>((tens << 4) | ones);
}

bool I2CDimmerOutput::writeI2CBrightness(int native_value) {
    if (fd_ < 0 && !hub_) {
        std::cerr << "[I2CDimmer]  I2C device not initialized\n";
        return false;
    }

    // Clamp to native range
    native_value = std::max(0, std::min(max_native_brightness_, native_value));

    uint8_t buffer[7];  // Max size for dimmer800
    int buffer_len;

    // Build I2C command based on dimmer type
    // Common header: 0x00 0x00 0x00
    buffer[0] = 0x00;
    buffer[1] = 0x00;
    buffer[2] = 0x00;
    buffer[3] = command_byte_;

    if (type_ == DimmerType::DIMMER_200) {
        // dimmer200: 5 bytes total (header + command + 1-byte value)
        // NOTE: Current FPGA firmware for dimmer200 is inconsistent
        // Keeping binary encoding for now until FPGA firmware is clarified
        buffer[4] = static_cast<uint8_t>(native_value);
        buffer_len = 5;
    } else if (type_ == DimmerType::DIMMER_800) {
        // dimmer800: 6 bytes total (header + command + 2-byte BCD value)
        // FPGA expects BCD encoding for register 0x35
        // Convert decimal to BCD (e.g., 456 -> 0x04 0x56)
        uint8_t msb, lsb;
        decimalToBCD16(native_value, msb, lsb);
        buffer[4] = msb;  // BCD: thousands and hundreds
        buffer[5] = lsb;  // BCD: tens and ones
        buffer_len = 6;
    } else {
        // dimmer2048: 6 bytes total (header + command + 2-byte binary big-endian)
        buffer[4] = static_cast<uint8_t>((native_value >> 8) & 0xFF);
        buffer[5] = static_cast<uint8_t>(native_value & 0xFF);
        buffer_len = 6;
    }

    if (hub_) return writeHub(buffer, buffer_len, false);
    // Write to I2C device
    ssize_t result = write(fd_, buffer, buffer_len);
    if (result != buffer_len) {
        std::cerr << "[I2CDimmer]  I2C write failed (wrote " << result << " of " << buffer_len
                  << " bytes): " << strerror(errno) << "\n";
        return false;
    }

    return true;
}

bool I2CDimmerOutput::setWhitePoint(int wpx, int wpy, int wpz) {
    if (!writeWhitePointRegister(REG_WP_X, wpx)) {
        return false;
    }
    if (!writeWhitePointRegister(REG_WP_Y, wpy)) {
        return false;
    }
    if (!writeWhitePointRegister(REG_WP_Z, wpz)) {
        return false;
    }

    std::cout << "[I2CDimmer]  Applied white-point calibration: "
              << "wpx=" << wpx << " wpy=" << wpy << " wpz=" << wpz << "\n";
    return true;
}

bool I2CDimmerOutput::writeWhitePointRegister(uint8_t reg, int value) {
    if (fd_ < 0 && !hub_) {
        std::cerr << "[I2CDimmer]  I2C device not initialized\n";
        return false;
    }
    if (value < 0 || value > 256) {
        std::cerr << "[I2CDimmer]  Invalid white-point value " << value
                  << " for register 0x" << std::hex << static_cast<int>(reg)
                  << std::dec << " (expected 0-256)\n";
        return false;
    }

    uint8_t buffer[6] = {
        0x00,
        0x00,
        0x00,
        reg,
        static_cast<uint8_t>((value >> 8) & 0xFF),
        static_cast<uint8_t>(value & 0xFF)
    };

    if (hub_) return writeHub(buffer, static_cast<int>(sizeof(buffer)), true);
    ssize_t result = write(fd_, buffer, sizeof(buffer));
    if (result != static_cast<ssize_t>(sizeof(buffer))) {
        std::cerr << "[I2CDimmer]  White-point I2C write failed for register 0x"
                  << std::hex << static_cast<int>(reg) << std::dec
                  << " (wrote " << result << " of " << sizeof(buffer)
                  << " bytes): " << strerror(errno) << "\n";
        return false;
    }

    return true;
}

// init() in hub mode: nothing to open, and no hub call (review R9: init must not fail because the
// hub is down; that shows up as failed writes). The same log line as the direct init().
bool I2CDimmerOutput::initHub() {
    std::cout << "[I2CDimmer]  Initialized on " << device_
              << " at address 0x" << std::hex << static_cast<int>(address_) << std::dec
              << " (type: " << getType()
              << ", range: 0-" << max_native_brightness_ << ")\n";
    return true;
}

// The final write() of writeI2CBrightness() / writeWhitePointRegister() through the hub: the buffer
// the direct code built is 00 00 00 <reg> <data...>; the hub frames it the same way (fpga.write,
// legacy slave). The failure lines are the direct ones (a failed write() returns -1).
bool I2CDimmerOutput::writeHub(const uint8_t* buffer, int buffer_len, bool white_point) {
    if (hub_->fpgaWrite(HubClient::Slave::Legacy, 0, buffer[3], buffer + 4, buffer_len - 4)) {
        return true;
    }
    const int e = errno;
    if (white_point) {
        std::cerr << "[I2CDimmer]  White-point I2C write failed for register 0x"
                  << std::hex << static_cast<int>(buffer[3]) << std::dec
                  << " (wrote " << -1 << " of " << buffer_len
                  << " bytes): " << strerror(e) << "\n";
    } else {
        std::cerr << "[I2CDimmer]  I2C write failed (wrote " << -1 << " of " << buffer_len
                  << " bytes): " << strerror(e) << "\n";
    }
    return false;
}

int I2CDimmerOutput::scaleToNative(int percent) const {
    // Scale 0-100% to native range (0-200, 0-800, or 0-2048)
    return static_cast<int>((percent / 100.0) * max_native_brightness_);
}

// Factory function
std::unique_ptr<OutputInterface> createI2CDimmerOutput(const std::string& device,
                                                        uint8_t address,
                                                        const std::string& type,
                                                        int max_native,
                                                        HubClient* hub) {
    I2CDimmerOutput::DimmerType dimmer_type;

    if (type == "dimmer200") {
        dimmer_type = I2CDimmerOutput::DimmerType::DIMMER_200;
    } else if (type == "dimmer800") {
        dimmer_type = I2CDimmerOutput::DimmerType::DIMMER_800;
    } else if (type == "dimmer2048") {
        dimmer_type = I2CDimmerOutput::DimmerType::DIMMER_2048;
    } else {
        std::cerr << "[I2CDimmer]  Unknown dimmer type: " << type << "\n";
        return nullptr;
    }

    return std::make_unique<I2CDimmerOutput>(device, address, dimmer_type, max_native, hub);
}

} // namespace als_dimmer
