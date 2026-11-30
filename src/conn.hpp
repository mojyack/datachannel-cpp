#pragma once
#include "ice/agent.hpp"
#include "net/packet-parser.hpp"
#include "protocol.hpp"

namespace p2p {
struct ConnectContext;

struct Connection {
    // private
    net::PacketParser           parser;
    std::unique_ptr<ice::Agent> agent;
    ConnectContext*             connect_context = nullptr; // valid while connect() is running

    // callbacks
    // called on the runner thread, do not destroy the connection inside them
    std::function<void(BytesSpan)> on_received     = [](BytesSpan) {};
    std::function<void()>          on_disconnected = [] {};

    auto push_signaling_data(PrependableBuffer buffer) -> coop::Async<bool>;
    auto send_data(BytesSpan data) -> SendResult;
    // stops the ice agent
    // the peer detects it by consent expiry
    auto close() -> void;

    struct Params {
        std::function<coop::Async<bool>()> start_backend;
        const char*                        stun_addr; // nullptr to use host candidates only
        uint16_t                           stun_port;
        bool                               controlling;
        std::vector<ice::TurnServer>       turn_servers;
        bool                               relay_only  = false;   // for debugging
        const char*                        bind_device = nullptr; // interface name to bind to, nullptr for any
    };
    auto connect(Params params) -> coop::Async<bool>;
};
} // namespace p2p
