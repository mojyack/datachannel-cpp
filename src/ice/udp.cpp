#include <cstring>

#include <coop/io.hpp>
#include <coop/promise.hpp>
#include <netinet/in.h>

#include "../macros/logger.hpp"
#include "log.hpp"
#include "udp.hpp"

#define CUTIL_MACROS_PRINT_FUNC(...) LOG_ERROR(logger, __VA_ARGS__)
#include "../macros/coop-assert.hpp"
#include "../macros/unwrap.hpp"

namespace p2p::ice {
namespace {
// convert ipv4 address to ipv4-mapped ipv6 address for dual-stack sockets
auto to_native(const Address& addr, const bool ipv6) -> Address {
    if(!ipv6 || addr.family() != AF_INET) {
        return addr;
    }
    const auto& in            = *std::bit_cast<const sockaddr_in*>(&addr.storage);
    auto        ret           = Address();
    auto&       in6           = *std::bit_cast<sockaddr_in6*>(&ret.storage);
    in6.sin6_family           = AF_INET6;
    in6.sin6_port             = in.sin_port;
    in6.sin6_addr.s6_addr[10] = 0xff;
    in6.sin6_addr.s6_addr[11] = 0xff;
    std::memcpy(in6.sin6_addr.s6_addr + 12, &in.sin_addr, 4);
    return ret;
}

auto bind_to_device(const int fd, const char* const device) -> bool {
    if(device == nullptr) {
        return true;
    }
    ensure(setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, device, strlen(device)) == 0, "failed to bind to device {}: {}", device, strerror(errno));
    return true;
}
} // namespace

auto UDPSocket::port() const -> std::optional<uint16_t> {
    auto storage = sockaddr_storage();
    auto len     = socklen_t(sizeof(storage));
    ensure(getsockname(fd.as_handle(), std::bit_cast<sockaddr*>(&storage), &len) == 0, "getsockname failed: {}", strerror(errno));
    unwrap(addr, Address::from_sockaddr(std::bit_cast<sockaddr*>(&storage), len));
    return addr.port();
}

auto UDPSocket::send_to(const BytesSpan data, const Address& dest) const -> SendResult {
    if(!ipv6 && dest.family() == AF_INET6) {
        return SendResult::UnknownError;
    }
    const auto native = to_native(dest, ipv6);
    if(sendto(fd.as_handle(), data.data(), data.size(), 0, std::bit_cast<const sockaddr*>(&native.storage), native.len()) >= 0) {
        return SendResult::Success;
    }
    switch(errno) {
    case EAGAIN:
#if EAGAIN != EWOULDBLOCK
    case EWOULDBLOCK:
#endif
        return SendResult::WouldBlock;
    case EMSGSIZE:
        return SendResult::MessageTooLarge;
    default:
        LOG_DEBUG(logger, "sendto {} failed: {}", dest.to_string(), strerror(errno));
        return SendResult::UnknownError;
    }
}

auto UDPSocket::recv_from(const BytesMutSpan buffer) const -> coop::Async<std::optional<std::pair<size_t, Address>>> {
loop:
    auto storage = sockaddr_storage();
    auto len     = socklen_t(sizeof(storage));
    auto ret     = recvfrom(fd.as_handle(), buffer.data(), buffer.size(), MSG_TRUNC, std::bit_cast<sockaddr*>(&storage), &len);
    if(ret < 0) {
        if(errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
            co_await coop::wait_for_file(fd.as_handle(), true, false);
            goto loop;
        }
        if(errno == ECONNREFUSED) {
            // icmp port unreachable from a previous sendto, not fatal for udp
            goto loop;
        }
        coop_bail("recvfrom failed: {}", strerror(errno));
    }
    if(size_t(ret) > buffer.size()) {
        LOG_DEBUG(logger, "dropping truncated datagram size={}", ret);
        goto loop;
    }
    const auto addr = Address::from_sockaddr(std::bit_cast<sockaddr*>(&storage), len);
    if(!addr) {
        goto loop;
    }
    co_return std::pair{size_t(ret), *addr};
}

auto UDPSocket::create(const char* const device) -> std::optional<UDPSocket> {
    auto ret = UDPSocket{.fd = socket(AF_INET6, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0), .ipv6 = true};
    if(ret.fd.as_handle() >= 0) {
        const auto off = 0;
        ensure(setsockopt(ret.fd.as_handle(), IPPROTO_IPV6, IPV6_V6ONLY, &off, sizeof(off)) == 0, "failed to enable dual-stack: {}", strerror(errno));
        ensure(bind_to_device(ret.fd.as_handle(), device));
        auto addr        = sockaddr_in6();
        addr.sin6_family = AF_INET6;
        addr.sin6_addr   = in6addr_any;
        ensure(bind(ret.fd.as_handle(), std::bit_cast<sockaddr*>(&addr), sizeof(addr)) == 0, "bind failed: {}", strerror(errno));
    } else {
        LOG_INFO(logger, "ipv6 socket unavailable, falling back to ipv4: {}", strerror(errno));
        ret = UDPSocket{.fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0), .ipv6 = false};
        ensure(ret.fd.as_handle() >= 0, "socket failed: {}", strerror(errno));
        ensure(bind_to_device(ret.fd.as_handle(), device));
        auto addr       = sockaddr_in();
        addr.sin_family = AF_INET;
        ensure(bind(ret.fd.as_handle(), std::bit_cast<sockaddr*>(&addr), sizeof(addr)) == 0, "bind failed: {}", strerror(errno));
    }
    return ret;
}
} // namespace p2p::ice
