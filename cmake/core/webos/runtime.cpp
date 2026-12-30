/* cmake/core/webos/runtime.cpp - fill gaps in the ARM glibc 2.12 and libc++ combination. */
#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <new>
#include <sys/syscall.h>
#include <unistd.h>

/* Core and OpenSSL use getentropy. Prefer the blocking kernel interface.
 * Older kernels have the system random device. Never return partial data. */
extern "C" int getentropy(void *buffer, size_t length) {
    if (length > 256) {
        errno = EIO;
        return -1;
    }
    auto *bytes = static_cast<unsigned char *>(buffer);
    int fd = -1;
    while (length) {
        ssize_t count;
        if (fd < 0) {
            count = syscall(SYS_getrandom, bytes, length, 0);
            if (count < 0 && errno == ENOSYS) {
                fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
                if (fd < 0) return -1;
                continue;
            }
        } else {
            count = read(fd, bytes, length);
        }
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) {
            const int error = count == 0 ? EIO : errno;
            if (fd >= 0) close(fd);
            errno = error;
            return -1;
        }
        bytes += count;
        length -= static_cast<size_t>(count);
    }
    if (fd >= 0) close(fd);
    return 0;
}

/* The Zig runtime for glibc before 2.16 omits aligned allocation. Core's
 * queues carry over-aligned objects, so disabling aligned new is unsafe. */
void *operator new(size_t size, std::align_val_t alignment) {
    void *p = nullptr;
    while (posix_memalign(&p, static_cast<size_t>(alignment), size ? size : 1) != 0) {
        const auto handler = std::get_new_handler();
        if (!handler) throw std::bad_alloc();
        handler();
    }
    return p;
}

void operator delete(void *p, std::align_val_t) noexcept { std::free(p); }

void operator delete(void *p, size_t, std::align_val_t) noexcept { std::free(p); }
