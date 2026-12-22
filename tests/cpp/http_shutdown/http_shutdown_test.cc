// Requests through Http:: against a local server that accepts and never answers.
// They check that shutdown ends a request in flight and that curl's socket is
// close-on-exec (not on Windows), which libcurl does itself. Each case needs its own process: the shutdown flags stay set.
#include <catch2/catch_test_macros.hpp>
#include "millennium/http.h"
#include "millennium/millennium_lifecycle.h"
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <future>
#include <string>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace
{
#ifdef _WIN32
using socket_t = SOCKET;
constexpr socket_t no_socket = INVALID_SOCKET;
void close_socket(socket_t s)
{
    closesocket(s);
}
int wait_readable(socket_t s, int ms)
{
    WSAPOLLFD pending{ s, POLLIN, 0 };
    return WSAPoll(&pending, 1, ms);
}
const int winsock_started = []
{
    WSADATA data;
    return WSAStartup(MAKEWORD(2, 2), &data);
}();
#else
using socket_t = int;
constexpr socket_t no_socket = -1;
void close_socket(socket_t s)
{
    close(s);
}
int wait_readable(socket_t s, int ms)
{
    pollfd pending{ s, POLLIN, 0 };
    return poll(&pending, 1, ms);
}
#endif

// Listens on a loopback port, accepts one connection and sends nothing back.
struct silent_server
{
    socket_t listener = no_socket;
    socket_t accepted = no_socket;
    uint16_t port = 0;

    silent_server()
    {
        listener = socket(AF_INET, SOCK_STREAM, 0);
        REQUIRE(listener != no_socket);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        REQUIRE(bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);
        REQUIRE(listen(listener, 1) == 0);
        socklen_t length = sizeof(address);
        REQUIRE(getsockname(listener, reinterpret_cast<sockaddr*>(&address), &length) == 0);
        port = ntohs(address.sin_port);
    }

    ~silent_server()
    {
        if (accepted != no_socket) close_socket(accepted);
        close_socket(listener);
    }

    std::string url() const
    {
        return "http://127.0.0.1:" + std::to_string(port) + "/";
    }

    // Waits for the client and returns its local port, or 0 on timeout.
    uint16_t accept_client()
    {
        if (wait_readable(listener, 5000) != 1) return 0;
        sockaddr_in peer{};
        socklen_t length = sizeof(peer);
        accepted = accept(listener, reinterpret_cast<sockaddr*>(&peer), &length);
        return accepted != no_socket ? ntohs(peer.sin_port) : 0;
    }
};

#ifndef _WIN32
// The descriptor in this process whose local port is `port`, or -1.
int find_socket_by_local_port(uint16_t port)
{
    for (int fd = 0; fd < 4096; ++fd) {
        sockaddr_in address{};
        socklen_t length = sizeof(address);
        if (getsockname(fd, reinterpret_cast<sockaddr*>(&address), &length) == 0 && address.sin_family == AF_INET && ntohs(address.sin_port) == port) return fd;
    }
    return -1;
}
#endif
} // namespace

TEST_CASE("Http::Get stops waiting once Millennium terminates", "[http][shutdown]")
{
    silent_server server;
    const auto started = std::chrono::steady_clock::now();
    auto request = std::async(std::launch::async, [url = server.url()]
    {
        // A 60 s timeout: only the terminate abort can end this within the test's limit.
        Http::Get(url.c_str(), false, 60L);
    });

    const uint16_t client_port = server.accept_client();
    REQUIRE(client_port != 0);

#ifndef _WIN32
    // libcurl marks its sockets close-on-exec itself; processes Steam spawns must not inherit them.
    const int client = find_socket_by_local_port(client_port);
    REQUIRE(client >= 0);
    REQUIRE((fcntl(client, F_GETFD) & FD_CLOEXEC) != 0);
#endif

    REQUIRE(request.wait_for(std::chrono::milliseconds(300)) == std::future_status::timeout);
    millennium_lifecycle::get().terminate.notify();
    REQUIRE(request.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    REQUIRE_THROWS_AS(request.get(), HttpError);
    REQUIRE(std::chrono::steady_clock::now() - started < std::chrono::seconds(10));
}

TEST_CASE("Http::Post stops waiting once Millennium terminates", "[http][shutdown]")
{
    silent_server server;
    auto request = std::async(std::launch::async, [url = server.url()] { Http::Post(url.c_str(), "body", true); });

    REQUIRE(server.accept_client() != 0);
    REQUIRE(request.wait_for(std::chrono::milliseconds(300)) == std::future_status::timeout);
    millennium_lifecycle::get().terminate.notify();
    REQUIRE(request.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    REQUIRE_THROWS_AS(request.get(), HttpError);
}

TEST_CASE("Http::DownloadWithProgress stops once Millennium terminates", "[http][shutdown]")
{
    silent_server server;
    const auto target = std::filesystem::temp_directory_path() / ("millennium-http-test-" + std::to_string(server.port));
    auto download = std::async(std::launch::async, [url = server.url(), target]
    {
        // A known size skips the HEAD request, so the one connection is the download.
        Http::DownloadWithProgress({ url, 1024 }, target, [](size_t, size_t) {});
    });

    REQUIRE(server.accept_client() != 0);
    REQUIRE(download.wait_for(std::chrono::milliseconds(300)) == std::future_status::timeout);
    millennium_lifecycle::get().terminate.notify();
    REQUIRE(download.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    REQUIRE_THROWS(download.get());
    REQUIRE_FALSE(std::filesystem::exists(target));
}

// A Windows quit reaches plugin_loader::shutdown() with only this flag set, and that waits for the threads running plugin requests.
TEST_CASE("Http::Get stops waiting once the frontend disconnects", "[http][shutdown]")
{
    silent_server server;
    auto request = std::async(std::launch::async, [url = server.url()]
    {
        // Retries are on, so this also checks that the retry loop ends.
        Http::Get(url.c_str(), true, 60L);
    });

    REQUIRE(server.accept_client() != 0);
    REQUIRE(request.wait_for(std::chrono::milliseconds(300)) == std::future_status::timeout);
    millennium_lifecycle::get().disconnect_frontend.store(true);
    REQUIRE(request.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    REQUIRE_THROWS_AS(request.get(), HttpError);
}
