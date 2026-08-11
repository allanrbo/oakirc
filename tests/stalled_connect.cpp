#include <arpa/inet.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/select.h>
#include <sys/socket.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <thread>

namespace {
std::atomic<int> stalled_socket = -1;
}

extern "C" int connect(int socket, const sockaddr *address, socklen_t length) {
    // Make the documentation-only IPv4 endpoint hang only when connect is blocking.
    if (address->sa_family == AF_INET) {
        auto *ipv4 = reinterpret_cast<const sockaddr_in *>(address);
        if (ntohl(ipv4->sin_addr.s_addr) == 0xc0000201) {
            if ((fcntl(socket, F_GETFL) & O_NONBLOCK) == 0) {
                std::this_thread::sleep_for(std::chrono::seconds(60));
            }
            stalled_socket.store(socket);
            errno = EINPROGRESS;
            return -1;
        }
    }

    if (stalled_socket.load() == socket) {
        stalled_socket.store(-1);
    }
    using Connect = int (*)(int, const sockaddr *, socklen_t);
    static auto real_connect = reinterpret_cast<Connect>(dlsym(RTLD_NEXT, "connect"));
    return real_connect(socket, address, length);
}

extern "C" int select(
        int count,
        fd_set *read,
        fd_set *write,
        fd_set *error,
        timeval *timeout) {
    // Keep the simulated nonblocking connection pending for each bounded worker wait.
    auto socket = stalled_socket.load();
    if (write != nullptr && socket >= 0 && FD_ISSET(socket, write)) {
        auto duration = timeout == nullptr ? std::chrono::milliseconds(100) :
                std::chrono::seconds(timeout->tv_sec) +
                        std::chrono::microseconds(timeout->tv_usec);
        std::this_thread::sleep_for(duration);
        return 0;
    }

    using Select = int (*)(int, fd_set *, fd_set *, fd_set *, timeval *);
    static auto real_select = reinterpret_cast<Select>(dlsym(RTLD_NEXT, "select"));
    return real_select(count, read, write, error, timeout);
}
