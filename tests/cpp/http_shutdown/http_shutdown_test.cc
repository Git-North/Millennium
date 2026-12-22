// Requests through Http:: against a local server that accepts and never answers.
// They check that shutdown ends a request in flight and that curl's socket is
// close-on-exec (not on Windows), which libcurl does itself. Each case needs its own process: the shutdown flags stay set.
#include <catch2/catch_test_macros.hpp>
#include "millennium/http.h"
#include "millennium/millennium_lifecycle.h"
#include "silent_server.h"
#include <chrono>
#include <filesystem>
#include <future>
#include <string>

namespace
{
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
