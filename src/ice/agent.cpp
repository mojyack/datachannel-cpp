#include <algorithm>
#include <cstring>

#include <coop/promise.hpp>
#include <coop/runner.hpp>
#include <coop/task-handle.hpp>
#include <coop/thread.hpp>
#include <coop/timer.hpp>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/random.h>

#include "../macros/autoptr.hpp"
#include "../macros/logger.hpp"
#include "agent.hpp"
#include "log.hpp"

#define CUTIL_MACROS_PRINT_FUNC(...) LOG_ERROR(logger, __VA_ARGS__)
#include "../macros/coop-unwrap.hpp"

namespace p2p::ice {
namespace {
using namespace std::chrono_literals;

// RFC 8445 / RFC 8489 / RFC 7675 timers, same values as libjuice
constexpr auto pacing_time            = 50ms;    // Ta
constexpr auto min_rto                = 500ms;   // initial retransmission timeout
constexpr auto last_rto               = 8000ms;  // wait after the last retransmission
constexpr auto check_retransmissions  = 6;       // 39.5s in total
constexpr auto server_retransmissions = 5;       // 23.5s in total
constexpr auto pac_timeout            = 39500ms; // RFC 8863 patiently awaiting connectivity
constexpr auto consent_timeout        = 30s;     // RFC 7675
constexpr auto min_consent_period     = 4000ms;
constexpr auto max_consent_period     = 6000ms;
constexpr auto nomination_timeout     = 2000ms;
constexpr auto idle_wakeup            = 1s;

declare_autoptr(AddrInfo, addrinfo, freeaddrinfo);

auto random_fill(const BytesMutSpan buf) -> void {
    for(auto done = 0uz; done < buf.size();) {
        const auto ret = getrandom(buf.data() + done, buf.size() - done, 0);
        if(ret > 0) {
            done += ret;
        }
    }
}

template <class T>
auto random_value() -> T {
    auto ret = T();
    random_fill({std::bit_cast<std::byte*>(&ret), sizeof(T)});
    return ret;
}

// ice-char, RFC 8839
auto random_string(const size_t len) -> std::string {
    constexpr auto chars = std::string_view("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/");
    auto           buf   = BytesVec(len);
    random_fill(buf);
    auto ret = std::string(len, ' ');
    for(auto i = 0uz; i < len; i += 1) {
        ret[i] = chars[uint8_t(buf[i]) % chars.size()];
    }
    return ret;
}

auto pair_priority(const uint32_t local, const uint32_t remote, const bool controlling) -> uint64_t {
    const auto g = uint64_t(controlling ? local : remote);
    const auto d = uint64_t(controlling ? remote : local);
    return (std::min(g, d) << 32) + (std::max(g, d) << 1) + (g > d ? 1 : 0);
}

auto compute_pair_priority(const Pair& pair, const bool controlling) -> uint64_t {
    // local candidate is undifferentiated, use the host priority of the same family
    const auto local = compute_priority(CandidateType::Host, pair.remote.address.family(), 0);
    return pair_priority(local, pair.remote.priority, controlling);
}
} // namespace

auto state_to_string(const State state) -> const char* {
    switch(state) {
    case State::New:
        return "new";
    case State::Connecting:
        return "connecting";
    case State::Connected:
        return "connected";
    case State::Completed:
        return "completed";
    case State::Failed:
        return "failed";
    }
    return "unknown";
}

auto Agent::change_state(const State new_state) -> void {
    if(state == new_state) {
        return;
    }
    LOG_INFO(logger, "ice state changed to {}", state_to_string(new_state));
    state = new_state;
    on_state_changed(new_state);
}

auto Agent::find_pair(const Address& addr) -> Pair* {
    if(selected != nullptr && selected->remote.address == addr) {
        return selected;
    }
    for(const auto& pair : pairs) {
        if(pair->remote.address == addr) {
            return pair.get();
        }
    }
    return nullptr;
}

auto Agent::add_pair(Candidate remote_candidate) -> Pair* {
    if(const auto pair = find_pair(remote_candidate.address)) {
        LOG_DEBUG(logger, "pair for {} already exists", remote_candidate.address.to_string());
        return pair;
    }
    auto  pair_ptr = std::make_unique<Pair>(Pair{.remote = std::move(remote_candidate)});
    auto& pair     = *pair_ptr;
    pair.priority  = compute_pair_priority(pair, controlling);
    const auto pos = std::ranges::find_if(pairs, [&](const auto& p) { return p->priority < pair.priority; });
    pairs.insert(pos, std::move(pair_ptr));
    LOG_DEBUG(logger, "new pair remote={} priority={}", pair.remote.address.to_string(), pair.priority);

    if(controlling) {
        for(const auto& p : pairs) {
            if(p.get() == &pair) {
                break;
            }
            if(p->state == PairState::Succeeded) {
                // a higher priority pair already succeeded, keep this one frozen
                return &pair;
            }
        }
    }
    // only one component, unfreeze immediately unless a pair is nominated
    if(remote && (selected == nullptr || !selected->nominated)) {
        unfreeze(pair);
    }
    return &pair;
}

auto Agent::unfreeze(Pair& pair) -> void {
    if(pair.state != PairState::Frozen) {
        return;
    }
    pair.state    = PairState::Pending;
    pair.tx.state = Transaction::State::Pending;
    arm_transmission(pair.tx, 0ms, true);
}

auto Agent::update_pair_priorities() -> void {
    for(auto& pair : pairs) {
        pair->priority        = compute_pair_priority(*pair, controlling);
        pair->tx.txid_expired = true;
    }
    std::ranges::stable_sort(pairs, std::greater{}, [](const auto& p) { return p->priority; });
}

auto Agent::arm_transmission(Transaction& tx, const Clock::duration delay, const bool check) -> void {
    if(tx.state != Transaction::State::Keepalive) {
        tx.state = Transaction::State::Pending;
    }
    auto next = Clock::now() + delay;
    if(tx.state == Transaction::State::Pending) {
        tx.rto             = min_rto;
        tx.retransmissions = check ? check_retransmissions : server_retransmissions;
    }

    // find a time slot at least Ta apart from other transmissions
    auto others = std::vector<const Transaction*>{&server_tx};
    for(const auto& pair : pairs) {
        others.push_back(&pair->tx);
    }
    for(auto i = 0uz; i < others.size(); i += 1) {
        const auto other = others[i];
        if(other == &tx || !other->next_transmission) {
            continue;
        }
        const auto diff = next - *other->next_transmission;
        if(diff < pacing_time && diff > -pacing_time) {
            next = *other->next_transmission + pacing_time;
            i    = -1uz; // restart
        }
    }
    tx.next_transmission = next;
}

auto Agent::arm_keepalive(Transaction& tx) -> void {
    tx.state          = Transaction::State::Keepalive;
    tx.txid_expired   = true;
    const auto range  = std::chrono::duration_cast<std::chrono::milliseconds>(max_consent_period - min_consent_period).count();
    const auto period = min_consent_period + std::chrono::milliseconds(random_value<uint32_t>() % (range + 1));
    arm_transmission(tx, period, true);
}

// sends or retransmits a pending request
// returns false if retransmissions are exhausted or sending failed
auto Agent::transmit(Transaction& tx, const Address& dest, Pair* const pair, const Clock::time_point now) -> bool {
    if(tx.retransmissions < 0 || !send_request(tx, dest, pair)) {
        return false;
    }
    tx.retransmissions -= 1;
    if(tx.retransmissions < 0) {
        tx.next_transmission = now + last_rto;
    } else {
        tx.next_transmission = now + tx.rto;
        tx.rto *= 2;
    }
    return true;
}

auto Agent::send_request(Transaction& tx, const Address& dest, Pair* const pair) -> bool {
    if(tx.txid_expired) {
        random_fill(tx.txid);
        tx.txid_expired = false;
    }
    auto msg = stun::Message{.cls = stun::Class::Request, .txid = tx.txid};
    auto key = std::string_view();
    if(pair != nullptr) {
        // RFC 8445 7.2.2 short-term credentials
        msg.username                                             = remote->ufrag + ":" + local.ufrag;
        key                                                      = remote->pwd;
        (controlling ? msg.ice_controlling : msg.ice_controlled) = tiebreaker;
        // RFC 8445 7.1.1 priority with peer-reflexive type preference
        msg.priority = compute_priority(CandidateType::PeerReflexive, dest.family(), 0);
        // RFC 8445 8.1.1 regular nomination
        msg.use_candidate      = controlling && pair->nomination_requested && !pair->nominated;
        tx.sent_as_controlling = controlling;
    }
    unwrap(data, stun::serialize(msg, key));
    LOG_DEBUG(logger, "sending binding request to {}{}", dest.to_string(), msg.use_candidate ? " (use-candidate)" : "");
    return socket->send_to(data, dest) == SendResult::Success;
}

auto Agent::send_response(const stun::Message& request, const Address& dest, std::optional<stun::ErrorCode> error) -> void {
    auto msg = stun::Message{
        .cls  = error ? stun::Class::Error : stun::Class::Success,
        .txid = request.txid,
    };
    if(error) {
        if(error->code == 420) {
            msg.unknown_attributes = request.unknown_required;
        }
        msg.error_code = std::move(error);
    } else {
        msg.mapped_address = dest;
    }
    const auto data = stun::serialize(msg, local.pwd);
    if(!data) {
        return;
    }
    socket->send_to(*data, dest);
}

auto Agent::update_gathering_done() -> void {
    if(gathering_done || server_tx.state == Transaction::State::Pending) {
        return;
    }
    LOG_DEBUG(logger, "gathering done");
    gathering_done = true;
    update_pac_timer();
    on_gathering_done();
}

auto Agent::update_pac_timer() -> void {
    if(!pac_deadline && remote && gathering_done) {
        pac_deadline = Clock::now() + pac_timeout;
    }
}

auto Agent::bookkeeping() -> void {
    const auto now = Clock::now();
    const auto due = [now](const Transaction& tx) { return tx.next_transmission && *tx.next_transmission <= now; };

    if(server && server_tx.state == Transaction::State::Pending && due(server_tx)) {
        if(!transmit(server_tx, *server, nullptr, now)) {
            LOG_INFO(logger, "stun server binding failed");
            server_tx.state = Transaction::State::Failed;
            server_tx.next_transmission.reset();
            update_gathering_done();
        }
    }

    for(auto& pair_ptr : pairs) {
        auto& pair = *pair_ptr;
        auto& tx   = pair.tx;
        switch(tx.state) {
        case Transaction::State::Pending:
            if(due(tx) && !transmit(tx, pair.remote.address, &pair, now)) {
                LOG_DEBUG(logger, "check failed remote={}", pair.remote.address.to_string());
                tx.state = Transaction::State::Failed;
                tx.next_transmission.reset();
                pair.state = PairState::Failed;
            }
            break;
        case Transaction::State::Keepalive:
            if(pair.consent_expiry <= now) {
                LOG_INFO(logger, "consent expired remote={}", pair.remote.address.to_string());
                tx.state = Transaction::State::Failed;
                tx.next_transmission.reset();
                pair.state = PairState::Failed;
                break;
            }
            if(due(tx)) {
                // consent check, also works as keepalive (RFC 7675 4)
                tx.txid_expired = true;
                send_request(tx, pair.remote.address, &pair);
                arm_keepalive(tx);
            }
            break;
        default:
            tx.next_transmission.reset();
            break;
        }
    }

    // pick the selected pair, in priority order
    auto pending   = 0;
    auto nominated = (Pair*)(nullptr);
    auto best      = (Pair*)(nullptr);
    for(auto& pair : pairs) {
        if(pair->nominated) {
            // RFC 8445 8.1.1 use the highest priority nominated pair
            if(nominated == nullptr) {
                nominated = best = pair.get();
            }
        } else if(pair->state == PairState::Succeeded) {
            if(best == nullptr) {
                best = pair.get();
            }
        } else if(pair->state == PairState::Pending) {
            if(controlling && best != nullptr) {
                // a higher priority pair will be used, stop checking
                pair->state = PairState::Frozen;
            } else {
                pending += 1;
            }
        }
    }
    if(controlling && nominated != nullptr) {
        // RFC 8445 8.1.1 must not nominate another pair
        for(auto& pair : pairs) {
            if(pair.get() != nominated && pair->state == PairState::Pending) {
                pair->state = PairState::Frozen;
            }
        }
        pending = 0;
    }
    for(auto& pair : pairs) {
        auto& tx = pair->tx;
        if(pair->state == PairState::Frozen && tx.state != Transaction::State::Idle && tx.state != Transaction::State::Cancelled) {
            tx.state = Transaction::State::Cancelled;
            tx.next_transmission.reset();
        }
    }

    if(nominated != nullptr && nominated->state == PairState::Failed) {
        LOG_WARN(logger, "lost connectivity");
        selected = nullptr;
        change_state(State::Failed);
        return;
    }

    if(best != nullptr) {
        if(selected != best) {
            LOG_INFO(logger, "selected pair remote={}{}", best->remote.address.to_string(), best->nominated ? " (nominated)" : "");
            selected = best;
            if(controlling) {
                nomination_deadline = now + nomination_timeout;
            }
        }
        if(nominated != nullptr) {
            if(state == State::Connecting) {
                change_state(State::Connected);
            }
            change_state(State::Completed);
            // consent checks only on the nominated pair
            if(nominated->tx.state != Transaction::State::Keepalive) {
                arm_keepalive(nominated->tx);
            }
            for(auto& pair : pairs) {
                if(pair.get() != nominated && pair->tx.state == Transaction::State::Keepalive) {
                    pair->tx.state = Transaction::State::Succeeded;
                    pair->tx.next_transmission.reset();
                }
            }
        } else {
            change_state(State::Connected);
            if(controlling && !best->nomination_requested &&
               (pending == 0 || (nomination_deadline && now >= *nomination_deadline))) {
                LOG_DEBUG(logger, "requesting nomination remote={}", best->remote.address.to_string());
                best->nomination_requested = true;
                best->tx.state             = Transaction::State::Pending;
                best->tx.txid_expired      = true;
                arm_transmission(best->tx, 0ms, true);
            }
        }
    } else if(pending == 0 && pac_deadline && now >= *pac_deadline) {
        LOG_WARN(logger, "connectivity checks failed");
        change_state(State::Failed);
    }
}

auto Agent::next_wakeup() const -> Clock::duration {
    const auto now    = Clock::now();
    auto       next   = now + (state == State::Completed ? idle_wakeup : pacing_time);
    const auto update = [&next](const std::optional<Clock::time_point>& t) {
        if(t) {
            next = std::min(next, *t);
        }
    };
    update(server_tx.next_transmission);
    for(const auto& pair : pairs) {
        update(pair->tx.next_transmission);
    }
    if(selected != nullptr && selected->tx.state == Transaction::State::Keepalive) {
        update(selected->consent_expiry);
    }
    return std::max(next - now, Clock::duration(0));
}

auto Agent::handle_datagram(const BytesSpan data, const Address& src) -> void {
    if(state == State::Failed) {
        return;
    }
    if(!stun::is_stun(data)) {
        if(find_pair(src) != nullptr) {
            on_received(data);
        } else {
            LOG_DEBUG(logger, "dropping datagram from unknown address {}", src.to_string());
        }
        return;
    }
    const auto msg = stun::parse(data);
    if(!msg || msg->method != stun::method_binding) {
        LOG_DEBUG(logger, "dropping invalid stun message from {}", src.to_string());
        return;
    }
    switch(msg->cls) {
    case stun::Class::Request:
        handle_request(*msg, data, src);
        break;
    case stun::Class::Success:
    case stun::Class::Error:
        handle_response(*msg, data, src);
        break;
    case stun::Class::Indication:
        break;
    }
}

auto Agent::handle_request(const stun::Message& msg, const BytesSpan data, const Address& src) -> void {
    LOG_DEBUG(logger, "received binding request from {}", src.to_string());
    // RFC 8445 7.3 verify short-term credentials
    if(!msg.username || !msg.integrity_offset) {
        LOG_DEBUG(logger, "request without credentials, dropping");
        return;
    }
    const auto& username = *msg.username;
    const auto  colon    = username.find(':');
    if(colon == std::string::npos || std::string_view(username).substr(0, colon) != local.ufrag ||
       (remote && std::string_view(username).substr(colon + 1) != remote->ufrag)) {
        LOG_DEBUG(logger, "username mismatch {}, dropping", username);
        return;
    }
    if(!stun::check_integrity(data, msg, local.pwd)) {
        LOG_DEBUG(logger, "integrity check failed, dropping");
        return;
    }
    if(!msg.unknown_required.empty()) {
        send_response(msg, src, stun::ErrorCode{420, "Unknown Attribute"});
        return;
    }
    if(msg.ice_controlling.has_value() == msg.ice_controlled.has_value() || !msg.priority) {
        send_response(msg, src, stun::ErrorCode{400, "Bad Request"});
        return;
    }

    // RFC 8445 7.3.1.1 role conflict
    if(controlling && msg.ice_controlling) {
        if(tiebreaker >= *msg.ice_controlling) {
            send_response(msg, src, stun::ErrorCode{487, "Role Conflict"});
            return;
        }
        LOG_INFO(logger, "role conflict, switching to controlled");
        controlling = false;
        update_pair_priorities();
    } else if(!controlling && msg.ice_controlled) {
        if(tiebreaker < *msg.ice_controlled) {
            send_response(msg, src, stun::ErrorCode{487, "Role Conflict"});
            return;
        }
        LOG_INFO(logger, "role conflict, switching to controlling");
        controlling = true;
        update_pair_priorities();
    }

    // RFC 8445 7.3.1.3 peer-reflexive candidate
    auto pair = find_pair(src);
    if(pair == nullptr) {
        LOG_DEBUG(logger, "new peer-reflexive candidate {}", src.to_string());
        pair = add_pair(Candidate{
            .type       = CandidateType::PeerReflexive,
            .foundation = "prflx",
            .priority   = *msg.priority,
            .address    = src,
        });
    }

    // RFC 8445 7.3.1.5 nomination
    if(msg.use_candidate && !controlling) {
        if(pair->state == PairState::Succeeded) {
            pair->nominated = true;
        } else {
            pair->nomination_requested = true;
        }
    }

    send_response(msg, src, std::nullopt);

    // RFC 8445 7.3.1.4 triggered check
    if(pair->state != PairState::Succeeded && remote) {
        pair->state    = PairState::Pending;
        pair->tx.state = Transaction::State::Pending;
        arm_transmission(pair->tx, pacing_time, true);
    }
}

auto Agent::handle_response(const stun::Message& msg, const BytesSpan data, const Address& src) -> void {
    if(!msg.unknown_required.empty()) {
        LOG_DEBUG(logger, "response with unknown required attributes, dropping");
        return;
    }

    // stun server
    if(server && server_tx.state == Transaction::State::Pending && server_tx.txid == msg.txid) {
        server_tx.state = Transaction::State::Failed;
        server_tx.next_transmission.reset();
        if(msg.cls == stun::Class::Success && msg.mapped_address) {
            // ponytail: the srflx binding is not refreshed, add a 15s keepalive (like libjuice) if signaling can be slow
            server_tx.state   = Transaction::State::Succeeded;
            const auto& addr  = *msg.mapped_address;
            const auto  exist = std::ranges::any_of(local.candidates, [&](const Candidate& c) { return c.address == addr; });
            if(!exist) {
                const auto index     = int(local.candidates.size());
                const auto candidate = Candidate{
                    .type       = CandidateType::ServerReflexive,
                    .foundation = std::to_string(index + 1),
                    .priority   = compute_priority(CandidateType::ServerReflexive, addr.family(), index),
                    .address    = addr,
                };
                local.candidates.push_back(candidate);
                LOG_INFO(logger, "server-reflexive address {}", addr.to_string());
                on_candidate(serialize_candidate(candidate));
            }
        } else {
            LOG_WARN(logger, "stun server returned error {}", msg.error_code ? msg.error_code->code : 0);
        }
        update_gathering_done();
        return;
    }

    // connectivity checks
    const auto iter = std::ranges::find_if(pairs, [&](const auto& p) {
        return (p->tx.state == Transaction::State::Pending || p->tx.state == Transaction::State::Keepalive) && p->tx.txid == msg.txid;
    });
    if(iter == pairs.end()) {
        LOG_DEBUG(logger, "no transaction matches response, dropping");
        return;
    }
    auto& pair = **iter;
    auto& tx   = pair.tx;
    if(msg.integrity_offset ? !stun::check_integrity(data, msg, remote->pwd) : msg.cls == stun::Class::Success) {
        LOG_DEBUG(logger, "response integrity check failed, dropping");
        return;
    }

    if(msg.cls == stun::Class::Error) {
        const auto code = msg.error_code ? msg.error_code->code : 0;
        if(code == 487) {
            // RFC 8445 7.2.5.1 role conflict
            if(tx.sent_as_controlling == controlling) {
                LOG_INFO(logger, "role conflict reported, switching to {}", controlling ? "controlled" : "controlling");
                controlling = !controlling;
                tiebreaker  = random_value<uint64_t>();
                update_pair_priorities();
                tx.state = Transaction::State::Pending;
                arm_transmission(tx, 0ms, true);
            }
        } else {
            // RFC 8445 7.2.5.2.4 unrecoverable error
            LOG_DEBUG(logger, "check failed with error {} remote={}", code, pair.remote.address.to_string());
            tx.state = Transaction::State::Failed;
            tx.next_transmission.reset();
            pair.state = PairState::Failed;
        }
        return;
    }

    // RFC 8445 7.2.5.2.1 non-symmetric addresses
    if(!(src == pair.remote.address)) {
        LOG_DEBUG(logger, "non-symmetric response from {}", src.to_string());
        tx.state = Transaction::State::Failed;
        tx.next_transmission.reset();
        pair.state = PairState::Failed;
        return;
    }
    LOG_DEBUG(logger, "check succeeded remote={}", pair.remote.address.to_string());
    if(tx.state != Transaction::State::Keepalive) {
        tx.state = Transaction::State::Succeeded;
        tx.next_transmission.reset();
    }
    if(selected == nullptr || !selected->nominated) {
        // keep consent until nomination
        arm_keepalive(tx);
    }
    pair.state          = PairState::Succeeded;
    pair.consent_expiry = Clock::now() + consent_timeout;
    if(pair.nomination_requested) {
        pair.nominated = true;
    }
}

auto Agent::resolve_server() -> coop::Async<void> {
    auto result       = AutoAddrInfo();
    auto hints        = addrinfo();
    hints.ai_family   = socket->ipv6 ? AF_UNSPEC : AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    const auto port   = std::to_string(params.stun_port);
    auto       ret    = 0;
    // ponytail: the agent destructor joins this thread, blocking until getaddrinfo returns
    co_await resolver.emplace().run([&] { ret = getaddrinfo(params.stun_host, port.data(), &hints, std::inout_ptr(result)); });
    resolver.reset();
    if(ret != 0) {
        LOG_WARN(logger, "failed to resolve stun server {}: {}", params.stun_host, gai_strerror(ret));
        update_gathering_done();
        co_return;
    }
    // prefer ipv4, since ipv6 host candidates are usually reachable without reflexive ones
    // ponytail: one server address only, query both families if ipv6 srflx is needed
    for(const auto family : {AF_INET, AF_INET6}) {
        for(auto ai = result.get(); ai != nullptr; ai = ai->ai_next) {
            if(ai->ai_family != family) {
                continue;
            }
            if(const auto addr = Address::from_sockaddr(ai->ai_addr, ai->ai_addrlen)) {
                LOG_DEBUG(logger, "stun server {} resolved to {}", params.stun_host, addr->to_string());
                server = *addr;
                arm_transmission(server_tx, 0ms, false);
                co_return;
            }
        }
    }
    LOG_WARN(logger, "no usable address for stun server {}", params.stun_host);
    update_gathering_done();
}

auto Agent::recv_loop() -> coop::Async<void> {
loop:
    const auto result = co_await socket->recv_from(recv_buffer);
    if(!result) {
        LOG_ERROR(logger, "socket error");
        selected = nullptr;
        change_state(State::Failed);
        co_return;
    }
    const auto [size, src] = *result;
    handle_datagram(BytesSpan(recv_buffer).subspan(0, size), src);
    goto loop;
}

auto Agent::tick_loop() -> coop::Async<void> {
loop:
    bookkeeping();
    if(state == State::Failed) {
        co_return;
    }
    co_await coop::sleep(next_wakeup());
    goto loop;
}

auto Agent::get_local_description() const -> std::string {
    return serialize_description(local);
}

auto Agent::set_remote_description(const std::string_view sdp) -> bool {
    unwrap_mut(desc, parse_description(sdp));
    if(remote) {
        ensure(remote->ufrag == desc.ufrag && remote->pwd == desc.pwd, "ice restart is not supported");
        return true;
    }
    auto candidates = std::exchange(desc.candidates, {});
    remote          = std::move(desc);
    // pairs added before the remote credentials can be checked now
    for(auto& pair : pairs) {
        unfreeze(*pair);
    }
    for(auto& candidate : candidates) {
        add_pair(std::move(candidate));
    }
    update_pac_timer();
    return true;
}

auto Agent::add_remote_candidate(const std::string_view str) -> bool {
    auto ignored   = false;
    auto candidate = parse_candidate(str, ignored);
    if(!candidate) {
        if(ignored) {
            LOG_DEBUG(logger, "ignoring unsupported candidate {}", str);
            return true;
        }
        return false;
    }
    LOG_DEBUG(logger, "remote candidate {}", str);
    add_pair(std::move(*candidate));
    return true;
}

auto Agent::gather() -> coop::Async<bool> {
    coop_ensure(!socket, "already gathering");
    coop_unwrap_mut(sock, UDPSocket::create());
    socket.emplace(std::move(sock));
    coop_unwrap(port, socket->port());

    // RFC 8445 5.1.1.1 host candidates
    for(auto addr : enumerate_host_addresses(socket->ipv6)) {
        addr.set_port(port);
        const auto index     = int(local.candidates.size());
        const auto candidate = Candidate{
            .type       = CandidateType::Host,
            .foundation = std::to_string(index + 1),
            .priority   = compute_priority(CandidateType::Host, addr.family(), index),
            .address    = addr,
        };
        local.candidates.push_back(candidate);
        LOG_DEBUG(logger, "host candidate {}", addr.to_string());
        on_candidate(serialize_candidate(candidate));
    }

    auto& runner = *(co_await coop::reveal_runner());
    runner.push_task(recv_loop(), &recv_task);
    runner.push_task(tick_loop(), &tick_task);
    change_state(State::Connecting);
    if(params.stun_host != nullptr) {
        runner.push_task(resolve_server(), &resolve_task);
    } else {
        update_gathering_done();
    }
    co_return true;
}

auto Agent::send(const BytesSpan data) -> SendResult {
    if(selected == nullptr || !socket) {
        return SendResult::UnknownError;
    }
    return socket->send_to(data, selected->remote.address);
}

Agent::Agent(Params params)
    : params(params),
      controlling(params.controlling),
      tiebreaker(random_value<uint64_t>()),
      recv_buffer(65536) {
    // RFC 8445 5.3 at least 24 bits for ufrag, 128 bits for pwd
    local.ufrag = random_string(4);
    local.pwd   = random_string(22);
}

Agent::~Agent() {
    resolver.reset(); // join the resolver thread before destroying the task waiting for it
    for(auto task : {&resolve_task, &recv_task, &tick_task}) {
        if(task->task != nullptr) {
            task->cancel();
        }
    }
}
} // namespace p2p::ice
