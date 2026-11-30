#include <algorithm>
#include <format>

#include <netinet/in.h>

#include "../macros/logger.hpp"
#include "../util/charconv.hpp"
#include "../util/split.hpp"
#include "log.hpp"
#include "sdp.hpp"

#define CUTIL_MACROS_PRINT_FUNC(...) LOG_ERROR(logger, __VA_ARGS__)
#include "../macros/unwrap.hpp"

namespace p2p::ice {
namespace {
auto iequals(const std::string_view a, const std::string_view b) -> bool {
    return std::ranges::equal(a, b, [](char x, char y) { return std::tolower(x) == std::tolower(y); });
}

auto remove_prefix(std::string_view& str, const std::string_view prefix) -> bool {
    if(!str.starts_with(prefix)) {
        return false;
    }
    str.remove_prefix(prefix.size());
    return true;
}
} // namespace

auto compute_priority(const CandidateType type, const int family, const int index) -> uint32_t {
    auto type_pref = 0u;
    switch(type) {
    case CandidateType::Host:
        type_pref = 126;
        break;
    case CandidateType::PeerReflexive:
        type_pref = 110;
        break;
    case CandidateType::ServerReflexive:
        type_pref = 100;
        break;
    case CandidateType::Relayed:
        type_pref = 0;
        break;
    }
    const auto local_pref = (family == AF_INET6 ? 65535u : 32767u) - std::clamp(index, 0, 32767);
    const auto component  = 1u;
    return (type_pref << 24) | (local_pref << 8) | (256 - component);
}

auto parse_candidate(std::string_view str, bool& ignored) -> std::optional<Candidate> {
    ignored = false;
    remove_prefix(str, "a=");
    ensure(remove_prefix(str, "candidate:"), "not a candidate line");
    const auto elms = split(str, " ");
    // foundation component transport priority host port "typ" type [extensions...]
    ensure(elms.size() >= 8 && elms[6] == "typ", "malformed candidate: {}", str);

    auto ret       = Candidate();
    ret.foundation = std::string(elms[0]);
    unwrap(component, from_chars<uint32_t>(elms[1]), "invalid component: {}", str);
    ret.component = component;
    unwrap(priority, from_chars<uint32_t>(elms[3]), "invalid priority: {}", str);
    ret.priority = priority;
    unwrap(port, from_chars<uint16_t>(elms[5]), "invalid port: {}", str);
    if(elms[7] == "host") {
        ret.type = CandidateType::Host;
    } else if(elms[7] == "srflx") {
        ret.type = CandidateType::ServerReflexive;
    } else if(elms[7] == "prflx") {
        ret.type = CandidateType::PeerReflexive;
    } else if(elms[7] == "relay") {
        ret.type = CandidateType::Relayed;
    } else {
        ignored = true;
        return std::nullopt;
    }
    if(!iequals(elms[2], "UDP") || component != 1) {
        ignored = true;
        return std::nullopt;
    }
    const auto addr = Address::from_string(elms[4], port);
    if(!addr) {
        // hostnames such as mDNS names are not supported
        ignored = true;
        return std::nullopt;
    }
    ret.address = *addr;
    return ret;
}

auto serialize_candidate(const Candidate& candidate) -> std::string {
    auto type   = "";
    auto suffix = "";
    switch(candidate.type) {
    case CandidateType::Host:
        type = "host";
        break;
    case CandidateType::ServerReflexive:
        type   = "srflx";
        suffix = " raddr 0.0.0.0 rport 0"; // same as libjuice, for compatibility with firefox
        break;
    case CandidateType::PeerReflexive:
        type = "prflx";
        break;
    case CandidateType::Relayed:
        type   = "relay";
        suffix = " raddr 0.0.0.0 rport 0";
        break;
    }
    return std::format("a=candidate:{} {} UDP {} {} {} typ {}{}",
                       candidate.foundation, candidate.component, candidate.priority,
                       candidate.address.host(), candidate.address.port(), type, suffix);
}

auto parse_description(const std::string_view sdp) -> std::optional<Description> {
    auto ret = Description();
    for(auto line : split(sdp, "\n")) {
        if(line.ends_with('\r')) {
            line.remove_suffix(1);
        }
        if(remove_prefix(line, "a=ice-ufrag:")) {
            ret.ufrag = line;
        } else if(remove_prefix(line, "a=ice-pwd:")) {
            ret.pwd = line;
        } else if(line.starts_with("a=candidate:")) {
            auto ignored = false;
            if(auto candidate = parse_candidate(line, ignored)) {
                ret.candidates.push_back(std::move(*candidate));
            } else {
                ensure(ignored);
            }
        }
    }
    ensure(!ret.ufrag.empty(), "missing ice-ufrag");
    ensure(!ret.pwd.empty(), "missing ice-pwd");
    return ret;
}

auto serialize_description(const Description& desc) -> std::string {
    auto ret = std::format("a=ice-ufrag:{}\r\na=ice-pwd:{}\r\n", desc.ufrag, desc.pwd);
    for(const auto& candidate : desc.candidates) {
        ret += serialize_candidate(candidate);
        ret += "\r\n";
    }
    ret += "a=ice-options:ice2,trickle\r\n";
    return ret;
}
} // namespace p2p::ice
