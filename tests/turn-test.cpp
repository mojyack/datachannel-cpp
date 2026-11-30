// connects two agents through a local coturn instance
// usage: turn-test /path/to/turnserver
#include <filesystem>

#include <coop/promise.hpp>
#include <coop/runner.hpp>
#include <coop/timer.hpp>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include "macros/coop-assert.hpp"
#include "p2p/ice/agent.hpp"
#include "util/span.hpp"

namespace {
using namespace std::chrono_literals;
namespace ice = p2p::ice;

auto turn = ice::TurnServer{.host = "127.0.0.1", .username = "user", .password = "pass"};

auto relay_used(const ice::Agent& agent) -> bool {
    return agent.selected != nullptr && agent.selected->relay != nullptr;
}

auto channel_bound(const ice::Agent& agent) -> bool {
    return !agent.relays.empty() && !agent.relays[0]->channels.empty() && agent.relays[0]->channels[0].done;
}

template <class F>
auto wait_until(F cond, const int timeout_ms) -> coop::Async<bool> {
    for(auto i = 0; !cond(); i += 1) {
        if(i * 10 >= timeout_ms) {
            co_return false;
        }
        co_await coop::sleep(10ms);
    }
    co_return true;
}

auto exchange(ice::Agent& a1, ice::Agent& a2, std::vector<std::string>& r1, std::vector<std::string>& r2, const std::string& text) -> coop::Async<bool> {
    r1.clear();
    r2.clear();
    coop_ensure(a1.send(str_as_span(text)) == p2p::SendResult::Success);
    coop_ensure(a2.send(str_as_span(text)) == p2p::SendResult::Success);
    coop_ensure(co_await wait_until([&] { return !r1.empty() && !r2.empty(); }, 1000), "data not received");
    coop_ensure(r1[0] == text && r2[0] == text);
    co_return true;
}

// relay1/relay2: use the relay only on that side, otherwise host candidates only
auto run(const bool relay1, const bool relay2, const bool check_disconnect) -> coop::Async<bool> {
    PRINT("==== relay-only: {} {} ====", relay1, relay2);
    const auto params = [](const bool relay, const bool controlling) {
        return ice::Agent::Params{
            .controlling  = controlling,
            .turn_servers = relay ? std::vector{turn} : std::vector<ice::TurnServer>{},
            .relay_only   = relay,
        };
    };
    auto a1 = std::make_unique<ice::Agent>(params(relay1, true));
    auto a2 = std::make_unique<ice::Agent>(params(relay2, false));
    auto r1 = std::vector<std::string>();
    auto r2 = std::vector<std::string>();

    // gathering done must come after the relayed candidate
    auto relay_gathered = false;
    auto gathering_done = false;
    a1->on_candidate    = [&](std::string desc) {
        relay_gathered |= desc.find("typ relay") != desc.npos;
        a2->add_remote_candidate(desc);
    };
    a1->on_gathering_done = [&] { gathering_done = true; };
    a2->on_candidate      = [&](std::string desc) { a1->add_remote_candidate(desc); };
    a1->on_received       = [&r1](BytesSpan data) { r1.emplace_back(span_as_str(data)); };
    a2->on_received       = [&r2](BytesSpan data) { r2.emplace_back(span_as_str(data)); };
    coop_ensure(a1->set_remote_description(a2->get_local_description()));
    coop_ensure(a2->set_remote_description(a1->get_local_description()));
    coop_ensure(co_await a1->gather());
    coop_ensure(co_await a2->gather());

    coop_ensure(co_await wait_until([&] { return gathering_done; }, 5000), "gathering not done");
    coop_ensure(relay_gathered || !relay1, "gathering done before relayed candidate");
    coop_ensure(co_await wait_until([&] { return a1->state == ice::State::Completed && a2->state == ice::State::Completed; }, 10000),
                "timeout a1={} a2={}", ice::state_to_string(a1->state), ice::state_to_string(a2->state));
    coop_ensure(relay_used(*a1) == relay1 && relay_used(*a2) == relay2, "unexpected pair");

    // send indications before the channel is bound, channel data after
    coop_ensure(co_await exchange(*a1, *a2, r1, r2, "hello"));
    coop_ensure(co_await wait_until([&] { return (channel_bound(*a1) || !relay1) && (channel_bound(*a2) || !relay2); }, 5000), "channel not bound");
    coop_ensure(co_await exchange(*a1, *a2, r1, r2, "hello again"));

    if(check_disconnect) {
        // allocations have to be refreshed meanwhile (lifetime is 4s)
        co_await coop::sleep(10s);
        coop_ensure(co_await exchange(*a1, *a2, r1, r2, "still alive"));
        coop_ensure(a1->relays[0]->allocation.tx.state == ice::Transaction::State::Succeeded);

        PRINT("==== note: this step takes a while ====");
        a2.reset();
        coop_ensure(co_await wait_until([&] { return a1->state == ice::State::Failed; }, 45000), "disconnection not detected");
    }
    co_return true;
}

auto bad_credentials() -> coop::Async<bool> {
    PRINT("==== bad credentials ====");
    auto server     = turn;
    server.password = "wrong";
    auto agent      = ice::Agent({.controlling = true, .turn_servers = {server}, .relay_only = true});
    auto candidates = 0;
    auto done       = false;

    agent.on_candidate      = [&candidates](std::string) { candidates += 1; };
    agent.on_gathering_done = [&done] { done = true; };
    coop_ensure(co_await agent.gather());
    coop_ensure(co_await wait_until([&] { return done; }, 5000), "gathering not done");
    coop_ensure(candidates == 0);
    coop_ensure(agent.relays[0]->allocation.tx.state == ice::Transaction::State::Failed);
    co_return true;
}

auto pass = false;

auto test() -> coop::Async<void> {
    coop_ensure(co_await bad_credentials());
    coop_ensure(co_await run(true, true, true));
    coop_ensure(co_await run(true, false, false));
    coop_ensure(co_await run(false, true, false));
    pass = true;
}

auto find_free_port() -> std::optional<uint16_t> {
    const auto fd = socket(AF_INET, SOCK_DGRAM, 0);
    ensure(fd >= 0);
    auto addr            = sockaddr_in{.sin_family = AF_INET};
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    auto       len       = socklen_t(sizeof(addr));
    const auto ok        = bind(fd, (sockaddr*)&addr, len) == 0 && getsockname(fd, (sockaddr*)&addr, &len) == 0;
    close(fd);
    ensure(ok);
    return ntohs(addr.sin_port);
}
} // namespace

