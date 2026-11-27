#ifndef ALS_DIMMER_INTERFACES_HPP
#define ALS_DIMMER_INTERFACES_HPP

#include <string>

namespace als_dimmer {

/**
 * Abstract interface for ambient light sensors
 */
class SensorInterface {
public:
    virtual ~SensorInterface() = default;

    /**
     * Initialize sensor (open device, configure registers, etc.)
     * @return true on success, false on failure
     */
    virtual bool init() = 0;

    /**
     * Read current lux value
     * @return lux value on success, negative value on error
     */
    virtual float readLux() = 0;

    /**
     * Check if sensor is healthy (not timed out, responding correctly)
     * @return true if sensor is healthy
     */
    virtual bool isHealthy() const = 0;

    /**
     * Get sensor type name for logging
     * @return sensor type string
     */
    virtual std::string getType() const = 0;
};

/**
 * Abstract interface for brightness output devices
 */
class OutputInterface {
public:
    virtual ~OutputInterface() = default;

    /**
     * Initialize output (open device, detect display, etc.)
     * @return true on success, false on failure
     */
    virtual bool init() = 0;

    /**
     * Set brightness (0-100)
     * @param brightness Brightness value (0-100)
     * @return true on success, false on failure
     */
    virtual bool setBrightness(int brightness) = 0;

    /**
     * Get current brightness (0-100)
     * @return brightness on success, negative value on error
     */
    virtual int getCurrentBrightness() = 0;

    /**
     * Make the next setBrightness() write to the device even when the value equals the cached
     * one. Called when the display came back (FPGA restarted after a display power cycle or a
     * link loss): the device is at its power-up level while the cache still holds the old value.
     * Outputs without a skip-if-unchanged cache need nothing.
     */
    virtual void forceNextWrite() {}

    /**
     * Get output type name for logging
     * @return output type string
     */
    virtual std::string getType() const = 0;

    /**
     * Restore FPGA white-point registers when the output supports them.
     *
     * The default implementation is intentionally unsupported so non-FPGA
     * outputs keep their existing behavior.
     */
    virtual bool setWhitePoint(int wpx, int wpy, int wpz) {
        (void)wpx;
        (void)wpy;
        (void)wpz;
        return false;
    }
};

} // namespace als_dimmer

#endif // ALS_DIMMER_INTERFACES_HPP
