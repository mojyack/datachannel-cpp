#pragma once
#include <coop/generator.hpp>

#include "../util/bytes.hpp"
#include "../util/fd.hpp"
#include "addr.hpp"

namespace p2p {
enum class SendResult {
    Success,
    WouldBlock,
    MessageTooLarge,
    UnknownError,
};
}

namespace p2p::ice {
// non-blocking udp socket
// dual-stack if ipv6 is available, otherwise ipv4 only
struct UDPSocket {
    FileDescriptor fd;
    bool           ipv6;

    auto port() const -> std::optional<uint16_t>;
    auto send_to(BytesSpan data, const Address& dest) const -> SendResult;
    // returns received size and source address
    auto recv_from(BytesMutSpan buffer) const -> coop::Async<std::optional<std::pair<size_t, Address>>>;

    // device: interface name to bind to (SO_BINDTODEVICE), nullptr for any
    static auto create(const char* device = nullptr) -> std::optional<UDPSocket>;
};
} // namespace p2p::ice
