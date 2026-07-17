#include <netdb.h>

#include <chrono>
#include <thread>

extern "C" int getaddrinfo(
        const char *,
        const char *,
        const addrinfo *,
        addrinfo **) {
    std::this_thread::sleep_for(std::chrono::seconds(60));
    return EAI_AGAIN;
}
