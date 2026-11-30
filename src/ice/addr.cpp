#include <cstring>
#include <format>

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>

#include "../macros/logger.hpp"
#include "addr.hpp"
#include "log.hpp"

#define CUTIL_MACROS_PRINT_FUNC(...) LOG_ERROR(logger, __VA_ARGS__)
#include "../macros/assert.hpp"

namespace p2p::ice {
namespace {
auto as_in(const sockaddr_storage& s) -> const sockaddr_in& {
    return *std::bit_cast<const sockaddr_in*>(&s);
}

auto as_in6(const sockaddr_storage& s) -> const sockaddr_in6& {
    return *std::bit_cast<const sockaddr_in6*>(&s);
}
} // namespace

auto Address::family() const -> int {
    return storage.ss_family;
}

auto Address::len() const -> socklen_t {
    return family() == AF_INET ? sizeof(sockaddr_in) : sizeof(sockaddr_in6);
}

auto Address::port() const -> uint16_t {
    return ntohs(family() == AF_INET ? as_in(storage).sin_port : as_in6(storage).sin6_port);
}

auto Address::set_port(const uint16_t port) -> void {
    auto& p = family() == AF_INET ? std::bit_cast<sockaddr_in*>(&storage)->sin_port : std::bit_cast<sockaddr_in6*>(&storage)->sin6_port;
    p       = htons(port);
}

auto Address::host() const -> std::string {
    auto buf = std::array<char, INET6_ADDRSTRLEN>();
    if(family() == AF_INET) {
        inet_ntop(AF_INET, &as_in(storage).sin_addr, buf.data(), buf.size());
    } else {
        inet_ntop(AF_INET6, &as_in6(storage).sin6_addr, buf.data(), buf.size());
    }
    return buf.data();
}

auto Address::to_string() const -> std::string {
    return family() == AF_INET ? std::format("{}:{}", host(), port()) : std::format("[{}]:{}", host(), port());
}

auto Address::is_loopback() const -> bool {
    if(family() == AF_INET) {
        return (ntohl(as_in(storage).sin_addr.s_addr) >> 24) == 127;
    } else {
        return IN6_IS_ADDR_LOOPBACK(&as_in6(storage).sin6_addr);
    }
}

auto Address::is_link_local() const -> bool {
    if(family() == AF_INET) {
        return (ntohl(as_in(storage).sin_addr.s_addr) >> 16) == 0xA9FE; // 169.254.0.0/16
    } else {
        return IN6_IS_ADDR_LINKLOCAL(&as_in6(storage).sin6_addr);
    }
}

auto Address::operator==(const Address& o) const -> bool {
    if(family() != o.family() || port() != o.port()) {
        return false;
    }
    if(family() == AF_INET) {
        return as_in(storage).sin_addr.s_addr == as_in(o.storage).sin_addr.s_addr;
    } else {
        return std::memcmp(&as_in6(storage).sin6_addr, &as_in6(o.storage).sin6_addr, sizeof(in6_addr)) == 0;
    }
}

auto Address::from_string(const std::string_view host, const uint16_t port) -> std::optional<Address> {
    const auto str = std::string(host);
    auto       ret = Address();
    if(auto& in = *std::bit_cast<sockaddr_in*>(&ret.storage); inet_pton(AF_INET, str.data(), &in.sin_addr) == 1) {
        in.sin_family = AF_INET;
    } else if(auto& in6 = *std::bit_cast<sockaddr_in6*>(&ret.storage); inet_pton(AF_INET6, str.data(), &in6.sin6_addr) == 1) {
        in6.sin6_family = AF_INET6;
    } else {
        return std::nullopt;
    }
    ret.set_port(port);
    return ret;
}

auto Address::from_sockaddr(const sockaddr* const addr, const socklen_t len) -> std::optional<Address> {
    auto ret = Address();
    switch(addr->sa_family) {
    case AF_INET:
        ensure(len >= sizeof(sockaddr_in));
        std::memcpy(&ret.storage, addr, sizeof(sockaddr_in));
        return ret;
    case AF_INET6: {
        ensure(len >= sizeof(sockaddr_in6));
        const auto& in6 = *std::bit_cast<const sockaddr_in6*>(addr);
        if(IN6_IS_ADDR_V4MAPPED(&in6.sin6_addr)) {
            auto& in      = *std::bit_cast<sockaddr_in*>(&ret.storage);
            in.sin_family = AF_INET;
            in.sin_port   = in6.sin6_port;
            std::memcpy(&in.sin_addr, in6.sin6_addr.s6_addr + 12, 4);
        } else {
            std::memcpy(&ret.storage, addr, sizeof(sockaddr_in6));
        }
        return ret;
    }
    default:
        bail("unsupported address family {}", addr->sa_family);
    }
}

auto enumerate_host_addresses(const bool ipv6, const char* const device) -> std::vector<Address> {
    auto ifas = (ifaddrs*)(nullptr);
    if(getifaddrs(&ifas) != 0) {
        LOG_ERROR(logger, "getifaddrs failed: {}", strerror(errno));
        return {};
    }
    auto ret      = std::vector<Address>();
    auto loopback = std::vector<Address>();
    for(auto ifa = ifas; ifa != nullptr; ifa = ifa->ifa_next) {
        if(!(ifa->ifa_flags & IFF_UP) || ifa->ifa_addr == nullptr || (device != nullptr && std::strcmp(ifa->ifa_name, device) != 0)) {
            continue;
        }
        const auto family = ifa->ifa_addr->sa_family;
        if(family != AF_INET && (family != AF_INET6 || !ipv6)) {
            continue;
        }
        auto addr_o = Address::from_sockaddr(ifa->ifa_addr, family == AF_INET ? sizeof(sockaddr_in) : sizeof(sockaddr_in6));
        if(!addr_o) {
            continue;
        }
        auto& addr = *addr_o;
        addr.set_port(0);
        if(addr.is_link_local()) {
            continue;
        }
        auto& list = (ifa->ifa_flags & IFF_LOOPBACK) || addr.is_loopback() ? loopback : ret;
        if(std::ranges::find(list, addr) == list.end()) {
            list.push_back(addr);
        }
    }
    freeifaddrs(ifas);
    return ret.empty() ? loopback : ret;
}
} // namespace p2p::ice
