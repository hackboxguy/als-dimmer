cmake_minimum_required(VERSION 3.16)
project(als-dimmer VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 14)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Build options
option(USE_DDCUTIL "Build with DDC/CI support via libddcutil" OFF)
option(INSTALL_SYSTEMD_SERVICE "Install systemd service file" OFF)
set(CONFIG_FILE "config_opti4001_ddcutil.json" CACHE STRING "Default config file to use")

# Core sources (always compiled)
set(CORE_SOURCES
    src/main.cpp
    src/command_hold.cpp
    src/config.cpp
    src/state_manager.cpp
    src/control_interface.cpp
    src/json_protocol.cpp
    src/zone_mapper.cpp
    src/brightness_controller.cpp
    src/csv_logger.cpp
    src/notifier.cpp
    src/brightness_to_nits_lut.cpp
    src/thermal_compensation.cpp
    src/wp_adjust_restore.cpp
    src/ld_profile.cpp
    src/thermal_limit.cpp
    src/privacy_light.cpp
    src/privacy_mode.cpp
    src/sensors/file_sensor.cpp
    src/sensors/opti4001_sensor.cpp
    src/sensors/fpga_opti4001_sensor.cpp
    src/sensors/fpga_opti4001_lux_sensor.cpp
    src/sensors/fpga_opti4001_sysfs_sensor.cpp
    src/sensors/ioc_opt5001_sensor.cpp
    src/sensors/can_als_sensor.cpp
    src/outputs/file_output.cpp
    src/outputs/i2c_dimmer_output.cpp
    src/outputs/fpga_sysfs_output.cpp
    src/outputs/boe_pwm_output.cpp
    src/outputs/i2c_pwm_output.cpp
    src/outputs/ioc_tcon_output.cpp
    src/outputs/qvue_output.cpp
    src/outputs/qvue_ioc_output.cpp
    src/hub_client.cpp
)

# Create executable
add_executable(als-dimmer ${CORE_SOURCES})

# Include directories
target_include_directories(als-dimmer
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party
)

# Link libraries
target_link_libraries(als-dimmer PRIVATE pthread)

# Conditional DDC/CI support
if(USE_DDCUTIL)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(DDCUTIL REQUIRED ddcutil)

    target_sources(als-dimmer PRIVATE src/outputs/ddcutil_output.cpp)
    target_compile_definitions(als-dimmer PRIVATE HAVE_DDCUTIL)
    target_link_libraries(als-dimmer PRIVATE ${DDCUTIL_LIBRARIES})
    target_include_directories(als-dimmer PRIVATE ${DDCUTIL_INCLUDE_DIRS})

    message(STATUS "DDC/CI support: ENABLED")
else()
    message(STATUS "DDC/CI support: DISABLED")
endif()

# Compiler warnings
target_compile_options(als-dimmer PRIVATE
    -Wall -Wextra -Wpedantic -Werror
)

