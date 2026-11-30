#pragma once
#include <optional>
#include <string>
#include <vector>

#include "../util/bytes.hpp"
#include "addr.hpp"

// STUN message codec (RFC 8489 subset, with ICE attributes from RFC 8445)
namespace p2p::ice::stun {
enum class Class : uint16_t {
    Request    = 0b00,
    Indication = 0b01,
    Success    = 0b10,
    Error      = 0b11,
};

constexpr auto method_binding           = uint16_t(0x001);
constexpr auto method_allocate          = uint16_t(0x003); // RFC 8656 TURN methods
constexpr auto method_refresh           = uint16_t(0x004);
constexpr auto method_send              = uint16_t(0x006);
constexpr auto method_data              = uint16_t(0x007);
constexpr auto method_create_permission = uint16_t(0x008);
constexpr auto method_channel_bind      = uint16_t(0x009);
constexpr auto magic_cookie             = uint32_t(0x2112A442);
constexpr auto header_size              = 20uz;

namespace attr {
constexpr auto mapped_address      = uint16_t(0x0001);
constexpr auto username            = uint16_t(0x0006);
constexpr auto message_integrity   = uint16_t(0x0008);
constexpr auto error_code          = uint16_t(0x0009);
constexpr auto unknown_attributes  = uint16_t(0x000A);
constexpr auto channel_number      = uint16_t(0x000C);
constexpr auto lifetime            = uint16_t(0x000D);
constexpr auto xor_peer_address    = uint16_t(0x0012);
constexpr auto data                = uint16_t(0x0013);
constexpr auto realm               = uint16_t(0x0014);
constexpr auto nonce               = uint16_t(0x0015);
constexpr auto xor_relayed_address = uint16_t(0x0016);
constexpr auto requested_transport = uint16_t(0x0019);
constexpr auto xor_mapped_address  = uint16_t(0x0020);
constexpr auto priority            = uint16_t(0x0024);
constexpr auto use_candidate       = uint16_t(0x0025);
constexpr auto software            = uint16_t(0x8022);
constexpr auto fingerprint         = uint16_t(0x8028);
constexpr auto ice_controlled      = uint16_t(0x8029);
constexpr auto ice_controlling     = uint16_t(0x802A);
} // namespace attr

using TransactionID = BytesArray<12>;

struct ErrorCode {
    uint16_t    code;
    std::string reason;
};

struct Message {
    Class         cls;
    uint16_t      method = method_binding;
    TransactionID txid   = {};

    std::optional<Address>     mapped_address; // XOR-MAPPED-ADDRESS, or MAPPED-ADDRESS as fallback
    std::optional<std::string> username;
    std::optional<ErrorCode>   error_code;
    std::vector<uint16_t>      unknown_attributes; // UNKNOWN-ATTRIBUTES contents
    std::optional<uint32_t>    priority;
    std::optional<uint64_t>    ice_controlling;
    std::optional<uint64_t>    ice_controlled;
    bool                       use_candidate = false;
    // TURN
    std::optional<std::string> realm;
    std::optional<std::string> nonce;
    std::optional<uint32_t>    lifetime;
    std::optional<Address>     relayed_address; // XOR-RELAYED-ADDRESS
    std::optional<Address>     peer_address;    // XOR-PEER-ADDRESS, only one is supported
    std::optional<BytesVec>    data;
    std::optional<uint16_t>    channel_number;
    std::optional<uint8_t>     requested_transport; // protocol number, 17 for udp

    // filled by parse()
    // offset of MESSAGE-INTEGRITY attribute header, if present
    std::optional<size_t> integrity_offset;
    // unknown comprehension-required attributes found in the message
    std::vector<uint16_t> unknown_required;
};

// quick check for demultiplexing
auto is_stun(BytesSpan data) -> bool;
// parses structure and verifies FINGERPRINT if present
auto parse(BytesSpan data) -> std::optional<Message>;
// long-term credential key, MD5(username ":" realm ":" password), as raw bytes
auto long_term_key(std::string_view username, std::string_view realm, std::string_view password) -> std::optional<std::string>;
// verifies MESSAGE-INTEGRITY
// key is the password for short-term credentials, or long_term_key() for long-term ones
auto check_integrity(BytesSpan data, const Message& message, std::string_view key) -> bool;
// adds MESSAGE-INTEGRITY if key is not empty, and FINGERPRINT always
auto serialize(const Message& message, std::string_view key) -> std::optional<BytesVec>;

// TURN ChannelData message (RFC 8656 12.4)
constexpr auto min_channel_number = uint16_t(0x4000);
constexpr auto max_channel_number = uint16_t(0x4FFF);

struct ChannelData {
    uint16_t  channel;
    BytesSpan data;
};

auto encode_channel_data(uint16_t channel, BytesSpan data) -> BytesVec;
// trailing padding is allowed
auto parse_channel_data(BytesSpan data) -> std::optional<ChannelData>;
} // namespace p2p::ice::stun
