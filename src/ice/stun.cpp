#include <cstring>
#include <format>

#include <netinet/in.h>

#include "../crypto/hmac.hpp"
#include "../crypto/sha.hpp"
#include "../macros/logger.hpp"
#include "log.hpp"
#include "stun.hpp"

#define CUTIL_MACROS_PRINT_FUNC(...) LOG_ERROR(logger, __VA_ARGS__)
#include "../macros/unwrap.hpp"

namespace p2p::ice::stun {
namespace {
constexpr auto fingerprint_xor = uint32_t(0x5354554E);
constexpr auto integrity_size  = 20uz;

constexpr auto crc32_table = [] {
    auto table = std::array<uint32_t, 256>();
    for(auto i = 0u; i < 256; i += 1) {
        auto c = i;
        for(auto j = 0; j < 8; j += 1) {
            c = (c & 1) ? 0xEDB88320 ^ (c >> 1) : c >> 1;
        }
        table[i] = c;
    }
    return table;
}();

auto crc32(const BytesSpan data) -> uint32_t {
    auto c = 0xFFFFFFFFu;
    for(const auto b : data) {
        c = crc32_table[(c ^ uint8_t(b)) & 0xFF] ^ (c >> 8);
    }
    return c ^ 0xFFFFFFFF;
}

auto read16(const std::byte* const p) -> uint16_t {
    return uint16_t(uint8_t(p[0])) << 8 | uint8_t(p[1]);
}

auto read32(const std::byte* const p) -> uint32_t {
    return uint32_t(read16(p)) << 16 | read16(p + 2);
}

auto read64(const std::byte* const p) -> uint64_t {
    return uint64_t(read32(p)) << 32 | read32(p + 4);
}

auto write16(std::byte* const p, const uint16_t v) -> void {
    p[0] = std::byte(v >> 8);
    p[1] = std::byte(v);
}

auto write32(std::byte* const p, const uint32_t v) -> void {
    write16(p, v >> 16);
    write16(p + 2, v);
}

auto padded(const size_t len) -> size_t {
    return (len + 3) & ~3uz;
}

auto encode_type(const Class cls, const uint16_t method) -> uint16_t {
    const auto c = uint16_t(cls);
    return ((method & 0x0F80) << 2) | ((method & 0x0070) << 1) | (method & 0x000F) | ((c & 0b10) << 7) | ((c & 0b01) << 4);
}

auto decode_type(const uint16_t type, Class& cls, uint16_t& method) -> void {
    cls    = Class(((type >> 7) & 0b10) | ((type >> 4) & 0b01));
    method = ((type >> 2) & 0x0F80) | ((type >> 1) & 0x0070) | (type & 0x000F);
}

// xor_key: magic cookie + transaction id
auto parse_address(const BytesSpan value, const std::byte* const xor_key) -> std::optional<Address> {
    ensure(value.size() >= 4);
    const auto family = uint8_t(value[1]);
    auto       raw    = std::array<std::byte, 18>(); // port + address
    const auto len    = family == 0x01 ? 4uz : family == 0x02 ? 16uz
                                                              : 0uz;
    ensure(len != 0, "unknown address family {}", family);
    ensure(value.size() >= 4 + len);
    std::memcpy(raw.data(), value.data() + 2, 2 + len);
    if(xor_key != nullptr) {
        for(auto i = 0uz; i < 2 + len; i += 1) {
            raw[i] ^= xor_key[i < 2 ? i : i - 2];
        }
    }
    auto ret = Address();
    if(family == 0x01) {
        auto& in      = *std::bit_cast<sockaddr_in*>(&ret.storage);
        in.sin_family = AF_INET;
        std::memcpy(&in.sin_addr, raw.data() + 2, 4);
    } else {
        auto& in6       = *std::bit_cast<sockaddr_in6*>(&ret.storage);
        in6.sin6_family = AF_INET6;
        std::memcpy(&in6.sin6_addr, raw.data() + 2, 16);
    }
    ret.set_port(read16(raw.data()));
    return ret;
}

auto to_string(const BytesSpan value) -> std::string {
    return std::string(std::bit_cast<const char*>(value.data()), value.size());
}

auto is_known_attribute(const uint16_t type) -> bool {
    switch(type) {
    case attr::mapped_address:
    case attr::username:
    case attr::message_integrity:
    case attr::error_code:
    case attr::unknown_attributes:
    case attr::xor_mapped_address:
    case attr::priority:
    case attr::use_candidate:
    case attr::channel_number:
    case attr::lifetime:
    case attr::xor_peer_address:
    case attr::data:
    case attr::realm:
    case attr::nonce:
    case attr::xor_relayed_address:
    case attr::requested_transport:
        return true;
    default:
        return false;
    }
}

struct Writer {
    BytesVec buf;

