# ALS-Dimmer

Ambient Light Sensor Based Display Brightness Control daemon.

## Quick Start on Raspberry Pi 4

### Prerequisites

```bash
# Install build dependencies
sudo apt-get update
sudo apt-get install -y git build-essential cmake pkg-config
sudo apt-get install -y libi2c-dev i2c-tools
sudo apt-get install -y libddcutil-dev  # For DDC/CI monitor support

# Enable I2C
sudo raspi-config
# Interface Options → I2C → Enable
# Reboot if needed
```

### Build

```bash
git clone https://github.com/hackboxguy/als-dimmer.git
cd ~/als-dimmer
cmake -H. -BOutput -DUSE_DDCUTIL=ON -DINSTALL_SYSTEMD_SERVICE=ON -DCONFIG_FILE=config_opti4001_ddcutil.json -DCMAKE_INSTALL_PREFIX=/home/pi/als-dimmer-install/
cmake --build Output -- install -j$(nproc)
sudo systemctl enable /home/pi/als-dimmer-install/lib/systemd/system/als-dimmer.service
sudo systemctl restart als-dimmer.service
 ~/als-dimmer-install/bin/als-dimmer-client --status
 
# Basic build (no DDC/CI support)
cmake -DCMAKE_BUILD_TYPE=Release ..

# With DDC/CI support for monitors
cmake -DUSE_DDCUTIL=ON -DCMAKE_BUILD_TYPE=Release ..

# With systemd service installation
cmake -DUSE_DDCUTIL=ON \
      -DINSTALL_SYSTEMD_SERVICE=ON \
      -DCMAKE_INSTALL_PREFIX=/usr \
      -DCMAKE_BUILD_TYPE=Release ..

# Compile
make -j$(nproc)

# Install (optional, for systemd service)
sudo make install
```

**CMake Configuration Options:**

| Option | Default | Description |
|--------|---------|-------------|
| `USE_DDCUTIL` | OFF | Enable DDC/CI monitor support via libddcutil |
| `INSTALL_SYSTEMD_SERVICE` | OFF | Install systemd service file |
| `CONFIG_FILE` | config_opti4001_ddcutil.json | Default config file to use |
| `CMAKE_INSTALL_PREFIX` | /usr/local | Installation directory prefix |
| `CMAKE_BUILD_TYPE` | Release | Build type (Release, Debug, RelWithDebInfo) |

**Examples:**

```bash
# Development build with debug symbols
cmake -DUSE_DDCUTIL=ON -DCMAKE_BUILD_TYPE=RelWithDebInfo ..

# Production install with systemd and custom config
cmake -DUSE_DDCUTIL=ON \
      -DINSTALL_SYSTEMD_SERVICE=ON \
      -DCONFIG_FILE=config_fpga_opti4001_dimmer200.json \
      -DCMAKE_INSTALL_PREFIX=/usr \
      -DCMAKE_BUILD_TYPE=Release ..
make -j4
sudo make install
sudo systemctl enable als-dimmer
sudo systemctl start als-dimmer
```

### Verify Hardware

```bash
# Check I2C devices
i2cdetect -y 1

# Should see OPTI4001 at address 0x44 (or 0x45)
# Example output:
#      0  1  2  3  4  5  6  7  8  9  a  b  c  d  e  f
# 40: -- -- -- -- 44 -- -- -- -- -- -- -- -- -- -- --

# Test DDC/CI monitor (if applicable)
ddcutil detect
ddcutil getvcp 10  # Get current brightness
```

### Run

```bash
# Run with OPTI4001 sensor and DDC/CI monitor
./als-dimmer --config ../configs/config_opti4001_ddcutil.json --foreground

# Run with CAN ALS sensor (requires SocketCAN setup)
sudo ip link set up can0 type can bitrate 500000
./als-dimmer --config ../configs/config_can_als_file.json --foreground

# Run in simulation mode (for testing without hardware)
./als-dimmer --config ../configs/config_simulation.json --foreground
```

### Control the Daemon

#### Using the Client Utility

The `als-dimmer-client` provides a convenient command-line interface for controlling the daemon:

```bash
# Get daemon status (mode, brightness, lux, zone)
./als-dimmer-client --status

# Get current brightness
./als-dimmer-client --brightness

# Set brightness to 75%
./als-dimmer-client --brightness=75

# Adjust brightness by +10%
./als-dimmer-client --adjust=10

# Get current mode
./als-dimmer-client --mode

# Switch to manual mode
./als-dimmer-client --mode=manual

# Switch to auto mode
./als-dimmer-client --mode=auto

# Connect via Unix socket (lower latency)
./als-dimmer-client --use-unix-socket --status

# Connect to remote daemon
./als-dimmer-client --ip=192.168.1.100 --port=9000 --status

# Get raw JSON response
./als-dimmer-client --status --json
```

##### Absolute brightness (nits)

When a brightness-to-nits calibration table is loaded (see `brightness_to_nits` in
the config and `tools/als-dimmer-sweep.py`), the daemon can also report and accept
absolute luminance in nits:

```bash
# Discover the LUT range so a UI can size its slider
./als-dimmer-client --max-brightness        # e.g. 1119.8
./als-dimmer-client --min-brightness        # e.g. 0.05

# Read the panel's current absolute luminance
./als-dimmer-client --absolute-brightness   # e.g. 749.2

# Set a target in nits (clamped to LUT range, returns the % the daemon used)
./als-dimmer-client --absolute-brightness=750

# Inspect the loaded LUT (label, output_type tag, row count)
./als-dimmer-client --calibration-info
```

When no LUT is loaded, the numeric queries print `(uncalibrated)` to stderr and
exit with code 6, so scripts can probe with `if als-dimmer-client --max-brightness`.
`set_absolute_brightness` errors with `CALIBRATION_NOT_LOADED` to avoid fabricating
a nits-to-% mapping.

#### Using the JSON Protocol Directly

The daemon supports both TCP and Unix domain sockets with a JSON-based protocol:

