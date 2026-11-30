// interoperability test between p2p::ice::Agent and libjuice, host candidates only
#include <atomic>

#include <coop/promise.hpp>
#include <coop/runner.hpp>
#include <coop/timer.hpp>
#include <juice/juice.h>

#include "macros/coop-assert.hpp"
#include "p2p/ice/agent.hpp"
#include "util/critical.hpp"
#include "util/span.hpp"

namespace {
using namespace std::chrono_literals;
namespace ice = p2p::ice;

struct JuiceAgentDeleter {
    static auto operator()(juice_agent_t* ptr) -> void {
        juice_destroy(ptr);
    }
};
using AutoJuiceAgent = std::unique_ptr<juice_agent_t, JuiceAgentDeleter>;

// written from the libjuice thread
struct JuiceEvents {
    Critical<std::vector<std::string>> candidates;
    Critical<std::vector<std::string>> received;
    std::atomic<juice_state_t>         state = JUICE_STATE_DISCONNECTED;
};

struct Peers {
    JuiceEvents                 juice_events;
    AutoJuiceAgent              juice;
    std::unique_ptr<ice::Agent> agent;
    std::vector<std::string>    agent_received;
};

auto create_juice(JuiceEvents& events) -> AutoJuiceAgent {
    auto config = juice_config_t{
        .cb_state_changed = [](juice_agent_t*, const juice_state_t state, void* const ptr) { std::bit_cast<JuiceEvents*>(ptr)->state = state; },
        .cb_candidate     = [](juice_agent_t*, const char* const desc, void* const ptr) { std::bit_cast<JuiceEvents*>(ptr)->candidates.access().second.emplace_back(desc); },
        .cb_recv          = [](juice_agent_t*, const char* const data, const size_t size, void* const ptr) { std::bit_cast<JuiceEvents*>(ptr)->received.access().second.emplace_back(data, size); },
        .user_ptr         = &events,
    };
    return AutoJuiceAgent(juice_create(&config));
}

// polls until cond() is true, forwarding libjuice candidates to our agent
template <class Cond>
auto wait_until(Peers& peers, Cond cond, const std::chrono::steady_clock::duration timeout) -> coop::Async<bool> {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while(true) {
        for(const auto& desc : std::exchange(peers.juice_events.candidates.access().second, {})) {
            coop_ensure(peers.agent->add_remote_candidate(desc));
        }
        if(cond()) {
            co_return true;
        }
        coop_ensure(std::chrono::steady_clock::now() < deadline, "timeout");
        co_await coop::sleep(10ms);
    }
}

auto run(const bool agent_controlling, const bool check_disconnection) -> coop::Async<bool> {
    PRINT("==== agent {} libjuice ====", agent_controlling ? "controlling," : "controlled,");
    auto peers  = Peers();
    peers.juice = create_juice(peers.juice_events);
    coop_ensure(peers.juice);
    peers.agent               = std::make_unique<ice::Agent>(ice::Agent::Params{.controlling = agent_controlling});
    peers.agent->on_candidate = [&peers](std::string desc) {
        juice_add_remote_candidate(peers.juice.get(), desc.data());
    };
    peers.agent->on_received = [&peers](BytesSpan data) {
        peers.agent_received.emplace_back(span_as_str(data));
    };

    // libjuice takes the controlled role if the remote description is set before gathering
    auto juice_desc = std::array<char, JUICE_MAX_SDP_STRING_LEN>();
    if(agent_controlling) {
        coop_ensure(juice_set_remote_description(peers.juice.get(), peers.agent->get_local_description().data()) == JUICE_ERR_SUCCESS);
        coop_ensure(juice_get_local_description(peers.juice.get(), juice_desc.data(), juice_desc.size()) == JUICE_ERR_SUCCESS);
        coop_ensure(peers.agent->set_remote_description(juice_desc.data()));
        coop_ensure(co_await peers.agent->gather());
        coop_ensure(juice_gather_candidates(peers.juice.get()) == JUICE_ERR_SUCCESS);
    } else {
        coop_ensure(juice_gather_candidates(peers.juice.get()) == JUICE_ERR_SUCCESS);
        coop_ensure(juice_get_local_description(peers.juice.get(), juice_desc.data(), juice_desc.size()) == JUICE_ERR_SUCCESS);
        coop_ensure(peers.agent->set_remote_description(juice_desc.data()));
        coop_ensure(juice_set_remote_description(peers.juice.get(), peers.agent->get_local_description().data()) == JUICE_ERR_SUCCESS);
        coop_ensure(co_await peers.agent->gather());
    }

    coop_ensure(co_await wait_until(
                    peers, [&] { return peers.agent->state == ice::State::Completed && peers.juice_events.state == JUICE_STATE_COMPLETED; }, 10s),
                "agent={} juice={}", ice::state_to_string(peers.agent->state), juice_state_to_string(peers.juice_events.state));
    coop_ensure(peers.agent->controlling == agent_controlling);

    coop_ensure(peers.agent->send(str_as_span("hello juice")) == p2p::SendResult::Success);
    coop_ensure(juice_send(peers.juice.get(), "hello agent", 11) == JUICE_ERR_SUCCESS);
    coop_ensure(co_await wait_until(
        peers, [&] { return !peers.agent_received.empty() && !peers.juice_events.received.access().second.empty(); }, 5s));
    coop_ensure(peers.agent_received[0] == "hello agent");
    coop_ensure(peers.juice_events.received.access().second[0] == "hello juice");

    if(check_disconnection) {
        PRINT("==== note: this step takes a while ====");
        peers.juice.reset();
        coop_ensure(co_await wait_until(peers, [&] { return peers.agent->state == ice::State::Failed; }, 45s));
    }
    co_return true;
}

auto pass = false;

auto test() -> coop::Async<void> {
    juice_set_log_level(JUICE_LOG_LEVEL_WARN);
    coop_ensure(co_await run(true, false));
    coop_ensure(co_await run(false, true));
    pass = true;
}
} // namespace

auto main() -> int {
    auto runner = coop::Runner();
    runner.push_task(test());
    runner.run();
    if(pass) {
        std::println("pass");
        return 0;
    } else {
        return -1;
    }
}
