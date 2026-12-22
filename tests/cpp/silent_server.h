#pragma once

#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <string>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#ifdef _WIN32
using socket_t = SOCKET;
constexpr socket_t no_socket = INVALID_SOCKET;
inline void close_socket(socket_t s)
{
    closesocket(s);
}
inline int wait_readable(socket_t s, int ms)
{
    WSAPOLLFD pending{ s, POLLIN, 0 };
    return WSAPoll(&pending, 1, ms);
}
inline const int winsock_started = []
{
    WSADATA data;
    return WSAStartup(MAKEWORD(2, 2), &data);
}();
#else
using socket_t = int;
constexpr socket_t no_socket = -1;
inline void close_socket(socket_t s)
{
    close(s);
}
inline int wait_readable(socket_t s, int ms)
{
    pollfd pending{ s, POLLIN, 0 };
    int ready;
    do {
        ready = poll(&pending, 1, ms);
    } while (ready < 0 && errno == EINTR); // starting a plugin host can interrupt it on Linux
    return ready;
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
        hang_up();
        close_socket(listener);
    }

    // Closes the accepted connection, which ends a client's request with an error.
    void hang_up()
    {
        if (accepted != no_socket) close_socket(accepted);
        accepted = no_socket;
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