```bash
# Get full status (mode, brightness, lux, zone)
printf '{"version":"1.0","command":"get_status"}' | nc -w 1 localhost 9000

# Response (in AUTO mode):
# {"version":"1.0","status":"success","message":"Status retrieved successfully","data":{"mode":"auto","brightness":75,"lux":450.5,"zone":"indoor"}}

# Response (in MANUAL_TEMPORARY mode, after setting brightness in AUTO):
# {"version":"1.0","status":"success","message":"Status retrieved successfully","data":{"mode":"manual_temporary","brightness":80,"lux":450.5,"zone":"indoor"}}

# Response (in MANUAL mode, after explicit mode change):
# {"version":"1.0","status":"success","message":"Status retrieved successfully","data":{"mode":"manual","brightness":50,"lux":450.5,"zone":"indoor"}}

# Get configuration
printf '{"version":"1.0","command":"get_config"}' | nc -w 1 localhost 9000

# Manual brightness adjustment (auto-resumes after 60 seconds)
printf '{"version":"1.0","command":"set_brightness","params":{"brightness":75}}' | nc -w 1 localhost 9000

# Adjust brightness by delta
printf '{"version":"1.0","command":"adjust_brightness","params":{"delta":10}}' | nc -w 1 localhost 9000

# Switch to sticky manual mode
printf '{"version":"1.0","command":"set_mode","params":{"mode":"manual"}}' | nc -w 1 localhost 9000

# Resume automatic control
printf '{"version":"1.0","command":"set_mode","params":{"mode":"auto"}}' | nc -w 1 localhost 9000

# Test via Unix socket (same commands, lower latency)
printf '{"version":"1.0","command":"get_status"}' | nc -w 1 -U /tmp/als-dimmer.sock
```

**Available Commands:**
- `get_status` - Get system status (mode, brightness, lux, zone, sensor_status, calibrated, nits,
  `calibration_source`, `lux_age_ms`). `lux_age_ms` is the age of the last valid sensor read
  (`null` before the first): it grows while the sensor is not read (manual mode with
  `minimal_i2c`) or its reads fail, so a client can tell that `lux` is stale.
- `get_config` - Get configuration (mode, manual_brightness, last_auto_brightness, output_type, calibration metadata)
- `set_mode` - Set operating mode (`"auto"` or `"manual"`). Rejected with `SENSOR_UNAVAILABLE` when AUTO is requested but no sensor is reachable.
- `set_brightness` - Set brightness (0-100, triggers MANUAL_TEMPORARY in AUTO mode)
- `adjust_brightness` - Adjust brightness by delta value (-100 to +100)
- `get_absolute_brightness` - Get current brightness in nits, with `calibration_source`. Returns `{"nits": null, "calibrated": false}` when no LUT is loaded.
- `set_absolute_brightness` - Set brightness via a target in nits (`{"nits": 750}`). Inverse-interpolates through the loaded LUT to a brightness %. Out-of-range targets are clamped with a `clamped: true` flag. Errors `CALIBRATION_NOT_LOADED` when no LUT is loaded.
- `get_calibration_info` - Get LUT diagnostics: `min_nits`, `max_nits`, `label`, `output_type`, `row_count`, and where the table came from: `calibration_source`, `calibration_unit`, `calibration_timestamp`. Returns `{"calibrated": false}` when uncalibrated. Also reports thermal-compensation state when enabled (`thermal_enabled`, `backlight_temp_c`, `thermal_factor`, `thermal_reference_temp_c`, `thermal_factor_min`/`_max`, `thermal_label`, `thermal_source`, `thermal_unit`, `thermal_timestamp`).
- **Where a table came from** (`calibration_source`, `thermal_source`), from the table's
  `# provenance=` line: `measured` (swept or measured on this unit: the Pi's Brightness
  Calibration, `tools/als-dimmer-sweep.py` and `tools/thermal-factor.py` write it by default, with
  `# unit=` when they know the unit), `reference` (every table in `calibrations/`, shipped with the
  image: another unit of the type, 5-15 % per-unit variation), `unknown` (no such line: tables
  written before provenance existed, which includes the copies already seeded onto a device). Only
  `measured` makes `nits` trustworthy for this unit; `calibrated` only says a table is loaded.

## Operating Modes

The daemon supports three operating modes with seamless transitions:

- **AUTO**: Continuous sensor reading → automatic brightness adjustment based on ambient light
- **MANUAL**: Persistent manual brightness (survives daemon restarts)
- **MANUAL_TEMPORARY**: Temporary manual override with automatic return to AUTO mode after timeout (default: 60 seconds)

**Mode Behavior:**
- Setting brightness while in AUTO mode → Switches to MANUAL_TEMPORARY (allows quick adjustments without permanent mode change)
- Explicitly setting mode to "manual" → Switches to persistent MANUAL mode
- MANUAL_TEMPORARY timeout expires → Automatically returns to AUTO mode
- Status response exposes all three modes including the transitional `manual_temporary` state

### Sensor unavailable → MANUAL fallback

If the ALS sensor fails to initialize (no hardware wired, wrong I2C bus, etc.) or
goes unhealthy at runtime for longer than `control.sensor_failure_timeout_sec`
(default 30s), the daemon swaps in a `NullSensor` and forces MANUAL mode so the
display stays controllable from the slider. `get_status` reports
`"sensor_status": "unavailable"` in this state and `set_mode auto` is rejected
with `SENSOR_UNAVAILABLE` until the daemon is restarted with a working sensor.

### Explicit "no sensor" — `sensor.type: "null"`

Configs that intentionally have no ALS (e.g. the secondary instance in
dual-display compare mode, see below) set `sensor.type` to `"null"`. The daemon
skips sensor init entirely and goes straight into MANUAL mode via the same
fallback path described above. There are no required sub-fields under `sensor`
in this case. AUTO mode is never reachable on such an instance — the daemon
exists purely to be driven over the socket API.

## Dual-instance compare mode

For side-by-side comparison of two displays driven from the same Pi (e.g. a
local-dimming panel and a BOE edge-lit panel through an HDMI splitter), a
second als-dimmer instance can run alongside the primary. The secondary
instance:

- Has **no ambient light sensor of its own** (`sensor.type: "null"`) — the
  primary owns the OPT4001. Each display's brightness is set independently by
  an external compare app that knows both panels' calibrated nits curves.
- Listens on a **separate TCP port and unix socket** (`9001` and
  `/tmp/als-dimmer-pwm.sock` in the shipped config) and uses a separate state
  file (`/tmp/als-dimmer-pwm-state.json`).
- Has **streamdeck notifications disabled** — the streamdeck UI is wired to
  the primary instance only; in dual-display mode the external compare app is
  authoritative.

