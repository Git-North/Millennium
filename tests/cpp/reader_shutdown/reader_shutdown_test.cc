// Stopping a plugin backend while its reader thread uses the socket. The socket must be closed only after the
// reader has ended: a backend starting at the same time can get the same descriptor, and the old reader would take
// its messages. So a reader blocked in recv() must be woken without closing its socket, which is checked first.
#include "millennium/child_process.h"
#include "millennium/plugin_ipc.h"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <memory>
#include <string>
#include <thread>
#ifdef _WIN32
#include <ws2tcpip.h>
#include <afunix.h>
#include "millennium/cmdline_api.h"
#else
#include <sys/socket.h>
#include <sys/un.h>
#endif

using namespace std::chrono_literals;

#ifdef _WIN32
// child_process.cc asks for this when it starts a host, which these tests never do.
bool CommandLineArguments::has_argument(const std::string&)
{
    return false;
}
#endif

namespace
{
#ifdef _WIN32
constexpr int both_ways = SD_BOTH;
const int winsock_started = []
{
    WSADATA data;
    return WSAStartup(MAKEWORD(2, 2), &data);
}();
#else
constexpr int both_ways = SHUT_RDWR;
#endif

// A connected pair made as the loader does it: a unix socket that the host connects to.
struct connection
{
    plugin_ipc::socket_fd steam = plugin_ipc::INVALID_FD;
    plugin_ipc::socket_fd host = plugin_ipc::INVALID_FD;

    connection()
    {
        const auto unique = std::chrono::steady_clock::now().time_since_epoch().count();
        const auto path = std::filesystem::temp_directory_path() / ("mlnm-reader-" + std::to_string(unique) + ".sock");
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        const std::string name = path.string();
        REQUIRE(name.size() < sizeof(address.sun_path));
        name.copy(address.sun_path, name.size());

        const auto listener = ::socket(AF_UNIX, SOCK_STREAM, 0);
        REQUIRE(listener != plugin_ipc::INVALID_FD);
        REQUIRE(::bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);
        REQUIRE(::listen(listener, 1) == 0);
        host = ::socket(AF_UNIX, SOCK_STREAM, 0);
        REQUIRE(host != plugin_ipc::INVALID_FD);
        REQUIRE(::connect(host, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);
        steam = ::accept(listener, nullptr, nullptr);
        REQUIRE(steam != plugin_ipc::INVALID_FD);
        plugin_ipc::close_fd(listener);
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
    }
};

bool is_open(plugin_ipc::socket_fd fd)
{
    int type = 0;
    socklen_t length = sizeof(type);
    return ::getsockopt(fd, SOL_SOCKET, SO_TYPE, reinterpret_cast<char*>(&type), &length) == 0;
}

// Joins a thread that should end soon. If it doesn't, the test reports that and leaves, as it can't be joined.
void require_ends(std::thread& thread, std::future<void> done, const char* what)
{
    if (done.wait_for(5s) != std::future_status::ready) {
        UNSCOPED_INFO(what);
        CHECK(false);
        std::fflush(nullptr);
        std::_Exit(1);
    }
    thread.join();
}

void check_reader_can_be_joined(bool in_message)
{
    connection pair;
    if (in_message) {
        const uint32_t length = plugin_ipc::to_le32(100);
        REQUIRE(plugin_ipc::send_all(pair.host, &length, sizeof(length)));
    }
    std::atomic<bool> received{ true };
    std::thread reader([&]
    {
        nlohmann::json message;
        received = plugin_ipc::read_msg(pair.steam, message);
    });
    std::this_thread::sleep_for(300ms); // until the reader waits in recv()

    // The host's end stays open and silent, as when a plugin hangs.
    REQUIRE(::shutdown(pair.steam, both_ways) == 0);
    std::promise<void> ended;
    auto done = ended.get_future();
    std::thread joiner([&]
    {
        plugin_ipc::join_reader(pair.steam, reader);
        ended.set_value();
    });
    require_ends(joiner, std::move(done), "the reader was still waiting after 5 s");
    CHECK_FALSE(received);
    CHECK(is_open(pair.steam));
    plugin_ipc::close_fd(pair.steam);
    plugin_ipc::close_fd(pair.host);
}
} // namespace

TEST_CASE("a reader that waits for a message can be joined", "[reader_shutdown]")
{
    check_reader_can_be_joined(false);
}

TEST_CASE("a reader in the middle of a message can be joined", "[reader_shutdown]")
{
    check_reader_can_be_joined(true);
}

TEST_CASE("stopping a backend ends its waiting reader", "[reader_shutdown]")
{
    connection pair;
    auto process = std::make_unique<PluginProcess>("waiting", "", pair.steam, 0);
    process->start_reader();
    std::this_thread::sleep_for(300ms);

    std::promise<void> ended;
    auto done = ended.get_future();
    std::thread stopper([&]
    {
        process.reset();
        ended.set_value();
    });
    require_ends(stopper, std::move(done), "the backend was still stopping after 5 s");
    CHECK_FALSE(is_open(pair.steam));
    plugin_ipc::close_fd(pair.host);
}

TEST_CASE("a backend's socket stays open while its reader works", "[reader_shutdown]")
{
    connection pair;
    std::promise<void> entered, release;
    auto process = std::make_unique<PluginProcess>("busy", "", pair.steam, 0,
                                                   [&, gate = release.get_future().share()](const std::string&, const std::string&, const nlohmann::json&) -> nlohmann::json
    {
        entered.set_value();
        gate.wait();
        return nullptr;
    });
    process->start_reader();
    REQUIRE(plugin_ipc::write_msg(pair.host, {{"type", plugin_ipc::TYPE_REQUEST}, {"id", 1}, {"method", "anything"}}));
    REQUIRE(entered.get_future().wait_for(5s) == std::future_status::ready);

    std::promise<void> ended;
    auto done = ended.get_future();
    std::thread stopper([&]
    {
        process.reset();
        ended.set_value();
    });
    // The host sees the connection end, so the backend is being stopped while its reader still answers.
    nlohmann::json message;
    CHECK_FALSE(plugin_ipc::read_msg(pair.host, message));
    std::this_thread::sleep_for(300ms);
    CHECK(is_open(pair.steam));

    release.set_value();
    require_ends(stopper, std::move(done), "the backend was still stopping after 5 s");
    CHECK_FALSE(is_open(pair.steam));
    plugin_ipc::close_fd(pair.host);
}
