// ControlInterface::stop() with clients connected (2026-11-28, the 14.6" rig): every
// `systemctl stop als-dimmer` hung until systemd's 90 s SIGKILL, because stop() joined client
// threads that sat in a blocking recv() which close() from another thread does not wake.
#include "test.hpp"

#include "als-dimmer/control_interface.hpp"

#include <chrono>
#include <cstring>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace {

int connectUnix(const std::string& path) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    std::strncpy(a.sun_path, path.c_str(), sizeof(a.sun_path) - 1);
    for (int i = 0; i < 50; i++) {
        if (connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0) return fd;
        usleep(20000);
    }
    close(fd);
    return -1;
}

}  // namespace

TEST(control_stop_returns_with_idle_clients_connected) {
    als_dimmer::ControlConfig cfg;
    cfg.tcp_socket.enabled = false;
    cfg.unix_socket.enabled = true;
    cfg.unix_socket.path = t::tmpDir() + "/ctl.sock";
    cfg.unix_socket.owner = "";          // no chown in a test
    cfg.unix_socket.group = "";
    als_dimmer::ControlInterface ci(cfg);
    REQUIRE(ci.start());
    // Two persistent clients that never send anything, like display-hub-web and the USB bridge.
    int a = connectUnix(cfg.unix_socket.path), b = connectUnix(cfg.unix_socket.path);
    REQUIRE(a >= 0 && b >= 0);
    usleep(200000);                      // their handler threads are now in recv()
    auto t0 = std::chrono::steady_clock::now();
    ci.stop();
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    CHECK(ms < 1500);                    // the accept poll is 500 ms; was: forever
    // The clients see the connection end.
    char c;
    CHECK_EQ(recv(a, &c, 1, 0), 0);
    CHECK_EQ(recv(b, &c, 1, 0), 0);
    close(a);
    close(b);
}