The shipped pair is `config_opti4001_boe_i2c_pwm.json` (single-mode primary
for the BOE panel) plus `config_opti4001_boe_i2c_pwm_secondary.json` and the
`als-dimmer-pwm.service` unit (secondary, dual-mode). Both unit files install
unconditionally when `INSTALL_SYSTEMD_SERVICE=ON`; only the primary is enabled
by default.

**Activation flow** (typically driven from the external compare app):

```sh
# Start the secondary
sudo systemctl start als-dimmer-pwm.service

# External app then commands both daemons:
#   - set_mode "manual" on each (so neither auto-resumes)
#   - set_absolute_brightness <nits> on each (calibrated per display)

# When done comparing
sudo systemctl stop als-dimmer-pwm.service
```

The secondary boots straight into MANUAL with `fallback_brightness` until the
external app's first `set_brightness` / `set_absolute_brightness` call. If the
app crashes mid-session, the secondary keeps holding the last commanded value
— `systemctl stop` cleans up.

**One caveat:** mode changes made via the streamdeck (or any tool talking only
to the primary's socket on `9000` / `/tmp/als-dimmer.sock`) won't propagate to
the secondary. In dual-display compare mode, drive everything from the
external app, not from the streamdeck.

## Configuration

See `configs/` directory for sample configurations:
- `config_opti4001_ddcutil.json` - OPTI4001 sensor + DDC/CI monitor
- `config_opti4001_boepwm.json` - OPTI4001 sensor + BOE display via MPS MPQ3367 + Pi PWM (with reference brightness-to-nits LUT)
- `config_fpga_opti4001_dimmer2048.json` - Legacy FPGA-bridged OPTI4001 raw/scaled reader + FPGA dimmer (16-bit native)
- `config_fpga_opti4001_lux_dimmer2048.json` - Fixed-RTL FPGA OPTI4001 integer-lux reader + FPGA dimmer (16-bit native)
- `config_ioc_opt5001_tcon_ots17.json` - OTS-OLED 17.3" panel: OPT5001 read through the ioc-deserializer MCU + panel TCON brightness through the same MCU
- `config_ioc_opt5001_tcon_oledib17.json` - 17" OLED-IB panel: the same MCU path (display_manager v01.15+ finds its TCON at 0x62, range 11..2047); no OPT5001 fitted yet, so MANUAL only
- `config_ioc_qvue_3x.json` - 3x QVue display board running rh850-baremetal display_manager (release 1.15+): output `qvue_ioc`, all three displays through the IOC at 0x66 (OUT_REQ `0x0240+4i`, guarded and read back), range [20, 2047] with exponent 2.2; no ambient sensor, so MANUAL only (Stream Deck keys) It also keeps the QVue's **local dimming / pixel compensation** choice: the FPGA (UPDATE 0xD9+) powers up with both on and loses the choice at every reconfiguration (power cycle, FPGA update, GOLDEN fallback), so `qvue_ioc` re-applies `fpga-ldpc-state.json` (`/data/cluster/…`, else `/tmp/…`; written by the Stream Deck LD / PC keys and the Qt apps) through the MCU's PPSPI bridge (page 0 `0x2C` / `0x2D`). It polls FPGA_LINK + its DONE counter every 2 s and checks the FPGA every 10 s, at start-up and when the link comes back; it writes only what differs and reads it back a frame later, logging one line per re-apply. It stays out of the way: nothing on images before 0xD9, nothing while `/tmp/target-flash.lock` is held (flash scripts) or an FPGA flash session is open (bridge `0xF2`), and it takes the deck keys' `/tmp/fpga-ldpc.lock` non-blocking (never creating it). So the choice survives a rig power cycle without the Stream Deck attached.
- `config_null_qvue_3x.json` - 3x QVue on the stock firmware or qvue_legacy: output `qvue`, the vendor Set Dimming protocol at 0x32 (write-only: any read there hangs the stock MCU), range [40, 4095]; MANUAL only. On display_manager these writes fail with EIO. `als-dimmer-select-config.sh` (br-wrapper) picks between the two QVue configs from the MCU's firmware at start-up
- `config_can_als_file.json` - CAN ALS sensor + file output (for testing)
- `config_simulation.json` - File-based simulation for testing

### `ioc_opt5001` — ambient light through the ioc-deserializer MCU

For displays whose ambient sensor is **not on the head unit's I2C bus at all**.
On the OTS-OLED 17.3" driver board the panel's TI OPT5001 sits at `0x46` on the
MCU's private bus, behind the deserializer, and no amount of pass-through
reaches it. The MCU firmware (`display_manager` on `REMOTE_DISP_OTS`, v01.16 or
later) samples it every 100 ms and publishes the result on its own I2C slave;
this sensor type reads that published block.

```json
"sensor": { "type": "ioc_opt5001", "device": "/dev/i2c-1", "address": "0x66", "scale_factor": 1.0 }
```

One 12-byte read per cycle from register `0x1010` gives status, a sequence
counter, the 32-bit light value, the raw mantissa/exponent, the sample age and
an error count. The daemon consumes the light value and the `VALID` bit; the
rest is for `disptool --device=ioc --command=als` and for the log line the
sensor prints when a reading is refused.

Three behaviours worth knowing:

- **The value is not lux.** The sensor is behind the glass of a continuously
  emitting OLED, so a reading is `k * panel_luminance + ambient` and tracks
  on-screen content: black about 200 codes, launcher UI 300..400, full white
  about 12000, external light adding roughly 700..1000. Keep `scale_factor` at
  1.0 and express the zones in codes; see the comments in
  `configs/config_ioc_opt5001_tcon_ots17.json` for how the edges are chosen so
  content alone cannot walk the loop into the next zone.
- **The panel domain powers the sensor.** With the display off, the block
  reports `PANEL_ON = 0` and the sensor goes unhealthy with the reason logged
  once ("panel off"), which routes into the usual
  `sensor_error_timeout_sec` / `fallback_brightness` path. It recovers on its
  own within two intervals once the panel is back.
- **A stuck sampler is detected, not averaged over.** A frozen reading is
  indistinguishable from perfectly steady light, so the sensor watches the
  MCU's sequence counter and reports unhealthy if it has not moved across five
  consecutive reads. This check runs **only while the block reports `VALID`**:
  a sampler that is parked for a reason it has already given -- panel off,
  sensor absent, no SYNC -- is not stuck, and saying so twice under two
  different names would make the second one wrong.

Init fails, deliberately and with a message, if the MCU firmware has no sampler
(the block reads `0xFF`) or if `PRIV_BUS = 0`, which means this board wires the
sensor to the head unit's own bus -- use a direct `opti4001` sensor there
instead.

### Brightness-to-nits calibration

Optional top-level `brightness_to_nits` block points the daemon at a sweep table
that maps brightness % (0..100) to absolute luminance for the deployed
output+panel combo:

```json
"brightness_to_nits": {
  "enabled": true,
  "sweep_table": "calibrations/boe_pwm_2khz_reference.csv"
}
```

Relative `sweep_table` paths resolve against the config file's directory, so the
shipped configs work regardless of `CMAKE_INSTALL_PREFIX`. The `calibrations/`
directory is installed alongside `etc/als-dimmer/` by `cmake --install`.

A reference LUT for BOE displays is shipped pre-enabled in
`config_opti4001_boepwm.json`. It was swept on one specific unit so per-panel
variation of 5–15% is normal; for accurate readings on your panel, run
`tools/als-dimmer-sweep.py` (drives the daemon's `set_brightness` and a
colorimeter through `spotread`) and replace the file.

### White-point calibration restore

On startup, FPGA dimmer outputs check for the white-point JSON produced by the
disp-tester white-point matching flow:

```text
/home/pi/system-settings/white-point-calibration.json
```

If the file exists and contains top-level integer `wpx`, `wpy`, and `wpz`
values in the FPGA-supported `0..256` range, the daemon writes them to the FPGA
white-point registers once during startup. If the file is missing, malformed,
or the active output does not support FPGA white-point registers, the daemon
logs the reason and continues without changing the registers. On new-generation
pixelpipe displays this legacy path is the **fallback**: it runs only when the
`wp_adjust` block (below) is not present/enabled — see that section.

The default path can be changed or disabled with:

```json
"white_point_calibration": {
  "enabled": true,
  "file_path": "/home/pi/system-settings/white-point-calibration.json"
}
```

#### wp_adjust restore (new-generation pixelpipe displays — automatic)

Displays built on the new pixelpipe FPGA expose a different white-point block
(`wp_adjust`: Q4.12 RGB gains with shadow registers and a frame-boundary
COMMIT) on the FPGA's new I2C slave. This restore is **on by default and
panel-agnostic** — the daemon does NOT need to know the display size or model.
At boot it probes the `wp_adjust` ID on the new slave and, only if it answers,
applies whatever **wp-cal-v1** profile is at the configured path. Both disp-tester
apps — "D65 Calibration" and "White Point Matching New" — write their profile to
the SAME canonical file (`/home/pi/system-settings/wp-cal.json`), so boot replay
is **source-agnostic**: whichever method the user last ran is what gets applied
(the profile's own metadata records which it was). No per-display config is
required. This is entirely separate from the legacy `wpx/wpy/wpz` replay above —
a different file, format, and code path — and the two never both run on a display.

White-point replay is **mutually exclusive** and selected at runtime by that
probe. If the `wp_adjust` ID answers — a new-generation pixelpipe display, which
exposes BOTH the `wp_adjust` block on the new slave AND the legacy `0x1D` slave —
the `wp_adjust` path owns the display's white point and the legacy `wpx/wpy/wpz`
replay above is **skipped**. If it does not answer — a legacy display with only
`0x1D` — the daemon falls back to the legacy replay (unchanged, still live on the
Lattice displays). So a display never runs both paths, and a non-pixelpipe
display only sees a single NACKed ID read on the new slave before falling back.
Even when `wp_adjust` is present, a missing/invalid calibration file is non-fatal:
the display stays in `wp_adjust` pass-through (still not the legacy path).

Nothing needs configuring for the common case. To point at a different profile,
change the I2C address/page, or suppress the probe entirely (force the legacy
path), override the defaults:

```json
"white_point_calibration": {
  "wp_adjust": {
    "enabled": true,
    "file_path": "/home/pi/system-settings/wp-cal.json",
    "i2c_address": "0x1E",
    "page": "0x03",
    "commit_timeout_ms": 2000
  }
}
```

The restore performs shadow writes with readback verification, a boot-safe gain
sanity window, and tolerates "commit pending until video starts" (the FPGA
latches the update at the first vsync). All failures log and continue. Contract
reference: `fpga-wp-adjust` `docs/i2c-master-sw-integration-guideline.md`.

### Day/night local-dimming profile (pixelpipe FPGA, optional)

On pixelpipe FPGA displays with dynamic local dimming (14.6" direct-drive from FPGA v0x56), the
detected lux **zone** also selects a local-dimming profile: a few registers on the FPGA's new I2C
slave (`0x1E`, page 0). At night the profile keeps halo low; outdoors it maximises the brightness
of small content. Concept and measurements: pixelpipe-fpga `docs/dynamic-local-dimming.md`.

```json
"local_dimming_profiles": {
  "enabled": true,
  "min_dwell_sec": 5,
  "verify_interval_sec": 10,
  "transition_steps": {"ld_alpha": 0, "pc_tune": 2, "bl_boost": 0},
  "static_profile": {"ld_alpha": 16, "bl_boost": 64, "pc_tune": 64},
  "profiles": {
    "night":   {"ld_alpha": 16,  "bl_boost": 64, "pc_tune": 64},
    "indoor":  {"ld_alpha": 48,  "bl_boost": 77, "pc_tune": 64},
    "outdoor": {"ld_alpha": 128, "bl_boost": 90, "pc_tune": 83}
  }
}
```

| Field | Register | Meaning |
|---|---|---|
| `ld_alpha` | `0x31` | LD max/avg blend; 16 = FPGA default; higher = small content brighter, more halo |
| `pc_tune` | `0x33` | pixel-compensation gain/64; 64 = 1.0x; 0..127 (bit 7 = gamma LUT is rejected) |
| `bl_boost` | `0x49` | low-APL boost, /64; 64 = off |
| `led_gain` | `0x43` | LED gain, /128 (normally left at the FPGA default) |
| `bl_rise` | `0x4A` | boost rise per frame (normally left at the FPGA default) |

- Profile names must match `zones[].name`. A profile sets only the registers it lists; values are
  raw register bytes (integers or `"0x.."` strings).
- **Zone:** the zone comes from the lux with the zone hysteresis, in AUTO and MANUAL brightness
  modes alike, because halo vs readability depends on the room. If the sensor is unavailable, the
  current profile stays.
- **Switching:** a new zone is adopted once it has been detected for `min_dwell_sec`; if the room
  keeps flapping between other zones, the zone seen after `3 × min_dwell_sec` away is adopted. The registers then move by at most
  `transition_steps` per control-loop iteration (default 500 ms; 0 = at once). From FPGA v0x57
  the FPGA glides a lowered boost itself (`0x4B`) and from v0x58 also the alpha (1 step per 13 ms),
  so `bl_boost` and `ld_alpha` can be 0 there. The first profile after
  daemon start is written at once.
- **Upkeep:** every `verify_interval_sec` the registers are read back. A difference seen on two
  reads in a row (FPGA reboot or OTA activation, another tool) is taken over and the registers
  ramp back to the profile from there.
- **Failure handling:** a register is dropped only after it read back 0 after a non-zero write
  three times in a row (a bitstream without it); any other read-back difference is retried. Reads
  (here, in the white-point restore and in the `fpga_opti4001_lux` sensor) are atomic `I2C_RDWR`
  transactions, so other processes on the bus cannot move the FPGA's register pointer in between.
  The FPGA status `0x46..0x48` is read as one burst (FPGA v0x58 latches it on 0x46). If `0x1E` does not answer, the feature disables itself; it is off unless
  `enabled` is true.
- **Dynamic LD switch:** `{"command":"set_ld_dynamic","params":{"enabled":false}}` makes the
  display use `static_profile` in every zone; the setting is stored in the state file
  (`ld_dynamic_enabled`). `{"command":"get_ld_status"}` returns the switch, the active profile,
  the target and current registers, the FPGA's live backlight multiplier (`0x46/0x47`, % of 100 %
  brightness) and APL (`0x48`), and the thermal limiter state. disp-settings shows these in the
  Panel features card.

### Privacy light (S4 display, automatic)

The S4 display IOC (`display_manager_s4` v01.12+, sp6bins release 1.25) drives a privacy light guide
through a 2 kHz PWM whose level, 0-100 %, is the IOC register `0x0202` on `0x66`; `0x0203` reads
`0x01` while it runs and `0x00` while the display is off. The MCU forgets the level at every reset,
so als-dimmer holds it:

- **Detection, no config needed:** one 2-byte read of `0x0202`/`0x0203`. Both registers are reserved
  on every RH850 display (`0xFF` = no privacy light), so this works whatever the output type is.
  Probed every 5 s for 2 minutes, then once a minute, until found.
- **Persistence:** the level is `privacy_level` in the state file (on the image
  `/data/als-dimmer/state.json`), 0 % on a fresh unit. It is written to the IOC when the light is
  found, and re-checked every `poll_interval_sec` (5 s): an S4 that reset without the Pi (OTA,
  display-only power loss) gets the level back within one period.
- **Commands:** `{"command":"set_privacy_level","params":{"level":40}}` applies (write + read-back)
  and saves; `{"delta": 10}` / `{"delta": -10}` steps from the held level, clamped to 0-100, in one
  request; `"persist": false` applies without saving (a slider while it is dragged).
  `{"command":"get_privacy_status"}` and every `get_status` report
  `"privacy": {"available", "level", "running", "reachable", "mcu_level"}`; disp-settings shows its
  Privacy light slider only when `available` is true. `set_privacy_level` answers `NOT_AVAILABLE`
  on displays without the light.
- **Config (optional):** `"privacy_light": {"enabled": false}` stops the probing;
  `i2c_device` (`/dev/i2c-1`), `i2c_address` (`0x66`) and `poll_interval_sec` (5) can be changed.

### Privacy mode (FPGA privacy film on/off, automatic)

Pixelpipe FPGA images that drive the privacy film (FOG) switch it with bit 0 of page-0 register
`0x34` (`1` = on), R/W on both FPGA slaves. The FPGA powers up OFF and forgets the setting at every
restart (power cycle, `update-fpga.sh --activate`, JTAG), so als-dimmer holds it:

- **Slave:** `0x1E` whenever it answers (always naming page 0, since page-1 `0x34` is
  `ALS_STATUS`; reads are one repeated-start transfer); `0x1D` only when `0x1E` does not.
- **Offered only where the film is driven:** the FPGA answers on `0x1E`, its chip ID (page-0 `0x10`)
  and image version (byte 3 of `0x00`) match a row of `supported`, and it runs the OTA slot
  (`0x1A` = `0x5A`), not GOLDEN. Built in: 12.3" NQ5 `00010123` v0x8B+, 14.6" EJ scan `01000146`
  v0x8C+, 14.6" direct `00000146` v0x8D+. A `0x1D`-only FPGA (vendor or pre-`0x1E` image) is
  reported but never written. The identity is read twice before it changes the decision.
- **Persistence:** the choice is `privacy_mode` (true/false) in the state file, OFF on a fresh unit.
  It is written when a supported image is found and re-checked every `poll_interval_sec` (5 s): any
  difference (FPGA restart, a write from another tool) is written back. Writes are read back
  (bit 0) and retried up to 3 times.
- **Commands:** `{"command":"set_privacy_mode","params":{"enabled":true}}` applies and saves,
  `{"toggle": true}` flips the held choice (`NOT_AVAILABLE` where the image has no drive). `{"command":"get_privacy_mode"}` and every
  `get_status` report `"privacy_mode": {"available", "enabled", "fpga_on", "reachable", "slave",
  "reason"}`, plus `"chip_id"`, `"version"`, `"slot"` once identified. `enabled` is the saved
  choice, `fpga_on` the FPGA's read-back. disp-settings shows its Privacy tile only when
  `available` is true.
- **Config (optional):** `"privacy_mode": {"enabled": false}` stops the probing; `i2c_device`,
  `poll_interval_sec` (5) and `require_ota_slot` (true) can be changed, and
  `"supported": [{"chip_id": "00010123", "min_version": "0x8B", "name": "12.3\" NQ5"}, ...]`
  replaces the built-in list (a new board or image needs no rebuild).

### The brightness hold (calibration)

While the web page's calibration sweep measures the panel (display-hub-web
`docs/calibration-plan.md` §6.1), it holds the controls that change what it measures:

- `{"command":"hold","params":{"owner":"calibration","lease_s":30}}` takes the hold and answers
  `{"token","owner","lease_s","left_s"}`; the same with `"token"` renews the lease. Refused with
  `HELD` (plus `owner`, `left_s`) while anyone holds it, `HOLD_LOST` for a token whose hold has
  ended, `INVALID_PARAMS` for an owner other than 1-15 of letters, digits, `-`, `_` or a lease
  outside 5-300 s.
- While held, `set_mode`, `set_brightness`, `adjust_brightness`, `set_absolute_brightness`,
  `set_ld_dynamic`, `set_privacy_level` and `set_privacy_mode` are refused with `HELD` (and the
  owner and `left_s` in `data`) unless their `params` carry `"hold_token"`. Reads are answered.
  Every client goes through this socket (the gateway, fpd-hid-bridge for the USB HAL, the Stream
  Deck, the Qt apps), so they all see `HELD`. A write that carries a `hold_token` while no hold is in place (it
  expired, was released, or the daemon restarted) is refused with `HOLD_LOST`, so the holder
  notices at its very next write.
- `{"command":"release","params":{"token":...}}` ends it.
- **A lease:** it ends by itself `lease_s` after it was taken or renewed, so a killed sweep frees
  it. In memory only: a restart clears it (the sweep then gets `HOLD_LOST` and stops).
- `get_status` reports `"held": {"owner","left_s"}` or null.

### Measured tables (calibrations/measured/)

A table in `calibrations/measured/<name of the configured sweep_table>` (the calibration sweep
writes it there) is loaded instead of the configured reference table; one that does not load
falls back to the reference. Deleting it reverts to the reference after a restart.
`get_calibration_info` gives `table_path` and `table_measured_file`. On the micropanel image the
folder is on the data partition, survives A/B updates and a factory reset (misc-tools
`AB_RESET_KEEP`), and is never seeded.

### Privacy: one owner, every client through als-dimmer

als-dimmer holds the privacy film and the privacy-light level and writes them back whenever the
hardware holds something else, so a client that writes `0x1E`/`0x1D` `0x34` or IOC `0x0202`
directly is undone within 5 s. disp-settings, the Stream Deck keys and scripts go through the
control socket; from a shell, `als-dimmer-client`:

```bash
als-dimmer-client --use-unix-socket --privacy                 # on / off / -- (no film drive)
als-dimmer-client --use-unix-socket --privacy=toggle          # on|off|toggle; prints the new state
als-dimmer-client --use-unix-socket --privacy-level           # 0-100 / -- (no privacy light)
als-dimmer-client --use-unix-socket --privacy-level=+10       # N|+N|-N; prints the new level
```

Changes from any client, and the re-applies, reach the `notification.on_change_script` as
`privacy_changed on|off|unavailable` and `privacy_level_changed <0-100>|unavailable` (each sent
once per change, like `mode_changed` / `brightness_changed`), so Stream Deck keys follow the UI;
disp-settings picks them up from `get_status` within 500 ms.

### Thermal limiter (optional)

Keeps the backlight temperature at about `start_c`. It reads the temperature through the
`thermal_compensation` poller (`i2c_temp_source` or `temp_command`; no factor table needed):

```json
"thermal_compensation": {
  "enabled": false, "poll_interval_sec": 10,
  "i2c_temp_source": {"device": "/dev/i2c-1", "address": "0x66", "register": "0x1002", "scale": 0.1}
},
"thermal_limit": {
  "enabled": true, "start_c": 60.0, "gain_percent_per_c": 8.0, "hysteresis_c": 1.0,
  "step_percent": 2, "min_percent": 50, "suppress_boost": true
}
```

- Proportional law, evaluated once per **new** reading (poller sequence number): `T` = mean of the
  last two plausible readings (outside `valid_min_c`..`valid_max_c`, default −40..110 °C, are
  ignored; one bad read never acts). Target limit = `100 − gain_percent_per_c × (T − start_c)`,
  clamped to `min_percent`..100; the limit moves towards it by at most `step_percent` per reading.
  The brightness then settles where the temperature balances it, and recovers by itself when the
  room cools (an integrator with a hysteresis band wound down to the floor and stayed there: the
  backlight NTC is a slow plant, ~9 °C between idle and full white, τ ≈ 15 min on the 14.6").
- The LD boost is off while `T ≥ start_c` (`suppress_boost`) and returns below
  `start_c − hysteresis_c` once the limit is back at 100 %.
- The limit scales the brightness target (AUTO: before the smooth transition; MANUAL: the output),
  so the user's setting stays as it is. With no or a stale reading there is no limiting.
- `get_ld_status` reports `thermal_limit.{backlight_temp_c, backlight_temp_mean_c, target_percent,
  brightness_limit_percent, boost_suppressed, limiting, rejected_readings}`; `get_status` carries
  `backlight_temp_c`, `thermal_limit_percent` and `thermal_limiting` too.

### Thermal compensation (optional)

The brightness-to-nits LUT captures the panel's response at the temperature
the sweep was taken at. Once the panel reaches thermal equilibrium (~30 min
after power-on), LED junction efficiency and phosphor yield drop and the
same brightness % produces 4–8% fewer nits. To compensate, the daemon can
optionally:

1. Poll a user-supplied shell command to read backlight temperature (e.g.
   via the F1KM I2C NTC: `disptool --device=ioc --command=bltemp ...`)
2. Look up a multiplicative correction factor in a small CSV (produced by
   `tools/thermal-factor.py` from a "panel running at 100% over a warm-up
   period" measurement log)
3. Apply that factor to all nits readings on both the GET and SET paths

Config block:

```json
"thermal_compensation": {
  "enabled": true,
  "factor_table": "calibrations/dimmer_12_3_nq1v1_thermal_factor.csv",
  "temp_command": "disptool --device=ioc --command=bltemp --autotestformat | sed -E 's/^.*Temperature[^:]*:\\s*([0-9.-]+).*/\\1/'",
  "poll_interval_sec": 30
}
```

The block is **optional** and **disabled by default** in shipped configs:
without it, the daemon behaves exactly as if the feature didn't exist.
When the temp command keeps failing, factor falls back to 1.0 so
brightness-to-nits readings stay sensible even if the temp source breaks.

## Adding or Updating a Display Calibration

This section is the recipe for taking measurements off a Pi target,
producing the daemon-consumable CSVs, and shipping a config that uses
them. Written so a fresh session can follow it end-to-end with no
context other than this file.

### File-trio anatomy (one set per panel variant)

Each panel variant produces **three CSV files** under `calibrations/`,
sharing a common stem:

| File | What it is | Daemon consumes? | How produced |
|---|---|---|---|
| `dimmer_<size>_<variant>.csv` | Brightness % → nits at the LUT's calibration temp | **Yes** (`brightness_to_nits.sweep_table`) | `tools/als-dimmer-sweep.py` running on the Pi against the daemon's TCP/Unix socket, with a colorimeter and `spotread` |
| `dimmer_<size>_<variant>_temp_nits_relation.csv` | Raw nits-vs-time-vs-temp log at brightness=100% over a full warm-up period | No (input only) | A separate live-measurement script (e.g. `live-measurements-child.py`) that records `Y` (nits), `backlight_temp_c`, and `als_brightness_pct` every 30 s while the panel sits at 100% from cold to thermal equilibrium |
| `dimmer_<size>_<variant>_thermal_factor.csv` | Multiplicative correction factor vs temperature, normalized so factor(reference_temp_c)=1.0 | **Yes** (`thermal_compensation.factor_table`) | `tools/thermal-factor.py` consuming the raw `temp_nits_relation.csv` |

**Naming**:

- `<size>` — panel diagonal, dots replaced with underscores (`12_3` for 12.3″, `15_6` for 15.6″, `17_3` for 17.3″, …).
- `<variant>` — panel model code or a measurement-condition tag (e.g. `nq1v1`, `0od`). Use the same `<variant>` token across all three files for one set.

The three files are **independent in storage but coupled in
semantics**: `thermal_factor`'s `reference_temp_c` should match the
temperature at which the brightness sweep was taken, otherwise a
small systematic offset appears in `--absolute-brightness` readings.

### Workflow A — adding a new panel variant from scratch

Triggered when you have a new display you've never measured before.
Outputs: a 3-file calibration set + a panel-specific config + an
updated neutral blend (if more than one panel exists).

**Step 1 — collect brightness sweep on the Pi.** Pre-requisites: daemon
running (so the sweep tool can talk to it), colorimeter plugged in
and seen by `spotread`, panel cold-ish (run with `--warmup-seconds 5`
or skip warmup if the panel is already at typical operating temp).

```bash
als-dimmer-sweep \
    --output ~/sweeps/dimmer_<size>_<variant>.csv \
    --label warm \
    --warmup-seconds 5
```

The sweep records `backlight_temp_c` per row when `i2c_temp_source`
is configured (or via `--temp-cmd`); this is what later lets us pick
the right `--reference-temp` for the thermal factor.

**Step 2 — collect a thermal log on the Pi.** Run your live-measurement
script for **30–60 minutes** with the panel at brightness=100% from
cold to steady state. Output should be a CSV with columns at minimum:
`als_brightness_pct`, `backlight_temp_c`, `Y`. Save as
`~/sweeps/dimmer_<size>_<variant>_temp_nits_relation.csv`.

**Step 3 — copy both raw files into the repo.**

```bash
# On dev box, from repo root
scp pi@raspberrypi:~/sweeps/dimmer_<size>_<variant>.csv \
                  als-dimmer/calibrations/
scp pi@raspberrypi:~/sweeps/dimmer_<size>_<variant>_temp_nits_relation.csv \
                  als-dimmer/calibrations/
```

**Step 4 — derive the thermal factor table on the host.** Pick a
reference temperature that matches the brightness sweep's mean
operating temp, so `factor(sweep_temp) = 1.0` and the brightness LUT
is exact at the temp it was actually swept at.

```bash
# Find the sweep's mean temp
awk -F, '/^[0-9]/ {sum += $4; n++} END {print sum/n}' \
    als-dimmer/calibrations/dimmer_<size>_<variant>.csv
# Use that value (rounded to 0.5°C) as --reference-temp:
als-dimmer/tools/thermal-factor.py \
    --input  als-dimmer/calibrations/dimmer_<size>_<variant>_temp_nits_relation.csv \
    --output als-dimmer/calibrations/dimmer_<size>_<variant>_thermal_factor.csv \
    --reference-temp <sweep mean rounded> \
    --label dimmer_<size>_<variant>_warm
```

**Step 5 — re-blend the neutral tables** so the generic config keeps
covering the new panel:

```bash
als-dimmer/tools/blend-calibrations.py \
    --input als-dimmer/calibrations/dimmer_12_3_nq1v1.csv \
    --input als-dimmer/calibrations/dimmer_15_6_0od.csv \
    --input als-dimmer/calibrations/dimmer_<size>_<variant>.csv \
    --output als-dimmer/calibrations/dimmer_neutral.csv \
    --label neutral

als-dimmer/tools/blend-calibrations.py \
    --input als-dimmer/calibrations/dimmer_12_3_nq1v1_thermal_factor.csv \
    --input als-dimmer/calibrations/dimmer_15_6_0od_thermal_factor.csv \
    --input als-dimmer/calibrations/dimmer_<size>_<variant>_thermal_factor.csv \
    --output als-dimmer/calibrations/dimmer_neutral_thermal_factor.csv \
    --target-reference-temp 38.5 \
    --label neutral
```

(Update the `--input` list in this README's example block too if you
want it to stay in sync.)

**Step 6 — create the panel-specific config.** Copy an existing
panel-specific config and adjust just the calibration paths and the
`_comment_panel` / `_comment_calibration` strings:

```bash
cp als-dimmer/configs/config_fpga_opti4001_dimmer2048_15_6_0od.json \
   als-dimmer/configs/config_fpga_opti4001_dimmer2048_<size>_<variant>.json
# Then edit the new file: change `15_6_0od` to `<size>_<variant>` in
# both `_comment_*` blocks and in `brightness_to_nits.sweep_table` +
# `thermal_compensation.factor_table`. Hardware blocks (sensor,
# output, control, zones, notification, i2c_temp_source) stay
# identical because all dimmer2048 panels share the same FPGA board
# and host hardware.
```

**Step 7 — verify locally.** From the repo root:

```bash
cmake -B /tmp/test-build -S als-dimmer -DCMAKE_INSTALL_PREFIX=/tmp/test-install
cmake --build /tmp/test-build -j
cmake --install /tmp/test-build
ls /tmp/test-install/etc/als-dimmer/calibrations/   # all 3 new CSVs visible
ls /tmp/test-install/etc/als-dimmer/                # new config visible
python3 -c "import json; \
    json.load(open('/tmp/test-install/etc/als-dimmer/config_fpga_opti4001_dimmer2048_<size>_<variant>.json'))" \
    && echo OK
```

**Step 8 — commit.** Three logical units, separate commits or one
combined depending on review preference. A representative single
commit is fine for incremental panels:

```
git add als-dimmer/calibrations/dimmer_<size>_<variant>*.csv
git add als-dimmer/calibrations/dimmer_neutral*.csv  # if re-blended
git add als-dimmer/configs/config_fpga_opti4001_dimmer2048_<size>_<variant>.json
git commit
```

### Workflow B — modifying an existing panel's calibration

Triggered when the same panel is being re-measured (refresh, drift
suspected, better measurement equipment, etc.). The matrix below
captures what needs regenerating in each scenario:

| What changed | Re-sweep brightness? | Re-collect temp_nits log? | Regenerate factor? | Re-blend neutral? |
|---|---|---|---|---|
| Refining the same panel's LUT | yes | no | yes (cheap, just to align reference temp) | yes (LUT contributes to neutral) |
| Same panel, suspect thermal drift | no | yes | yes | yes (factor contributes to neutral) |
| Both above | yes | yes | yes | yes |
| Just want a different reference temp on existing data | no | no | yes | yes |
| Renaming files (panel re-tag) | no | no | no | no — but `git mv` to preserve history |

Practical "refresh just the LUT" recipe (most common case):

```bash
# 1. Re-sweep on Pi (same panel)
als-dimmer-sweep --output ~/sweeps/dimmer_<size>_<variant>.csv ...

# 2. Copy back to repo, replacing the old file
scp pi@raspberrypi:~/sweeps/dimmer_<size>_<variant>.csv \
    als-dimmer/calibrations/

# 3. Find new sweep's mean temp
awk -F, '/^[0-9]/ {sum += $4; n++} END {print sum/n}' \
    als-dimmer/calibrations/dimmer_<size>_<variant>.csv

# 4. Regenerate the thermal factor with the new reference temp,
#    re-using the existing temp_nits_relation log:
als-dimmer/tools/thermal-factor.py \
    --input  als-dimmer/calibrations/dimmer_<size>_<variant>_temp_nits_relation.csv \
    --output als-dimmer/calibrations/dimmer_<size>_<variant>_thermal_factor.csv \
    --reference-temp <new mean>

# 5. Re-blend neutral tables (workflow A step 5)
# 6. Commit
```

### Renaming a calibration set

If you want to rename a panel's calibration files (e.g. `dimmer_2048_*` → `dimmer_12_3_nq1v1_*`):

```bash
git mv calibrations/old_name.csv                    calibrations/new_name.csv
git mv calibrations/old_name_thermal_factor.csv     calibrations/new_name_thermal_factor.csv
git mv calibrations/old_name_temp_nits_relation.csv calibrations/new_name_temp_nits_relation.csv
```

Then update **all references** to the old name:
- `configs/*.json` — `brightness_to_nits.sweep_table` and `thermal_compensation.factor_table` paths, plus any `_comment_*` examples
- `README.md` — example paths in the Thermal compensation section
- `tools/thermal-factor.py` — docstring example
- `tools/blend-calibrations.py` — docstring example

```bash
grep -rn '<old_name>' als-dimmer/ \
    --include='*.json' --include='*.md' \
    --include='*.py' --include='*.cpp' --include='*.hpp' \
    | grep -v build/   # find every text reference to update
```

`git mv` preserves history so blame still points at the original commits.

### Tools reference

| Tool | Where it runs | Inputs | Outputs |
|---|---|---|---|
| `tools/als-dimmer-sweep.py` | **Pi target** (talks to live daemon, drives colorimeter) | daemon socket, `spotread` | brightness sweep CSV |
| `tools/thermal-factor.py` | **Host** (offline data converter) | `*_temp_nits_relation.csv`, optional `--reference-temp` | `*_thermal_factor.csv` |
| `tools/blend-calibrations.py` | **Host** (offline data converter) | 2+ brightness LUTs *or* 2+ thermal factor tables | blended neutral CSV |
| Live-measurement logger (your separate script) | **Pi target** (talks to daemon to lock brightness, drives colorimeter) | daemon socket, `spotread`, optional temperature source | `*_temp_nits_relation.csv` |

`als-dimmer-sweep.py` is installed to `bin/` on the Pi by `cmake --install`. The two host-side tools are deliberately **not** installed on the target — they don't need to be there for the daemon to run.

## Troubleshooting

### I2C Permission Denied

```bash
# Add user to i2c group
sudo usermod -a -G i2c $USER
# Log out and back in
```

### OPTI4001 Not Detected

```bash
# Check I2C bus
i2cdetect -y 1

# Check connections
# - SDA → Pin 3 (GPIO 2)
# - SCL → Pin 5 (GPIO 3)
# - VCC → Pin 1 or 17 (3.3V)
# - GND → Pin 6, 9, 14, 20, 25, 30, 34, or 39
```

### DDC/CI Not Working

```bash
# Check monitor supports DDC/CI
ddcutil detect

# Try with sudo first
sudo ddcutil getvcp 10

# If works with sudo, add user to i2c group
sudo usermod -a -G i2c $USER
```

### Systemd Service NAMESPACE Error (226)

If the systemd service fails with `status=226/NAMESPACE`, the security directives may be too restrictive for your system:

```bash
# Verify the generated service file content
cat /path/to/install/lib/systemd/system/als-dimmer.service

# Check if ProtectSystem, DevicePolicy are commented out
grep -E "^(ProtectSystem|DevicePolicy|DeviceAllow)" /path/to/install/lib/systemd/system/als-dimmer.service

# If the directives are still active (not commented), rebuild with clean CMake cache:
cd ~/als-dimmer
rm -rf build
mkdir build && cd build
cmake -DUSE_DDCUTIL=ON -DINSTALL_SYSTEMD_SERVICE=ON -DCMAKE_INSTALL_PREFIX=/usr ..
make -j4
sudo make install
sudo systemctl daemon-reload
sudo systemctl restart als-dimmer

# Check journalctl for detailed error messages
sudo journalctl -u als-dimmer.service -n 50 --no-pager
```

**Note**: The service file has all security directives commented out by default for maximum compatibility with various systemd versions and kernel configurations. On Raspberry Pi OS and similar systems, even basic directives like `NoNewPrivileges=true` can cause NAMESPACE errors. Once the service is running successfully, you can gradually uncomment security directives in the service file to find which ones your system supports.

## Documentation

- [CLAUDE.md](docs/CLAUDE.md) - Complete design specification
- [PROGRESS.md](docs/PROGRESS.md) - Development progress and testing notes