    auto append_attr(const uint16_t type, const BytesSpan value) -> void {
        const auto pos = buf.size();
        buf.resize(pos + 4 + padded(value.size()));
        write16(buf.data() + pos, type);
        write16(buf.data() + pos + 2, value.size());
        std::memcpy(buf.data() + pos + 4, value.data(), value.size());
    }

    auto append_u32(const uint16_t type, const uint32_t v) -> void {
        auto value = std::array<std::byte, 4>();
        write32(value.data(), v);
        append_attr(type, value);
    }

    auto append_u64(const uint16_t type, const uint64_t v) -> void {
        auto value = std::array<std::byte, 8>();
        write32(value.data(), v >> 32);
        write32(value.data() + 4, v);
        append_attr(type, value);
    }

    auto append_str(const uint16_t type, const std::string_view str) -> void {
        append_attr(type, {std::bit_cast<const std::byte*>(str.data()), str.size()});
    }

    auto append_xor_address(const uint16_t type, const Address& addr) -> void {
        const auto v4    = addr.family() == AF_INET;
        const auto len   = v4 ? 4uz : 16uz;
        auto       value = BytesVec(4 + len);
        value[1]         = std::byte(v4 ? 0x01 : 0x02);
        write16(value.data() + 2, addr.port());
        if(v4) {
            std::memcpy(value.data() + 4, &std::bit_cast<const sockaddr_in*>(&addr.storage)->sin_addr, 4);
        } else {
            std::memcpy(value.data() + 4, &std::bit_cast<const sockaddr_in6*>(&addr.storage)->sin6_addr, 16);
        }
        const auto xor_key = buf.data() + 4; // cookie + txid
        for(auto i = 0uz; i < 2 + len; i += 1) {
            value[2 + i] ^= xor_key[i < 2 ? i : i - 2];
        }
        append_attr(type, value);
    }

