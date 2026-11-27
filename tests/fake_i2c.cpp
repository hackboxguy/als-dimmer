// The direct transport's side of the simulated bus: open/close/ioctl/read/write are interposed in
// the test executable. A path that starts with /dev/fake-i2c gets a fake descriptor whose I2C_SLAVE,
// I2C_RDWR, write() and read() go to fake::Display; every other descriptor and path is passed to
// the C library unchanged (dlsym RTLD_NEXT). The real /dev/i2c-* is never opened by the tests.
#include <dlfcn.h>
#include <fcntl.h>
#include <linux/i2c-dev.h>
#include <linux/i2c.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <cerrno>
#include <cstdarg>
#include <cstring>
#include <map>
#include <mutex>

#include "fake_display.hpp"

namespace {

std::mutex g_mu;
std::map<int, uint16_t>& fds() {   // fake fd -> slave address
    static std::map<int, uint16_t> m;
    return m;
}
int g_next = 9000;

template <typename F>
F real(const char* name) {
    static_assert(sizeof(F) == sizeof(void*), "function pointer");
    void* p = dlsym(RTLD_NEXT, name);
    F f;
    std::memcpy(&f, &p, sizeof f);
    return f;
}

bool isFake(int fd) {
    std::lock_guard<std::mutex> lk(g_mu);
    return fds().count(fd) == 1;
}

uint16_t slaveOf(int fd) {
    std::lock_guard<std::mutex> lk(g_mu);
    return fds()[fd];
}

int openFake() {
    std::lock_guard<std::mutex> lk(g_mu);
    const int fd = g_next++;
    fds()[fd] = 0;
    return fd;
}

}  // namespace

extern "C" {

int open(const char* path, int flags, ...) {
    mode_t mode = 0;
    if (flags & (O_CREAT | O_TMPFILE)) {
        va_list ap;
        va_start(ap, flags);
        mode = static_cast<mode_t>(va_arg(ap, int));
        va_end(ap);
    }
    if (std::strncmp(path, "/dev/fake-i2c", 13) == 0) return openFake();
    static auto f = real<int (*)(const char*, int, ...)>("open");
    return f(path, flags, mode);
}

int open64(const char* path, int flags, ...) {
    mode_t mode = 0;
    if (flags & (O_CREAT | O_TMPFILE)) {
        va_list ap;
        va_start(ap, flags);
        mode = static_cast<mode_t>(va_arg(ap, int));
        va_end(ap);
    }
    if (std::strncmp(path, "/dev/fake-i2c", 13) == 0) return openFake();
    static auto f = real<int (*)(const char*, int, ...)>("open64");
    return f(path, flags, mode);
}

int close(int fd) {
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (fds().erase(fd)) return 0;
    }
    static auto f = real<int (*)(int)>("close");
    return f(fd);
}

int ioctl(int fd, unsigned long req, ...) {
    va_list ap;
    va_start(ap, req);
    void* arg = va_arg(ap, void*);
    va_end(ap);
    if (!isFake(fd)) {
        static auto f = real<int (*)(int, unsigned long, ...)>("ioctl");
        return f(fd, req, arg);
    }
    if (req == I2C_SLAVE || req == I2C_SLAVE_FORCE) {
        std::lock_guard<std::mutex> lk(g_mu);
        fds()[fd] = static_cast<uint16_t>(reinterpret_cast<uintptr_t>(arg));
        return 0;
    }
    if (req == I2C_RDWR) {
        auto* x = static_cast<struct i2c_rdwr_ioctl_data*>(arg);
        std::vector<fake::Msg> msgs;
        for (unsigned i = 0; i < x->nmsgs; ++i) {
            fake::Msg m;
            m.addr = x->msgs[i].addr;
            m.read = (x->msgs[i].flags & I2C_M_RD) != 0;
            m.len = x->msgs[i].len;
            if (!m.read) m.data.assign(x->msgs[i].buf, x->msgs[i].buf + x->msgs[i].len);
            msgs.push_back(m);
        }
        const int r = fake::Display::get().transfer(msgs, "rdwr");
        if (r < 0) {
            errno = -r;
            return -1;
        }
        for (unsigned i = 0; i < x->nmsgs; ++i)
            if (msgs[i].read) std::memcpy(x->msgs[i].buf, msgs[i].data.data(), msgs[i].len);
        return r;
    }
    errno = ENOTTY;
    return -1;
}

ssize_t write(int fd, const void* buf, size_t n) {
    if (!isFake(fd)) {
        static auto f = real<ssize_t (*)(int, const void*, size_t)>("write");
        return f(fd, buf, n);
    }
    std::vector<fake::Msg> msgs(1);
    msgs[0].addr = slaveOf(fd);
    msgs[0].data.assign(static_cast<const uint8_t*>(buf), static_cast<const uint8_t*>(buf) + n);
    const int r = fake::Display::get().transfer(msgs, "write");
    if (r < 0) {
        errno = -r;
        return -1;
    }
    return static_cast<ssize_t>(n);
}

ssize_t read(int fd, void* buf, size_t n) {
    if (!isFake(fd)) {
        static auto f = real<ssize_t (*)(int, void*, size_t)>("read");
        return f(fd, buf, n);
    }
    std::vector<fake::Msg> msgs(1);
    msgs[0].addr = slaveOf(fd);
    msgs[0].read = true;
    msgs[0].len = static_cast<uint16_t>(n);
    const int r = fake::Display::get().transfer(msgs, "read");
    if (r < 0) {
        errno = -r;
        return -1;
    }
    std::memcpy(buf, msgs[0].data.data(), n);
    return static_cast<ssize_t>(n);
}

}  // extern "C"