auto main(const int argc, const char* const* argv) -> int {
    ensure(argc == 2, "usage: {} /path/to/turnserver", argv[0]);
    const auto port = find_free_port();
    ensure(port);
    turn.port = *port;

    // relay on the address host candidates use, so that packets from a host peer to the relay
    // come from the address the permission was created for (sending to loopback would use 127.0.0.1)
    const auto host_addrs = p2p::ice::enumerate_host_addresses(false);
    ensure(!host_addrs.empty());
    const auto relay_ip = host_addrs[0].host();

    auto dir = std::string("/tmp/turn-test-XXXXXX");
    ensure(mkdtemp(dir.data()) != nullptr);
    const auto args = std::vector<std::string>{
        argv[1],
        "-n",
        "--listening-ip=127.0.0.1",
        std::format("--relay-ip={}", relay_ip),
        std::format("--listening-port={}", *port),
        "--lt-cred-mech",
        "--user=user:pass",
        "--realm=test",
        "--no-tls",
        "--no-tcp",
        "--no-tcp-relay",
        "--allow-loopback-peers",
        "--relay-threads=1",
        // exercise allocation refresh and stale nonce (438) handling
        "--max-allocate-lifetime=4",
        "--stale-nonce=1",
        std::format("--db={}/turndb", dir),
        std::format("--pidfile={}/pid", dir),
        "--log-file=stdout",
    };
    auto argp = std::vector<char*>();
    for(const auto& arg : args) {
        argp.push_back(const_cast<char*>(arg.data()));
    }
    argp.push_back(nullptr);
    // silence coturn unless debugging
    auto actions = posix_spawn_file_actions_t();
    posix_spawn_file_actions_init(&actions);
    if(getenv("TURN_TEST_VERBOSE") == nullptr) {
        posix_spawn_file_actions_addopen(&actions, 1, "/dev/null", O_WRONLY, 0);
        posix_spawn_file_actions_addopen(&actions, 2, "/dev/null", O_WRONLY, 0);
    }
    auto pid = pid_t();
    ensure(posix_spawn(&pid, argv[1], &actions, nullptr, argp.data(), environ) == 0, "failed to spawn turnserver");
    posix_spawn_file_actions_destroy(&actions);

    // allocation retransmissions cover the server startup time
    auto runner = coop::Runner();
    runner.push_task(test());
    runner.run();

    kill(pid, SIGTERM);
    waitpid(pid, nullptr, 0);
    std::filesystem::remove_all(dir);
    if(pass) {
        std::println("pass");
        return 0;
    } else {
        return -1;
    }
}