    // update the length field as if the message ended `extra` bytes after the current end
    auto set_length(const size_t extra) -> void {
        write16(buf.data() + 2, buf.size() - header_size + extra);
    }
};
} // namespace

auto is_stun(const BytesSpan data) -> bool {
    return data.size() >= header_size &&
           (uint8_t(data[0]) & 0xC0) == 0 &&
           read32(data.data() + 4) == magic_cookie &&
           read16(data.data() + 2) % 4 == 0 &&
           header_size + read16(data.data() + 2) == data.size();
}

auto parse(const BytesSpan data) -> std::optional<Message> {
    ensure(is_stun(data), "not a stun message");

    auto ret = Message();
    decode_type(read16(data.data()), ret.cls, ret.method);
    std::memcpy(ret.txid.data(), data.data() + 8, ret.txid.size());

    const auto xor_key = data.data() + 4; // cookie + txid
    for(auto pos = header_size; pos < data.size();) {
        ensure(pos + 4 <= data.size(), "truncated attribute header");
        const auto type = read16(data.data() + pos);
        const auto len  = read16(data.data() + pos + 2);
        ensure(pos + 4 + len <= data.size(), "truncated attribute value");
        const auto value = data.subspan(pos + 4, len);

        if(type == attr::fingerprint) {
            ensure(len == 4, "invalid fingerprint length");
            ensure(pos + 8 == data.size(), "fingerprint is not the last attribute");
            // length field already covers fingerprint, since it is the last attribute
            ensure(read32(value.data()) == (crc32(data.subspan(0, pos)) ^ fingerprint_xor), "fingerprint mismatch");
            break;
        }
        if(ret.integrity_offset) {
            // attributes after MESSAGE-INTEGRITY other than FINGERPRINT must be ignored
            pos += 4 + padded(len);
            continue;
        }

        switch(type) {
        case attr::xor_mapped_address: {
            unwrap(addr, parse_address(value, xor_key));
            ret.mapped_address = addr;
        } break;
        case attr::mapped_address:
            if(!ret.mapped_address) {
                unwrap(addr, parse_address(value, nullptr));
                ret.mapped_address = addr;
            }
            break;
        case attr::username:
            ret.username = to_string(value);
            break;
        case attr::realm:
            ret.realm = to_string(value);
            break;
        case attr::nonce:
            ret.nonce = to_string(value);
            break;
        case attr::lifetime:
            ensure(len == 4, "invalid lifetime length");
            ret.lifetime = read32(value.data());
            break;
        case attr::xor_relayed_address: {
            unwrap(addr, parse_address(value, xor_key));
            ret.relayed_address = addr;
        } break;
        case attr::xor_peer_address: {
            unwrap(addr, parse_address(value, xor_key));
            ret.peer_address = addr;
        } break;
        case attr::data:
            ret.data = BytesVec(value.begin(), value.end());
            break;
        case attr::channel_number:
            ensure(len == 4, "invalid channel-number length");
            ret.channel_number = read16(value.data());
            break;
        case attr::requested_transport:
            ensure(len == 4, "invalid requested-transport length");
            ret.requested_transport = uint8_t(value[0]);
            break;
        case attr::message_integrity:
            ensure(len == integrity_size, "invalid message-integrity length");
            ret.integrity_offset = pos;
            break;
        case attr::error_code:
            ensure(len >= 4, "invalid error-code length");
            ret.error_code = ErrorCode{
                .code   = uint16_t((uint8_t(value[2]) & 0x07) * 100 + uint8_t(value[3])),
                .reason = std::string(std::bit_cast<const char*>(value.data() + 4), value.size() - 4),
            };
            break;
        case attr::unknown_attributes:
            for(auto i = 0uz; i + 2 <= value.size(); i += 2) {
                ret.unknown_attributes.push_back(read16(value.data() + i));
            }
            break;
        case attr::priority:
            ensure(len == 4, "invalid priority length");
            ret.priority = read32(value.data());
            break;
        case attr::use_candidate:
            ret.use_candidate = true;
            break;
        case attr::ice_controlled:
            ensure(len == 8, "invalid ice-controlled length");
            ret.ice_controlled = read64(value.data());
            break;
        case attr::ice_controlling:
            ensure(len == 8, "invalid ice-controlling length");
            ret.ice_controlling = read64(value.data());
            break;
        default:
            if(type < 0x8000 && !is_known_attribute(type)) {
                ret.unknown_required.push_back(type);
            }
            break;
        }
        pos += 4 + padded(len);
    }
    return ret;
}

auto long_term_key(const std::string_view username, const std::string_view realm, const std::string_view password) -> std::optional<std::string> {
    const auto input = std::format("{}:{}:{}", username, realm, password);
    unwrap(md5, crypto::sha::calc_md5({std::bit_cast<const std::byte*>(input.data()), input.size()}));
    return std::string(std::bit_cast<const char*>(md5.data()), md5.size());
}

auto check_integrity(const BytesSpan data, const Message& message, const std::string_view key) -> bool {
    unwrap(offset, message.integrity_offset, "no message-integrity");
    // hmac input is the message up to message-integrity, with length covering message-integrity
    auto input = BytesVec(data.begin(), data.begin() + offset);
    write16(input.data() + 2, offset - header_size + 4 + integrity_size);
    unwrap(hmac, crypto::hmac::compute_hmac_sha1({std::bit_cast<const std::byte*>(key.data()), key.size()}, input));
    // constant-time compare is cheap
    auto diff = 0;
    for(auto i = 0uz; i < integrity_size; i += 1) {
        diff |= int(hmac[i] ^ data[offset + 4 + i]);
    }
    return diff == 0;
}

auto serialize(const Message& message, const std::string_view key) -> std::optional<BytesVec> {
    auto w = Writer();
    w.buf.resize(header_size);
    write16(w.buf.data(), encode_type(message.cls, message.method));
    write32(w.buf.data() + 4, magic_cookie);
    std::memcpy(w.buf.data() + 8, message.txid.data(), message.txid.size());

    if(message.username) {
        w.append_str(attr::username, *message.username);
    }
    if(message.realm) {
        w.append_str(attr::realm, *message.realm);
    }
    if(message.nonce) {
        w.append_str(attr::nonce, *message.nonce);
    }
    if(message.error_code) {
        const auto& ec    = *message.error_code;
        auto        value = BytesVec(4 + ec.reason.size());
        value[2]          = std::byte(ec.code / 100);
        value[3]          = std::byte(ec.code % 100);
        std::memcpy(value.data() + 4, ec.reason.data(), ec.reason.size());
        w.append_attr(attr::error_code, value);
    }
    if(!message.unknown_attributes.empty()) {
        auto value = BytesVec(message.unknown_attributes.size() * 2);
        for(auto i = 0uz; i < message.unknown_attributes.size(); i += 1) {
            write16(value.data() + i * 2, message.unknown_attributes[i]);
        }
        w.append_attr(attr::unknown_attributes, value);
    }
    if(message.mapped_address) {
        w.append_xor_address(attr::xor_mapped_address, *message.mapped_address);
    }
    if(message.relayed_address) {
        w.append_xor_address(attr::xor_relayed_address, *message.relayed_address);
    }
    if(message.peer_address) {
        w.append_xor_address(attr::xor_peer_address, *message.peer_address);
    }
    if(message.channel_number) {
        w.append_u32(attr::channel_number, uint32_t(*message.channel_number) << 16);
    }
    if(message.lifetime) {
        w.append_u32(attr::lifetime, *message.lifetime);
    }
    if(message.requested_transport) {
        w.append_u32(attr::requested_transport, uint32_t(*message.requested_transport) << 24);
    }
    if(message.data) {
        w.append_attr(attr::data, *message.data);
    }
    if(message.priority) {
        w.append_u32(attr::priority, *message.priority);
    }
    if(message.use_candidate) {
        w.append_attr(attr::use_candidate, {});
    }
    if(message.ice_controlled) {
        w.append_u64(attr::ice_controlled, *message.ice_controlled);
    }
    if(message.ice_controlling) {
        w.append_u64(attr::ice_controlling, *message.ice_controlling);
    }
    if(!key.empty()) {
        w.set_length(4 + integrity_size);
        unwrap(hmac, crypto::hmac::compute_hmac_sha1({std::bit_cast<const std::byte*>(key.data()), key.size()}, w.buf));
        w.append_attr(attr::message_integrity, hmac);
    }
    w.set_length(8);
    w.append_u32(attr::fingerprint, crc32(w.buf) ^ fingerprint_xor);
    return std::move(w.buf);
}
} // namespace p2p::ice::stun

namespace p2p::ice::stun {
auto encode_channel_data(const uint16_t channel, const BytesSpan data) -> BytesVec {
    auto ret = BytesVec(4 + data.size());
    write16(ret.data(), channel);
    write16(ret.data() + 2, data.size());
    std::memcpy(ret.data() + 4, data.data(), data.size());
    return ret;
}

auto parse_channel_data(const BytesSpan data) -> std::optional<ChannelData> {
    ensure(data.size() >= 4, "too short channel data");
    const auto channel = read16(data.data());
    const auto len     = read16(data.data() + 2);
    ensure(channel >= min_channel_number && channel <= max_channel_number, "invalid channel number {:#x}", channel);
    ensure(4uz + len <= data.size(), "truncated channel data");
    return ChannelData{channel, data.subspan(4, len)};
}
} // namespace p2p::ice::stun
