#pragma once
#include <optional>
#include <string>
#include <vector>

#include "addr.hpp"

// candidate and session description in libjuice-compatible SDP lines
namespace p2p::ice {
enum class CandidateType {
    Host,
    ServerReflexive,
    PeerReflexive,
    Relayed,
};

struct Candidate {
    CandidateType type;
    std::string   foundation;
    uint32_t      component = 1;
    uint32_t      priority;
    Address       address;
};

// RFC 8445 5.1.2.1, with the local preference derived from address family and index
auto compute_priority(CandidateType type, int family, int index) -> uint32_t;

// "a=candidate:<foundation> <component> UDP <priority> <host> <port> typ <type> ..."
// the "a=" prefix is optional on parse
// returns nullopt on malformed lines
// unsupported (but well-formed) candidates are reported through `ignored`
auto parse_candidate(std::string_view str, bool& ignored) -> std::optional<Candidate>;
auto serialize_candidate(const Candidate& candidate) -> std::string;

struct Description {
    std::string            ufrag;
    std::string            pwd;
    std::vector<Candidate> candidates;
};

auto parse_description(std::string_view sdp) -> std::optional<Description>;
auto serialize_description(const Description& desc) -> std::string;
} // namespace p2p::ice
