#pragma once
#include <chrono>
#include <functional>
#include <memory>

#include <coop/generator.hpp>
#include <coop/task-handle-pre.hpp>
#include <coop/thread-pre.hpp>

#include "sdp.hpp"
#include "stun.hpp"
#include "udp.hpp"

// ICE agent (RFC 8445 subset, host, server-reflexive and relayed candidates, single component)
namespace p2p::ice {
using Clock = std::chrono::steady_clock;

enum class State {
    New,
    Connecting,
    Connected, // a valid pair exists, not nominated yet
    Completed, // a pair is nominated
    Failed,
};

auto state_to_string(State state) -> const char*;

// STUN request transaction with retransmission schedule
struct Transaction {
    enum class State {
        Idle,
        Pending,   // sending request with retransmissions
        Succeeded, // done
        Keepalive, // sending periodic consent checks
        Failed,
        Cancelled,
    };

    State                            state = State::Idle;
    stun::TransactionID              txid;
    bool                             txid_expired = true;
    std::optional<Clock::time_point> next_transmission;
    Clock::duration                  rto;
    int                              retransmissions;
    bool                             sent_as_controlling; // role at transmission, for role conflict handling
};

struct TurnServer {
    std::string host;
    uint16_t    port = 3478;
    std::string username;
    std::string password;
};

// TURN request transaction with periodic refresh
struct TurnRequest {
    uint16_t                         method;
    Address                          peer;            // CreatePermission (port ignored) and ChannelBind
    uint16_t                         channel = 0;     // ChannelBind
    bool                             done    = false; // succeeded at least once
    Transaction                      tx;
    std::optional<Clock::time_point> refresh_at;
};

// TURN allocation (RFC 8656, udp, ipv4 relay), one per server
struct Relay {
    TurnServer               config;
    std::optional<Address>   server;
    std::optional<Address>   relayed;
    std::string              realm;
    std::string              nonce;
    std::string              key;                                            // long-term credential key, empty until the first 401
    TurnRequest              allocation = {.method = stun::method_allocate}; // Allocate, then Refresh
    std::vector<TurnRequest> permissions;
    std::vector<TurnRequest> channels;
};

enum class PairState {
    Frozen,
    Pending, // waiting or in progress
    Succeeded,
    Failed,
};

// all local host candidates share one socket bound to the wildcard address,
// so they are undifferentiated for sending and a pair is identified by its remote candidate,
// plus the relay for relayed local candidates.
struct Pair {
    Candidate         remote;
    Relay*            relay = nullptr; // nullptr for host candidates
    uint64_t          priority;
    PairState         state                = PairState::Frozen;
    bool              nomination_requested = false;
    bool              nominated            = false;
    Clock::time_point consent_expiry;
    Transaction       tx;
};

struct Agent {
    struct Params {
        const char* stun_host = nullptr; // nullptr to disable server-reflexive candidates
        uint16_t    stun_port = 3478;
        bool        controlling;
        // TURN servers, one ipv4 allocation per server
        std::vector<TurnServer> turn_servers;
        // use relayed candidates only (no host/server-reflexive candidates), for testing and debugging
        bool relay_only = false;
        // interface name to bind all traffic to (SO_BINDTODEVICE), nullptr for any
        const char* bind_device = nullptr;
    };

    // callbacks, invoked on the runner thread
    // do not destroy the agent inside them
    std::function<void(std::string)> on_candidate      = [](std::string) {}; // "a=candidate:..." line
    std::function<void()>            on_gathering_done = [] {};
    std::function<void(State)>       on_state_changed  = [](State) {};
    std::function<void(BytesSpan)>   on_received       = [](BytesSpan) {};

    // private
    Params                              params;
    State                               state = State::New;
    bool                                controlling;
    uint64_t                            tiebreaker;
    Description                         local;
    std::optional<Description>          remote;            // credentials only
    std::vector<Candidate>              remote_candidates; // signaled ones, to make pairs for later relays
    std::optional<UDPSocket>            socket;
    std::vector<std::unique_ptr<Pair>>  pairs; // sorted by priority, highest first
    Pair*                               selected = nullptr;
    std::optional<Address>              server;
    Transaction                         server_tx;
    std::vector<std::unique_ptr<Relay>> relays;
    bool                                resolving      = false;
    bool                                gathering_done = false;
    std::optional<Clock::time_point>    pac_deadline;
    std::optional<Clock::time_point>    nomination_deadline;
    BytesVec                            recv_buffer;
    std::optional<coop::Thread>         resolver;
    coop::TaskHandle                    resolve_task;
    coop::TaskHandle                    recv_task;
    coop::TaskHandle                    tick_task;

    auto change_state(State new_state) -> void;
    auto find_pair(const Address& addr, const Relay* relay) -> Pair*;
    auto add_pair(Candidate remote_candidate, Relay* relay) -> Pair*;
    auto add_remote(Candidate remote_candidate) -> void;
    auto unfreeze(Pair& pair) -> void;
    auto update_pair_priorities() -> void;
    auto arm_transmission(Transaction& tx, Clock::duration delay, bool check) -> void;
    auto arm_keepalive(Transaction& tx) -> void;
    auto send_to(BytesSpan data, const Address& dest, const Relay* relay) -> SendResult;
    auto send_request(Transaction& tx, const Address& dest, Pair* pair) -> bool;
    auto send_response(const stun::Message& request, const Address& dest, const Relay* relay, std::optional<stun::ErrorCode> error) -> void;
    auto send_turn_request(Relay& relay, TurnRequest& req) -> bool;
    auto ensure_turn_request(std::vector<TurnRequest>& list, uint16_t method, Address peer) -> void;
    auto turn_bookkeeping(Relay& relay, Clock::time_point now) -> void;
    auto update_gathering_done() -> void;
    auto update_pac_timer() -> void;
    auto bookkeeping() -> void;
    auto next_wakeup() const -> Clock::duration;
    auto handle_datagram(BytesSpan data, const Address& src) -> void;
    auto handle_relay_datagram(Relay& relay, BytesSpan data) -> void;
    auto handle_turn_response(Relay& relay, const stun::Message& msg, BytesSpan data) -> bool;
    auto handle_peer_datagram(BytesSpan data, const Address& src, Relay* relay) -> void;
    auto handle_request(const stun::Message& msg, BytesSpan data, const Address& src, Relay* relay) -> void;
    auto handle_response(const stun::Message& msg, BytesSpan data, const Address& src, Relay* relay) -> void;
    auto resolve(const char* host, uint16_t port, bool ipv4_only) -> coop::Async<std::optional<Address>>;
    auto resolve_servers() -> coop::Async<void>;
    auto recv_loop() -> coop::Async<void>;
    auto tick_loop() -> coop::Async<void>;

    // public
    auto get_local_description() const -> std::string;
    auto set_remote_description(std::string_view sdp) -> bool;
    auto add_remote_candidate(std::string_view str) -> bool;
    // binds the socket, reports host candidates, and starts background tasks
    auto gather() -> coop::Async<bool>;
    // sends to the selected pair
    auto send(BytesSpan data) -> SendResult;

    Agent(Params params);
    ~Agent();
};
} // namespace p2p::ice
