// candidate and description parse/serialize test
#include <netinet/in.h>

#include "macros/unwrap.hpp"
#include "p2p/ice/sdp.hpp"

namespace {
namespace ice = p2p::ice;

auto test_candidate_roundtrip() -> bool {
    const auto lines = {
        "a=candidate:1 1 UDP 2122317823 192.168.1.2 51234 typ host",
        "a=candidate:2 1 UDP 1686052607 203.0.113.5 40000 typ srflx raddr 0.0.0.0 rport 0",
        "a=candidate:3 1 UDP 2122317567 2001:db8::5 51234 typ host",
    };
    for(const auto line : lines) {
        auto ignored = false;
        unwrap(candidate, ice::parse_candidate(line, ignored), "{}", line);
        ensure(ice::serialize_candidate(candidate) == line, "{} != {}", ice::serialize_candidate(candidate), line);
    }
    return true;
}

auto test_candidate_fields() -> bool {
    auto ignored = false;
    // without "a=" prefix, lowercase transport, trailing extensions
    unwrap(c, ice::parse_candidate("candidate:7 1 udp 100 10.0.0.1 1234 typ srflx raddr 10.0.0.2 rport 5", ignored));
    ensure(c.foundation == "7");
    ensure(c.priority == 100);
    ensure(c.type == ice::CandidateType::ServerReflexive);
    ensure(c.address == *ice::Address::from_string("10.0.0.1", 1234));

    // unsupported candidates are ignored, not errors
    ensure(!ice::parse_candidate("a=candidate:1 1 TCP 100 10.0.0.1 1234 typ host tcptype active", ignored) && ignored);
    ensure(!ice::parse_candidate("a=candidate:1 1 UDP 100 abcd.local 1234 typ host", ignored) && ignored);
    ensure(!ice::parse_candidate("a=candidate:1 2 UDP 100 10.0.0.1 1234 typ host", ignored) && ignored);

    // malformed candidates are errors
    ensure(!ice::parse_candidate("a=candidate:1 1 UDP 100 10.0.0.1", ignored) && !ignored);
    ensure(!ice::parse_candidate("a=candidate:1 1 UDP x 10.0.0.1 1234 typ host", ignored) && !ignored);
    ensure(!ice::parse_candidate("a=foo", ignored) && !ignored);
    return true;
}

auto test_description_roundtrip() -> bool {
    const auto desc = ice::Description{
        .ufrag      = "abcd",
        .pwd        = "0123456789abcdefghijkl",
        .candidates = {{
            .type       = ice::CandidateType::Host,
            .foundation = "1",
            .priority   = ice::compute_priority(ice::CandidateType::Host, AF_INET, 0),
            .address    = *ice::Address::from_string("192.168.1.2", 5000),
        }},
    };
    const auto str = ice::serialize_description(desc);
    unwrap(parsed, ice::parse_description(str));
    ensure(parsed.ufrag == desc.ufrag);
    ensure(parsed.pwd == desc.pwd);
    ensure(parsed.candidates.size() == 1);
    ensure(ice::serialize_candidate(parsed.candidates[0]) == ice::serialize_candidate(desc.candidates[0]));

    // libjuice style description without candidates
    unwrap(juice, ice::parse_description("a=ice-ufrag:WXyz\r\na=ice-pwd:pqrstuvwxyz0123456789A\r\na=ice-options:ice2,trickle\r\n"));
    ensure(juice.ufrag == "WXyz" && juice.pwd == "pqrstuvwxyz0123456789A" && juice.candidates.empty());

    ensure(!ice::parse_description("a=ice-ufrag:abcd\r\n"), "missing pwd must fail");
    return true;
}

auto test_priority() -> bool {
    // libjuice: host/ipv4/index0/component1
    ensure(ice::compute_priority(ice::CandidateType::Host, AF_INET, 0) == ((126u << 24) | (32767u << 8) | 255));
    ensure(ice::compute_priority(ice::CandidateType::Host, AF_INET6, 0) > ice::compute_priority(ice::CandidateType::Host, AF_INET, 0));
    ensure(ice::compute_priority(ice::CandidateType::ServerReflexive, AF_INET6, 0) < ice::compute_priority(ice::CandidateType::Host, AF_INET, 0));
    return true;
}
} // namespace

auto main() -> int {
    ensure(test_candidate_roundtrip(), "candidate roundtrip");
    ensure(test_candidate_fields(), "candidate fields");
    ensure(test_description_roundtrip(), "description roundtrip");
    ensure(test_priority(), "priority");
    std::println("pass");
    return 0;
}
