#ifndef ALS_DIMMER_HUB_CLIENT_HPP
#define ALS_DIMMER_HUB_CLIENT_HPP

namespace als_dimmer {

// The display-hub transport (display-hub docs/display-hub-implementation-plan.md §7).
//
// When als-dimmer runs in hub mode, every I2C transaction of the FPGA sensors, the I2C dimmer
// output and the modules (ld_profile, privacy_mode, privacy_light, wp_adjust restore, the
// thermal temperature source) goes to the display-hub service as one request instead of to
// /dev/i2c-* directly. Each of those classes takes a HubClient* (null = direct I2C, as always)
// and has one early `if (hub_)` branch per transaction function; the direct code below the
// branch is unchanged.
//
// This header only declares the type. With no HubClient (a null pointer everywhere) als-dimmer
// is the direct-I2C program it has always been.
class HubClient;

}  // namespace als_dimmer

#endif  // ALS_DIMMER_HUB_CLIENT_HPP
