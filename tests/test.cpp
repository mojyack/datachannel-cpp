#include <coop/single-event.hpp>
#include <coop/task-handle.hpp>
#include <coop/timer.hpp>

#include "macros/coop-assert.hpp"
#include "p2p/conn.hpp"
#include "p2p/net/mock-c2c/client.hpp"
#include "util/span.hpp"

namespace {
auto runner = coop::Runner();

struct Peer {
    p2p::Connection       conn;
    net::mock::MockClient backend;
};

auto pass = false;

// stun_addr == nullptr: host candidates only, works offline
auto test(const char* const stun_addr) -> coop::Async<void> {
    auto p1 = Peer();
    auto p2 = Peer();

    p1.conn.parser.send_data = [&p1](PrependableBuffer buffer) {
        return p1.backend.send(std::move(buffer));
    };
    p1.backend.on_received = [&p1](PrependableBuffer buffer) -> coop::Async<void> {
        co_await p1.conn.push_signaling_data(std::move(buffer));
    };
    p2.conn.parser.send_data = [&p2](PrependableBuffer buffer) {
        return p2.backend.send(std::move(buffer));
    };
    p2.backend.on_received = [&p2](PrependableBuffer buffer) -> coop::Async<void> {
        co_await p2.conn.push_signaling_data(std::move(buffer));
    };

    auto p1_task    = coop::TaskHandle();
    auto p1_started = coop::SingleEvent();
    runner.push_task(
        p1.conn.connect({
            .start_backend = [&p1, &p1_started] -> coop::Async<bool> {
                p1_started.notify();
                return p1.backend.connect();
            },
            .stun_addr   = stun_addr,
            .stun_port   = 19302,
            .controlling = false,
        }),
        &p1_task);
    co_await p1_started;
    coop_ensure(co_await p2.conn.connect({
        .start_backend = [&p1, &p2] -> coop::Async<bool> { return p2.backend.connect(p1.backend); },
        .stun_addr     = stun_addr,
        .stun_port     = 19302,
        .controlling   = true,
    }));
    co_await p1_task.join();

    auto event          = coop::SingleEvent();
    p1.conn.on_received = [&event](BytesSpan data) -> void {
        PRINT("p1 received data: {}", span_as_str(data));
        event.notify();
    };
    p2.conn.on_received = [&event](BytesSpan data) -> void {
        PRINT("p2 received data: {}", span_as_str(data));
        event.notify();
    };
    coop_ensure(p1.conn.send_data(str_as_span("hello p2")) == p2p::SendResult::Success);
    co_await event;
    coop_ensure(p2.conn.send_data(str_as_span("hello p1")) == p2p::SendResult::Success);
    co_await event;
    p1.conn.on_disconnected = [&event]() -> void {
        PRINT("p1 disconnected");
        event.notify();
    };
    // simulate disconnection
    coop_ensure(co_await p2.backend.finish());
    p2.conn.close();
    PRINT("==== note: this step takes a while ====");
    co_await event;

    pass = true;
}
} // namespace

auto main(const int argc, const char* const* const argv) -> int {
    const auto host_only = argc >= 2 && std::string_view(argv[1]) == "--host-only";
    runner.push_task(test(host_only ? nullptr : "stun.l.google.com"));
    runner.run();
    if(pass) {
        std::println("pass");
        return 0;
    } else {
        return -1;
    }
}
