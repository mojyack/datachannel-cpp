#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <sys/socket.h>

namespace p2p::ice {
// ipv4 or ipv6 transport address
// ipv4-mapped ipv6 addresses are always unmapped to plain ipv4
struct Address {
    sockaddr_storage storage = {};

    auto family() const -> int;
    auto len() const -> socklen_t;
    auto port() const -> uint16_t;
    auto set_port(uint16_t port) -> void;
    auto host() const -> std::string;
    auto to_string() const -> std::string;
    auto is_loopback() const -> bool;
    auto is_link_local() const -> bool;
    auto operator==(const Address& o) const -> bool;

    // numeric host only
    static auto from_string(std::string_view host, uint16_t port) -> std::optional<Address>;
    static auto from_sockaddr(const sockaddr* addr, socklen_t len) -> std::optional<Address>;
};

// host addresses of up interfaces, excluding loopback and link-local
// if nothing is found, loopback addresses are returned instead
// device: only addresses of this interface, nullptr for all
auto enumerate_host_addresses(bool ipv6, const char* device = nullptr) -> std::vector<Address>;
} // namespace p2p::ice
