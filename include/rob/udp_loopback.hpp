// Two UDP sockets on 127.0.0.1 that carry the packet path between its server end and
// its client end. Both bind to the loopback address only, so nothing leaves the
// machine. Unicast on loopback stands in for the multicast of a real feed.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace rob::mold {

namespace detail {

#ifdef _WIN32
using SocketHandle = SOCKET;
using AddressLength = int;
inline constexpr SocketHandle kNoSocket = INVALID_SOCKET;
#else
using SocketHandle = int;
using AddressLength = socklen_t;
inline constexpr SocketHandle kNoSocket = -1;
#endif

inline sockaddr_in loopback_address(std::uint16_t port) {
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(port);
    return address;
}

// A UDP socket bound to a free port of 127.0.0.1, whose receive does not wait.
class LoopbackSocket {
public:
    LoopbackSocket() {
#ifdef _WIN32
        WSADATA data;
        started_ = WSAStartup(MAKEWORD(2, 2), &data) == 0;
        if (!started_) return;
#endif
        handle_ = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (handle_ == kNoSocket) return;
        sockaddr_in address = loopback_address(0);
        AddressLength length = sizeof(address);
        if (::bind(handle_, reinterpret_cast<const sockaddr*>(&address), length) != 0) return;
        if (::getsockname(handle_, reinterpret_cast<sockaddr*>(&address), &length) != 0) return;
#ifdef _WIN32
        u_long non_blocking = 1;
        if (ioctlsocket(handle_, FIONBIO, &non_blocking) != 0) return;
#endif
        port_ = ntohs(address.sin_port);
    }

    LoopbackSocket(const LoopbackSocket&) = delete;
    LoopbackSocket& operator=(const LoopbackSocket&) = delete;

    ~LoopbackSocket() {
#ifdef _WIN32
        if (handle_ != kNoSocket) closesocket(handle_);
        if (started_) WSACleanup();
#else
        if (handle_ != kNoSocket) ::close(handle_);
#endif
    }

    bool ok() const { return port_ != 0; }
    std::uint16_t port() const { return port_; }

    // A datagram that cannot be sent is lost, which the receiver recovers from.
    void send(std::uint16_t to_port, std::span<const std::uint8_t> b) {
        const sockaddr_in to = loopback_address(to_port);
#ifdef _WIN32
        ::sendto(handle_, reinterpret_cast<const char*>(b.data()), static_cast<int>(b.size()), 0,
                 reinterpret_cast<const sockaddr*>(&to), static_cast<int>(sizeof(to)));
#else
        ::sendto(handle_, b.data(), b.size(), 0, reinterpret_cast<const sockaddr*>(&to), sizeof(to));
#endif
    }

    // Calls `sink` with every waiting datagram that came from `sender`.
    template <typename Sink>
    void receive(std::uint16_t sender, Sink& sink) {
        std::array<std::uint8_t, 65536> buffer;
        for (;;) {
            sockaddr_in from{};
            AddressLength length = sizeof(from);
#ifdef _WIN32
            const int n = ::recvfrom(handle_, reinterpret_cast<char*>(buffer.data()), static_cast<int>(buffer.size()),
                                     0, reinterpret_cast<sockaddr*>(&from), &length);
#else
            const ssize_t n = ::recvfrom(handle_, buffer.data(), buffer.size(), MSG_DONTWAIT,
                                         reinterpret_cast<sockaddr*>(&from), &length);
#endif
            if (n < 0) return;
            if (from.sin_port == htons(sender) && from.sin_addr.s_addr == htonl(INADDR_LOOPBACK))
                sink(std::span<const std::uint8_t>(buffer.data(), static_cast<std::size_t>(n)));
        }
    }

private:
    SocketHandle handle_ = kNoSocket;
    std::uint16_t port_ = 0;
#ifdef _WIN32
    bool started_ = false;
#endif
};

}  // namespace detail

class UdpLink {
public:
    bool ok() const { return server_.ok() && client_.ok(); }
    void send_to_client(std::span<const std::uint8_t> b) { server_.send(client_.port(), b); }
    void send_to_server(std::span<const std::uint8_t> b) { client_.send(server_.port(), b); }
    template <typename Sink>
    void receive_at_client(Sink&& sink) { client_.receive(server_.port(), sink); }
    template <typename Sink>
    void receive_at_server(Sink&& sink) { server_.receive(client_.port(), sink); }

private:
    detail::LoopbackSocket server_, client_;
};

}  // namespace rob::mold
