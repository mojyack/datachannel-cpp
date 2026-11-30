#include <coop/promise.hpp>
#include <coop/single-event.hpp>

#include "conn.hpp"
#include "ice/log.hpp"
#include "macros/coop-unwrap.hpp"
#include "macros/logger.hpp"
#include "util/cleaner.hpp"

namespace p2p {
struct ConnectContext {
    std::vector<std::string> candidates;
    bool                     gathering_done = false;
    std::optional<bool>      result;
    coop::SingleEvent        event;
};

auto Connection::push_signaling_data(PrependableBuffer buffer) -> coop::Async<bool> {
    coop_unwrap(parsed, net::split_header(buffer.body()));
    const auto [header, _] = parsed;
    if(!co_await parser.callbacks.invoke(header, std::move(buffer)) && header.id != Error::pt) {
        coop_ensure(co_await parser.send_packet(Error{}, header.id));
    }
    co_return true;
}

auto Connection::send_data(const BytesSpan data) -> SendResult {
    return agent ? agent->send(data) : SendResult::UnknownError;
}

auto Connection::close() -> void {
    agent.reset();
}

auto Connection::connect(Params params) -> coop::Async<bool> {
    constexpr auto ignore_gathering_done = true;

    auto context    = ConnectContext();
    connect_context = &context;
    auto cleaner    = Cleaner{[this] { connect_context = nullptr; }};

    agent.reset(new ice::Agent({
        .stun_host    = params.stun_addr,
        .stun_port    = params.stun_port,
        .controlling  = params.controlling,
        .turn_servers = std::move(params.turn_servers),
        .relay_only   = params.relay_only,
        .bind_device  = params.bind_device,
    }));
    agent->on_candidate = [this](std::string desc) {
        if(const auto context = connect_context) {
            context->candidates.push_back(std::move(desc));
            context->event.notify();
        }
    };
    if(!ignore_gathering_done) {
        agent->on_gathering_done = [this] {
            if(const auto context = connect_context) {
                context->gathering_done = true;
                context->event.notify();
            }
        };
    }
    agent->on_state_changed = [this](const ice::State state) {
        if(const auto context = connect_context) {
            if(state == ice::State::Completed || state == ice::State::Failed) {
                context->result = state == ice::State::Completed;
                context->event.notify();
            }
        } else if(state == ice::State::Failed) {
            on_disconnected();
        }
    };
    agent->on_received = [this](const BytesSpan data) {
        on_received(data);
    };

    auto remote_desc                                 = std::string();
    auto session_desc_set                            = coop::SingleEvent();
    parser.callbacks.by_type[SessionDescription::pt] = [this, &remote_desc, &session_desc_set](net::Header header, PrependableBuffer buffer) -> coop::Async<bool> {
        constexpr auto error_value = false;
        co_unwrap_v_mut(request, (serde::load<net::BinaryFormat, SessionDescription>(buffer.body())));
        remote_desc = std::move(request.desc);
        session_desc_set.notify();
        co_ensure_v(co_await parser.send_packet(Success(), header.id));
        parser.callbacks.by_type.erase(SessionDescription::pt); // oneshot
        co_return true;
    };
    parser.callbacks.by_type[Candidate::pt] = [this](net::Header /*header*/, PrependableBuffer buffer) -> coop::Async<bool> {
        constexpr auto error_value = false;
        co_unwrap_v_mut(request, (serde::load<net::BinaryFormat, Candidate>(buffer.body())));
        co_ensure_v(agent && agent->add_remote_candidate(request.desc));
        co_return true;
    };
    auto remote_gathering_done                  = coop::SingleEvent();
    parser.callbacks.by_type[GatheringDone::pt] = [this, &remote_gathering_done](net::Header header, PrependableBuffer /*buffer*/) -> coop::Async<bool> {
        constexpr auto error_value = false;
        remote_gathering_done.notify();
        co_ensure_v(co_await parser.send_packet(Success(), header.id));
        parser.callbacks.by_type.erase(SessionDescription::pt); // oneshot
        co_return true;
    };

    coop_ensure(co_await params.start_backend());

    if(!params.controlling) {
        LOG_DEBUG(logger, "waiting for remote session description");
        co_await session_desc_set;
        LOG_DEBUG(logger, "received remote session description: {}", remote_desc);
        coop_ensure(agent->set_remote_description(remote_desc));
    }

    auto local_desc = agent->get_local_description();
    LOG_DEBUG(logger, "local session description {}", local_desc);
    coop_ensure(co_await parser.receive_response<Success>(SessionDescription{std::move(local_desc)}));

    if(params.controlling) {
        LOG_DEBUG(logger, "waiting for remote session description");
        co_await session_desc_set;
        LOG_DEBUG(logger, "received remote session description: {}", remote_desc);
        coop_ensure(agent->set_remote_description(remote_desc));
    }

    coop_ensure(co_await agent->gather());
    while(true) {
        for(auto& desc : std::exchange(context.candidates, {})) {
            coop_ensure(co_await parser.send_packet(Candidate{std::move(desc)}));
        }
        if(std::exchange(context.gathering_done, false)) {
            coop_ensure(co_await parser.receive_response<Success>(GatheringDone()));
        }
        if(context.result) {
            break;
        }
        co_await context.event;
    }
    coop_ensure(*context.result, "ice failed");

    if(!ignore_gathering_done) {
        co_await remote_gathering_done;
    } else {
        parser.callbacks.by_type.erase(GatheringDone::pt);
    }

    co_return true;
}
} // namespace p2p
