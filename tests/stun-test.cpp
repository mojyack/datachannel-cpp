// STUN codec test with RFC 5769 test vectors
#include "macros/unwrap.hpp"
#include "p2p/ice/stun.hpp"

namespace {
namespace stun = p2p::ice::stun;

template <class... T>
auto bytes(T... v) -> BytesVec {
    return {std::byte(v)...};
}

// RFC 5769 2.1
const auto sample_request = bytes(
    0x00, 0x01, 0x00, 0x58, 0x21, 0x12, 0xa4, 0x42, 0xb7, 0xe7, 0xa7, 0x01, 0xbc, 0x34, 0xd6, 0x86, 0xfa, 0x87, 0xdf, 0xae,
    0x80, 0x22, 0x00, 0x10, 0x53, 0x54, 0x55, 0x4e, 0x20, 0x74, 0x65, 0x73, 0x74, 0x20, 0x63, 0x6c, 0x69, 0x65, 0x6e, 0x74,
    0x00, 0x24, 0x00, 0x04, 0x6e, 0x00, 0x01, 0xff,
    0x80, 0x29, 0x00, 0x08, 0x93, 0x2f, 0xf9, 0xb1, 0x51, 0x26, 0x3b, 0x36,
    0x00, 0x06, 0x00, 0x09, 0x65, 0x76, 0x74, 0x6a, 0x3a, 0x68, 0x36, 0x76, 0x59, 0x20, 0x20, 0x20,
    0x00, 0x08, 0x00, 0x14, 0x9a, 0xea, 0xa7, 0x0c, 0xbf, 0xd8, 0xcb, 0x56, 0x78, 0x1e, 0xf2, 0xb5, 0xb2, 0xd3, 0xf2, 0x49, 0xc1, 0xb5, 0x71, 0xa2,
    0x80, 0x28, 0x00, 0x04, 0xe5, 0x7a, 0x3b, 0xcf);

// RFC 5769 2.2
const auto sample_ipv4_response = bytes(
    0x01, 0x01, 0x00, 0x3c, 0x21, 0x12, 0xa4, 0x42, 0xb7, 0xe7, 0xa7, 0x01, 0xbc, 0x34, 0xd6, 0x86, 0xfa, 0x87, 0xdf, 0xae,
    0x80, 0x22, 0x00, 0x0b, 0x74, 0x65, 0x73, 0x74, 0x20, 0x76, 0x65, 0x63, 0x74, 0x6f, 0x72, 0x20,
    0x00, 0x20, 0x00, 0x08, 0x00, 0x01, 0xa1, 0x47, 0xe1, 0x12, 0xa6, 0x43,
    0x00, 0x08, 0x00, 0x14, 0x2b, 0x91, 0xf5, 0x99, 0xfd, 0x9e, 0x90, 0xc3, 0x8c, 0x74, 0x89, 0xf9, 0x2a, 0xf9, 0xba, 0x53, 0xf0, 0x6b, 0xe7, 0xd7,
    0x80, 0x28, 0x00, 0x04, 0xc0, 0x7d, 0x4c, 0x96);

// RFC 5769 2.3
const auto sample_ipv6_response = bytes(
    0x01, 0x01, 0x00, 0x48, 0x21, 0x12, 0xa4, 0x42, 0xb7, 0xe7, 0xa7, 0x01, 0xbc, 0x34, 0xd6, 0x86, 0xfa, 0x87, 0xdf, 0xae,
    0x80, 0x22, 0x00, 0x0b, 0x74, 0x65, 0x73, 0x74, 0x20, 0x76, 0x65, 0x63, 0x74, 0x6f, 0x72, 0x20,
    0x00, 0x20, 0x00, 0x14, 0x00, 0x02, 0xa1, 0x47, 0x01, 0x13, 0xa9, 0xfa, 0xa5, 0xd3, 0xf1, 0x79, 0xbc, 0x25, 0xf4, 0xb5, 0xbe, 0xd2, 0xb9, 0xd9,
    0x00, 0x08, 0x00, 0x14, 0xa3, 0x82, 0x95, 0x4e, 0x4b, 0xe6, 0x7b, 0xf1, 0x17, 0x84, 0xc9, 0x7c, 0x82, 0x92, 0xc2, 0x75, 0xbf, 0xe3, 0xed, 0x41,
    0x80, 0x28, 0x00, 0x04, 0xc8, 0xfb, 0x0b, 0x4c);

const auto password = std::string_view("VOkJxbRl1RmTxUk/WvJxBt");

// TURN Allocate request with long-term credentials (user / example.org / pass),
// built independently with python hashlib/hmac/zlib since no rfc provides an MD5-based vector
const auto sample_allocate = bytes(0x00, 0x03, 0x00, 0x60, 0x21, 0x12, 0xa4, 0x42, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x00, 0x06, 0x00, 0x04, 0x75, 0x73, 0x65, 0x72, 0x00, 0x14, 0x00, 0x0b, 0x65, 0x78, 0x61, 0x6d, 0x70, 0x6c, 0x65, 0x2e, 0x6f, 0x72, 0x67, 0x00, 0x00, 0x15, 0x00, 0x1c, 0x66, 0x2f, 0x2f, 0x34, 0x39, 0x39, 0x6b, 0x39, 0x35, 0x34, 0x64, 0x36, 0x4f, 0x4c, 0x33, 0x34, 0x6f, 0x4c, 0x39, 0x46, 0x53, 0x54, 0x76, 0x79, 0x36, 0x34, 0x73, 0x41, 0x00, 0x19, 0x00, 0x04, 0x11, 0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x14, 0x87, 0x5a, 0x79, 0xd1, 0x78, 0xe4, 0xc0, 0x00, 0xea, 0xe4, 0x6a, 0xc8, 0x1e, 0x59, 0x13, 0x68, 0x14, 0x90, 0xe4, 0x88, 0x80, 0x28, 0x00, 0x04, 0x2a, 0x56, 0x64, 0x75);

auto test_request() -> bool {
    ensure(stun::is_stun(sample_request));
    unwrap(msg, stun::parse(sample_request));
    ensure(msg.cls == stun::Class::Request);
    ensure(msg.method == stun::method_binding);
    ensure(msg.username == "evtj:h6vY");
    ensure(msg.priority == 0x6e0001ff);
    ensure(msg.ice_controlled == 0x932ff9b151263b36);
    ensure(!msg.ice_controlling);
    ensure(msg.unknown_required.empty());
    ensure(stun::check_integrity(sample_request, msg, password));
    ensure(!stun::check_integrity(sample_request, msg, "wrong password"));
    return true;
}

auto test_response(const BytesSpan data, const std::string_view host) -> bool {
    unwrap(msg, stun::parse(data));
    ensure(msg.cls == stun::Class::Success);
    unwrap(addr, msg.mapped_address);
    ensure(addr == *p2p::ice::Address::from_string(host, 32853), "{}", addr.to_string());
    ensure(stun::check_integrity(data, msg, password));
    return true;
}

auto test_corruption() -> bool {
    // flipping a bit breaks the fingerprint
    auto broken = sample_request;
    broken[30] ^= std::byte(1);
    ensure(!stun::parse(broken));
    // unknown comprehension-required attribute is reported
    auto msg = stun::Message{.cls = stun::Class::Request};
    unwrap(data, stun::serialize(msg, ""));
    auto with_unknown = BytesVec(data.begin(), data.end() - 8); // strip fingerprint
    with_unknown.insert(with_unknown.end(), {std::byte(0x7f), std::byte(0xff), std::byte(0), std::byte(0)});
    with_unknown[3] = std::byte(4);
    unwrap(parsed, stun::parse(with_unknown));
    ensure(parsed.unknown_required == std::vector<uint16_t>{0x7fff});
    return true;
}

auto test_roundtrip() -> bool {
    for(const auto host : {"192.0.2.1", "2001:db8::1"}) {
        const auto msg = stun::Message{
            .cls             = stun::Class::Success,
            .txid            = {std::byte(1), std::byte(2), std::byte(3)},
            .mapped_address  = p2p::ice::Address::from_string(host, 4321),
            .username        = "abc:defgh",
            .error_code      = stun::ErrorCode{487, "Role Conflict"},
            .priority        = 1234,
            .ice_controlling = 0x0123456789abcdef,
            .use_candidate   = true,
        };
        unwrap(data, stun::serialize(msg, password));
        unwrap(parsed, stun::parse(data));
        ensure(parsed.cls == msg.cls);
        ensure(parsed.txid == msg.txid);
        ensure(parsed.mapped_address == msg.mapped_address);
        ensure(parsed.username == msg.username);
        ensure(parsed.error_code->code == 487 && parsed.error_code->reason == "Role Conflict");
        ensure(parsed.priority == msg.priority);
        ensure(parsed.ice_controlling == msg.ice_controlling);
        ensure(parsed.use_candidate);
        ensure(stun::check_integrity(data, parsed, password));
    }
    return true;
}
auto test_long_term() -> bool {
    unwrap(key, stun::long_term_key("user", "example.org", "pass"));
    ensure(key == std::string_view("\xab\xca\x35\x35\x6f\x4b\x00\xfb\xc3\x3e\x2d\x8c\x2c\x43\xb9\xd6", 16));
    unwrap(msg, stun::parse(sample_allocate));
    ensure(msg.cls == stun::Class::Request);
    ensure(msg.method == stun::method_allocate);
    ensure(msg.username == "user");
    ensure(msg.realm == "example.org");
    ensure(msg.nonce == "f//499k954d6OL34oL9FSTvy64sA");
    ensure(msg.requested_transport == 17);
    ensure(msg.unknown_required.empty());
    ensure(stun::check_integrity(sample_allocate, msg, key));
    ensure(!stun::check_integrity(sample_allocate, msg, "pass"));
    // serializer produces the same bytes
    unwrap(data, stun::serialize(msg, key));
    ensure(data == sample_allocate);
    return true;
}

auto test_turn_roundtrip() -> bool {
    const auto payload = bytes(1, 2, 3, 4, 5);
    const auto msg     = stun::Message{
        .cls             = stun::Class::Indication,
        .method          = stun::method_send,
        .txid            = {std::byte(9)},
        .lifetime        = 600,
        .relayed_address = p2p::ice::Address::from_string("198.51.100.1", 50000),
        .peer_address    = p2p::ice::Address::from_string("2001:db8::2", 60000),
        .data            = payload,
        .channel_number  = 0x4001,
    };
    unwrap(data, stun::serialize(msg, ""));
    unwrap(parsed, stun::parse(data));
    ensure(parsed.cls == msg.cls && parsed.method == msg.method);
    ensure(parsed.lifetime == 600);
    ensure(parsed.relayed_address == msg.relayed_address);
    ensure(parsed.peer_address == msg.peer_address);
    ensure(parsed.data == payload);
    ensure(parsed.channel_number == 0x4001);
    ensure(parsed.unknown_required.empty());
    return true;
}

auto test_channel_data() -> bool {
    const auto payload = bytes(1, 2, 3, 4, 5);
    auto       data    = stun::encode_channel_data(0x4abc, payload);
    ensure(data == bytes(0x4a, 0xbc, 0x00, 0x05, 1, 2, 3, 4, 5));
    ensure(!stun::is_stun(data));
    data.resize(12); // padding
    unwrap(parsed, stun::parse_channel_data(data));
    ensure(parsed.channel == 0x4abc);
    ensure(std::ranges::equal(parsed.data, payload));
    ensure(!stun::parse_channel_data(bytes(0x4a, 0xbc, 0x00, 0x05, 1, 2, 3, 4)), "truncated");
    ensure(!stun::parse_channel_data(bytes(0x50, 0x00, 0x00, 0x00)), "out of range");
    return true;
}
} // namespace

auto main() -> int {
    ensure(test_request(), "request");
    ensure(test_response(sample_ipv4_response, "192.0.2.1"), "ipv4 response");
    ensure(test_response(sample_ipv6_response, "2001:db8:1234:5678:11:2233:4455:6677"), "ipv6 response");
    ensure(test_corruption(), "corruption");
    ensure(test_roundtrip(), "roundtrip");
    ensure(test_long_term(), "long-term credentials");
    ensure(test_turn_roundtrip(), "turn roundtrip");
    ensure(test_channel_data(), "channel data");
    std::println("pass");
    return 0;
}