# ============================================================================
# Tests (display-hub transport, display-hub plan §9.1). Off by default: the image
# build is unchanged. cmake -DALS_DIMMER_BUILD_TESTS=ON, then ctest.
# ============================================================================
option(ALS_DIMMER_BUILD_TESTS "Build the display-hub transport tests" OFF)
if(ALS_DIMMER_BUILD_TESTS)
    enable_testing()
    add_executable(als-dimmer-tests
        tests/test_main.cpp
        tests/fake_display.cpp
        tests/fake_i2c.cpp
        tests/fake_hub.cpp
        tests/test_hub_client.cpp
        tests/test_fixtures.cpp
        tests/test_seams.cpp
        tests/test_control_stop.cpp
        tests/test_calibration.cpp
        tests/test_hold.cpp
        src/command_hold.cpp
        src/control_interface.cpp
        src/brightness_to_nits_lut.cpp
        src/json_protocol.cpp
        src/hub_client.cpp
        src/ld_profile.cpp
        src/privacy_light.cpp
        src/privacy_mode.cpp
        src/wp_adjust_restore.cpp
        src/thermal_compensation.cpp
        src/sensors/fpga_opti4001_sensor.cpp
        src/sensors/fpga_opti4001_lux_sensor.cpp
        src/outputs/i2c_dimmer_output.cpp
    )
    target_include_directories(als-dimmer-tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party
        ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    # The tests interpose open/ioctl/read/write for /dev/fake-i2c* (tests/fake_i2c.cpp): no
    # fortified wrappers around them.
    target_compile_options(als-dimmer-tests PRIVATE -Wall -Wextra -U_FORTIFY_SOURCE)
    target_compile_definitions(als-dimmer-tests PRIVATE ALS_TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(als-dimmer-tests PRIVATE pthread ${CMAKE_DL_LIBS})
    add_test(NAME display-hub-transport COMMAND als-dimmer-tests)
    # A hang (stop() waiting on a client, 2026-11-28) must fail, not block the run.
    set_tests_properties(display-hub-transport PROPERTIES TIMEOUT 120)
endif()

# ============================================================================
# Client utility executable
# ============================================================================

add_executable(als-dimmer-client tools/als-dimmer-client.cpp)

# Compiler warnings
target_compile_options(als-dimmer-client PRIVATE
    -Wall -Wextra -Wpedantic -Werror
)

# Configure systemd service files with CMAKE_INSTALL_PREFIX. The -pwm unit is
# the secondary instance for the dual-display compare rig (config_opti4001_
# boe_i2c_pwm_secondary.json). It's installed but not enabled by default; the
# external compare app activates it on demand via systemctl start.
if(INSTALL_SYSTEMD_SERVICE)
    configure_file(
        ${CMAKE_CURRENT_SOURCE_DIR}/systemd/als-dimmer.service.in
        ${CMAKE_CURRENT_BINARY_DIR}/als-dimmer.service
        @ONLY
    )
    configure_file(
        ${CMAKE_CURRENT_SOURCE_DIR}/systemd/als-dimmer-pwm.service.in
        ${CMAKE_CURRENT_BINARY_DIR}/als-dimmer-pwm.service
        @ONLY
    )
endif()

# Install rules
install(TARGETS als-dimmer als-dimmer-client DESTINATION bin)

# Install als-dimmer-sweep helper. Renamed without .py extension to match
# the als-dimmer / als-dimmer-client naming and to keep tab-completion tidy.
install(PROGRAMS ${CMAKE_CURRENT_SOURCE_DIR}/tools/als-dimmer-sweep.py
    DESTINATION bin
    RENAME als-dimmer-sweep)

# Install all config files to PREFIX/etc/als-dimmer/
file(GLOB CONFIG_FILES "${CMAKE_CURRENT_SOURCE_DIR}/configs/*.json")
install(FILES ${CONFIG_FILES}
    DESTINATION ${CMAKE_INSTALL_PREFIX}/etc/als-dimmer)

# Install calibration sweep tables to PREFIX/etc/als-dimmer/calibrations/.
# Configs reference these via relative paths (resolved against the config file's
# directory) so the install prefix is irrelevant to whether they're found.
file(GLOB CALIBRATION_FILES "${CMAKE_CURRENT_SOURCE_DIR}/calibrations/*.csv")
if(CALIBRATION_FILES)
    install(FILES ${CALIBRATION_FILES}
        DESTINATION ${CMAKE_INSTALL_PREFIX}/etc/als-dimmer/calibrations)
endif()

# Create symlink for default config
install(CODE "
    file(CREATE_LINK
        ${CONFIG_FILE}
        \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/etc/als-dimmer/config.json\"
        SYMBOLIC
    )
    message(STATUS \"Created symlink: config.json -> ${CONFIG_FILE}\")
")

# Install systemd services if enabled. Both the primary and the optional
# secondary (-pwm) unit ship together; activation is up to the operator.
if(INSTALL_SYSTEMD_SERVICE)
    install(FILES
        ${CMAKE_CURRENT_BINARY_DIR}/als-dimmer.service
        ${CMAKE_CURRENT_BINARY_DIR}/als-dimmer-pwm.service
        DESTINATION ${CMAKE_INSTALL_PREFIX}/lib/systemd/system)
    message(STATUS "Systemd services will be installed to ${CMAKE_INSTALL_PREFIX}/lib/systemd/system")
endif()
