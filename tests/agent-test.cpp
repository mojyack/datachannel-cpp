// connects two agents directly, including role conflict cases and interface binding
#include <coop/promise.hpp>
#include <coop/runner.hpp>
#include <coop/timer.hpp>

#include "macros/coop-assert.hpp"
#include "p2p/ice/agent.hpp"
#include "util/span.hpp"

namespace {
using namespace std::chrono_literals;
namespace ice = p2p::ice;

auto run(const bool controlling1, const bool controlling2, const char* const device = nullptr) -> coop::Async<bool> {
    PRINT("==== controlling: {} {} device: {} ====", controlling1, controlling2, device != nullptr ? device : "any");
    auto a1       = ice::Agent({.controlling = controlling1, .bind_device = device});
    auto a2       = ice::Agent({.controlling = controlling2, .bind_device = device});
    auto received = std::vector<std::string>();

    a1.on_candidate = [&a2](std::string desc) { a2.add_remote_candidate(desc); };
    a2.on_candidate = [&a1](std::string desc) { a1.add_remote_candidate(desc); };
    a2.on_received  = [&received](BytesSpan data) { received.emplace_back(span_as_str(data)); };
    coop_ensure(a1.set_remote_description(a2.get_local_description()));
    coop_ensure(a2.set_remote_description(a1.get_local_description()));
    coop_ensure(co_await a1.gather());
    coop_ensure(co_await a2.gather());

    for(auto i = 0; a1.state != ice::State::Completed || a2.state != ice::State::Completed; i += 1) {
        coop_ensure(i < 500, "timeout a1={} a2={}", ice::state_to_string(a1.state), ice::state_to_string(a2.state));
        co_await coop::sleep(10ms);
    }
    coop_ensure(a1.controlling != a2.controlling, "role conflict not resolved");
    coop_ensure(a1.send(str_as_span("hello")) == p2p::SendResult::Success);
    for(auto i = 0; received.empty(); i += 1) {
        coop_ensure(i < 100, "data not received");
        co_await coop::sleep(10ms);
    }
    coop_ensure(received[0] == "hello");
    co_return true;
}

auto pass = false;

auto test() -> coop::Async<void> {
    coop_ensure(co_await run(true, false));
    coop_ensure(co_await run(true, true));
    coop_ensure(co_await run(false, false));

    PRINT("==== host addresses of lo ====");
    const auto lo_addrs = ice::enumerate_host_addresses(true, "lo");
    coop_ensure(!lo_addrs.empty());
    for(const auto& addr : lo_addrs) {
        coop_ensure(addr.is_loopback(), "non-loopback address {}", addr.to_string());
    }
    coop_ensure(co_await run(true, false, "lo"));

    PRINT("==== invalid device ====");
    auto bad = ice::Agent({.controlling = true, .bind_device = "nonexistent0"});
    coop_ensure(!co_await bad.gather(), "gather succeeded with invalid device");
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
