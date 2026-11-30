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

// ICE agent (RFC 8445 subset, host and server-reflexive candidates, single component)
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

enum class PairState {
    Frozen,
    Pending, // waiting or in progress
    Succeeded,
    Failed,
};

// all local host candidates share one socket bound to the wildcard address,
// so they are undifferentiated for sending and a pair is identified by its remote candidate.
// (relayed local candidates will need dedicated pairs, like libjuice does)
struct Pair {
    Candidate         remote;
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
    };

    // callbacks, invoked on the runner thread
    // do not destroy the agent inside them
    std::function<void(std::string)> on_candidate      = [](std::string) {}; // "a=candidate:..." line
    std::function<void()>            on_gathering_done = [] {};
    std::function<void(State)>       on_state_changed  = [](State) {};
    std::function<void(BytesSpan)>   on_received       = [](BytesSpan) {};

    // private
    Params                             params;
    State                              state = State::New;
    bool                               controlling;
    uint64_t                           tiebreaker;
    Description                        local;
    std::optional<Description>         remote; // credentials only, remote candidates live in pairs
    std::optional<UDPSocket>           socket;
    std::vector<std::unique_ptr<Pair>> pairs; // sorted by priority, highest first
    Pair*                              selected = nullptr;
    std::optional<Address>             server;
    Transaction                        server_tx;
    bool                               gathering_done = false;
    std::optional<Clock::time_point>   pac_deadline;
    std::optional<Clock::time_point>   nomination_deadline;
    BytesVec                           recv_buffer;
    std::optional<coop::Thread>        resolver;
    coop::TaskHandle                   resolve_task;
    coop::TaskHandle                   recv_task;
    coop::TaskHandle                   tick_task;

    auto change_state(State new_state) -> void;
    auto find_pair(const Address& addr) -> Pair*;
    auto add_pair(Candidate remote_candidate) -> Pair*;
    auto unfreeze(Pair& pair) -> void;
    auto update_pair_priorities() -> void;
    auto arm_transmission(Transaction& tx, Clock::duration delay, bool check) -> void;
    auto arm_keepalive(Transaction& tx) -> void;
    auto transmit(Transaction& tx, const Address& dest, Pair* pair, Clock::time_point now) -> bool;
    auto send_request(Transaction& tx, const Address& dest, Pair* pair) -> bool;
    auto send_response(const stun::Message& request, const Address& dest, std::optional<stun::ErrorCode> error) -> void;
    auto update_gathering_done() -> void;
    auto update_pac_timer() -> void;
    auto bookkeeping() -> void;
    auto next_wakeup() const -> Clock::duration;
    auto handle_datagram(BytesSpan data, const Address& src) -> void;
    auto handle_request(const stun::Message& msg, BytesSpan data, const Address& src) -> void;
    auto handle_response(const stun::Message& msg, BytesSpan data, const Address& src) -> void;
    auto resolve_server() -> coop::Async<void>;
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
