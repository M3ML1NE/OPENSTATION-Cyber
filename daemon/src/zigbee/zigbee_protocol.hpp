#pragma once

#include <mbedtls/aes.h>
#include <mbedtls/ccm.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace openstation::zigbee {

// Standard public Zigbee Home Automation / 3.0 Trust Center Link Key ("ZigBeeAlliance09")
inline constexpr std::array<uint8_t, 16> kDefaultTrustCenterLinkKey = {
    0x5A, 0x69, 0x67, 0x42, 0x65, 0x65, 0x41, 0x6C,
    0x6C, 0x69, 0x61, 0x6E, 0x63, 0x65, 0x30, 0x39
};

inline uint16_t read_le16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

inline uint32_t read_le32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

inline uint64_t read_le64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= static_cast<uint64_t>(p[i]) << (i * 8);
    return v;
}

inline void write_le16(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
}

inline void write_le32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
}

inline void write_le64(std::vector<uint8_t>& out, uint64_t v) {
    for (int i = 0; i < 8; ++i) out.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFF));
}

inline uint64_t read_be64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v = (v << 8) | static_cast<uint64_t>(p[i]);
    return v;
}

inline void write_be64(std::vector<uint8_t>& out, uint64_t v) {
    for (int i = 7; i >= 0; --i) out.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFF));
}

inline uint64_t byte_swap64(uint64_t v) {
    uint64_t out = 0;
    for (int i = 0; i < 8; ++i) {
        out = (out << 8) | ((v >> (i * 8)) & 0xFF);
    }
    return out;
}

inline std::string ieee_to_hex(uint64_t ieee_le) {
    static const char* kHex = "0123456789abcdef";
    std::string out = "0x";
    out.reserve(18);
    for (int b = 7; b >= 0; --b) {
        const uint8_t v = static_cast<uint8_t>((ieee_le >> (b * 8)) & 0xFF);
        out.push_back(kHex[v >> 4]);
        out.push_back(kHex[v & 0x0F]);
    }
    return out;
}

inline std::optional<uint64_t> hex_to_ieee(const std::string& s) {
    size_t pos = 0;
    if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) pos = 2;
    uint64_t val = 0;
    int digits = 0;
    for (; pos < s.size(); ++pos) {
        char c = s[pos];
        if (c == ':' || c == '-' || c == ' ') continue;
        int d = -1;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = 10 + (c - 'a');
        else if (c >= 'A' && c <= 'F') d = 10 + (c - 'A');
        else return std::nullopt;
        if (digits >= 16) return std::nullopt;
        val = (val << 4) | static_cast<uint64_t>(d);
        ++digits;
    }
    if (digits == 0) return std::nullopt;
    return val;
}

// ---------------- Yandex EFR32 Serial Mux Protocol (0x55 ... XOR ... 0xAA) ----------------

struct MuxFrame {
    uint8_t cmd = 0;
    uint8_t p2 = 0;
    uint8_t p3 = 0;
    std::vector<uint8_t> payload;
};

inline std::vector<uint8_t> encode_mux_frame(uint8_t cmd,
                                             uint8_t p2,
                                             uint8_t p3,
                                             const std::vector<uint8_t>& payload) {
    const uint8_t len8 = static_cast<uint8_t>(std::min<size_t>(payload.size(), 255));
    std::vector<uint8_t> out;
    out.reserve(7 + len8);
    out.push_back(0x55);
    out.push_back(cmd);
    out.push_back(p2);
    out.push_back(p3);
    out.push_back(len8);
    uint8_t chk = static_cast<uint8_t>(cmd ^ p2 ^ p3 ^ len8);
    for (size_t i = 0; i < len8; ++i) {
        chk ^= payload[i];
    }
    out.push_back(chk);
    out.insert(out.end(), payload.begin(), payload.begin() + len8);
    out.push_back(0xAA);
    return out;
}

inline std::vector<uint8_t> encode_mux_spinel(const std::vector<uint8_t>& hdlc_bytes) {
    const uint16_t l16 = static_cast<uint16_t>(std::min<size_t>(hdlc_bytes.size(), 255));
    return encode_mux_frame(0x90, static_cast<uint8_t>(l16 & 0xFF), static_cast<uint8_t>((l16 >> 8) & 0xFF), hdlc_bytes);
}

class MuxParser {
public:
    void feed(const uint8_t* data, size_t len, std::vector<MuxFrame>& out_frames) {
        for (size_t i = 0; i < len; ++i) {
            const uint8_t b = data[i];
            switch (state_) {
                case WaitSof:
                    if (b == 0x55) state_ = ReadHeader;
                    hdr_pos_ = 0;
                    break;
                case ReadHeader:
                    hdr_[hdr_pos_++] = b;
                    if (hdr_pos_ == 5) {
                        pay_len_ = hdr_[3];
                        pay_buf_.clear();
                        pay_buf_.reserve(pay_len_);
                        state_ = (pay_len_ == 0) ? WaitEof : ReadPayload;
                    }
                    break;
                case ReadPayload:
                    pay_buf_.push_back(b);
                    if (pay_buf_.size() == pay_len_) state_ = WaitEof;
                    break;
                case WaitEof:
                    if (b == 0xAA) {
                        uint8_t chk = static_cast<uint8_t>(hdr_[0] ^ hdr_[1] ^ hdr_[2] ^ hdr_[3]);
                        for (uint8_t pb : pay_buf_) chk ^= pb;
                        if (chk == hdr_[4]) {
                            out_frames.push_back(MuxFrame{hdr_[0], hdr_[1], hdr_[2], std::move(pay_buf_)});
                        }
                        state_ = WaitSof;
                    } else if (b == 0x55) {
                        state_ = ReadHeader;
                        hdr_pos_ = 0;
                    } else {
                        state_ = WaitSof;
                    }
                    break;
            }
        }
    }

    void reset() {
        state_ = WaitSof;
        hdr_pos_ = 0;
        pay_len_ = 0;
        pay_buf_.clear();
    }

private:
    enum State { WaitSof, ReadHeader, ReadPayload, WaitEof };
    State state_ = WaitSof;
    uint8_t hdr_[5]{};
    size_t hdr_pos_ = 0;
    size_t pay_len_ = 0;
    std::vector<uint8_t> pay_buf_;
};

// ---------------- HDLC & OpenThread Spinel Codec ----------------

inline uint16_t hdlc_fcs16(const uint8_t* data, size_t len) {
    uint16_t fcs = 0xFFFF;
    for (size_t i = 0; i < len; ++i) {
        fcs ^= data[i];
        for (int b = 0; b < 8; ++b) {
            fcs = (fcs & 1) ? static_cast<uint16_t>((fcs >> 1) ^ 0x8408) : static_cast<uint16_t>(fcs >> 1);
        }
    }
    return static_cast<uint16_t>(fcs ^ 0xFFFF);
}

inline std::vector<uint8_t> hdlc_encode(const std::vector<uint8_t>& spinel_payload) {
    const uint16_t fcs = hdlc_fcs16(spinel_payload.data(), spinel_payload.size());
    std::vector<uint8_t> raw = spinel_payload;
    raw.push_back(static_cast<uint8_t>(fcs & 0xFF));
    raw.push_back(static_cast<uint8_t>((fcs >> 8) & 0xFF));

    std::vector<uint8_t> out;
    out.reserve(raw.size() + 8);
    out.push_back(0x7E);
    for (uint8_t b : raw) {
        if (b == 0x7E || b == 0x7D || b == 0x11 || b == 0x13 || b == 0xF8) {
            out.push_back(0x7D);
            out.push_back(static_cast<uint8_t>(b ^ 0x20));
        } else {
            out.push_back(b);
        }
    }
    out.push_back(0x7E);
    return out;
}

class HdlcParser {
public:
    void feed(const uint8_t* data, size_t len, std::vector<std::vector<uint8_t>>& out_spinels) {
        for (size_t i = 0; i < len; ++i) {
            const uint8_t b = data[i];
            if (b == 0x7E) {
                if (in_frame_ && buf_.size() >= 3) {
                    const uint16_t calc = hdlc_fcs16(buf_.data(), buf_.size() - 2);
                    const uint16_t got = read_le16(buf_.data() + buf_.size() - 2);
                    if (calc == got) {
                        buf_.resize(buf_.size() - 2);
                        out_spinels.push_back(std::move(buf_));
                    }
                }
                buf_.clear();
                escaped_ = false;
                in_frame_ = true;
                continue;
            }
            if (!in_frame_) continue;
            if (b == 0x7D) {
                escaped_ = true;
                continue;
            }
            uint8_t val = b;
            if (escaped_) {
                val ^= 0x20;
                escaped_ = false;
            }
            if (buf_.size() < 512) {
                buf_.push_back(val);
            } else {
                buf_.clear();
                in_frame_ = false;
            }
        }
    }

    void reset() {
        buf_.clear();
        in_frame_ = false;
        escaped_ = false;
    }

private:
    std::vector<uint8_t> buf_;
    bool in_frame_ = false;
    bool escaped_ = false;
};

inline void pack_u21(std::vector<uint8_t>& out, uint32_t v) {
    do {
        uint8_t b = static_cast<uint8_t>(v & 0x7F);
        v >>= 7;
        if (v != 0) b |= 0x80;
        out.push_back(b);
    } while (v != 0);
}

inline bool unpack_u21(const uint8_t* data, size_t len, size_t& offset, uint32_t& value) {
    value = 0;
    uint32_t shift = 0;
    for (int i = 0; i < 3; ++i) {
        if (offset >= len) return false;
        const uint8_t b = data[offset++];
        value |= static_cast<uint32_t>(b & 0x7F) << shift;
        if ((b & 0x80) == 0) return true;
        shift += 7;
    }
    return false;
}

inline std::vector<uint8_t> build_spinel_prop_get(uint8_t tid, uint32_t prop) {
    std::vector<uint8_t> out{static_cast<uint8_t>(0x80 | (tid & 0x0F)), 0x02};
    pack_u21(out, prop);
    return out;
}

inline std::vector<uint8_t> build_spinel_prop_set(uint8_t tid,
                                                  uint32_t prop,
                                                  const std::vector<uint8_t>& val) {
    std::vector<uint8_t> out{static_cast<uint8_t>(0x80 | (tid & 0x0F)), 0x03};
    pack_u21(out, prop);
    out.insert(out.end(), val.begin(), val.end());
    return out;
}

inline std::vector<uint8_t> build_spinel_prop_insert(uint8_t tid,
                                                     uint32_t prop,
                                                     const std::vector<uint8_t>& val) {
    std::vector<uint8_t> out{static_cast<uint8_t>(0x80 | (tid & 0x0F)), 0x04};
    pack_u21(out, prop);
    out.insert(out.end(), val.begin(), val.end());
    return out;
}

inline std::vector<uint8_t> build_spinel_prop_remove(uint8_t tid,
                                                     uint32_t prop,
                                                     const std::vector<uint8_t>& val) {
    std::vector<uint8_t> out{static_cast<uint8_t>(0x80 | (tid & 0x0F)), 0x05};
    pack_u21(out, prop);
    out.insert(out.end(), val.begin(), val.end());
    return out;
}

// Encodes Spinel PROP_STREAM_RAW (0x71) TX request for OpenThread 802.15.4 RCP.
// psdu must NOT include the 2-byte PHY FCS; this helper appends 2 dummy FCS bytes per RCP spec.
inline std::vector<uint8_t> build_spinel_raw_tx(uint8_t tid,
                                                const std::vector<uint8_t>& psdu,
                                                uint8_t channel,
                                                uint8_t max_csma_backoffs = 4,
                                                uint8_t max_frame_retries = 2,
                                                bool csma_enabled = true) {
    std::vector<uint8_t> out{static_cast<uint8_t>(0x80 | (tid & 0x0F)), 0x03, 0x71};
    const uint16_t frame_len = static_cast<uint16_t>(psdu.size() + 2);
    write_le16(out, frame_len);
    out.insert(out.end(), psdu.begin(), psdu.end());
    out.push_back(0x00);
    out.push_back(0x00);
    out.push_back(channel);
    out.push_back(max_csma_backoffs);
    out.push_back(max_frame_retries);
    out.push_back(csma_enabled ? 1 : 0);
    out.push_back(1); // mIsHeaderUpdated
    out.push_back(0); // mIsARetx
    out.push_back(1); // mSkipAes (we encrypt Zigbee NWK/APS in software)
    return out;
}

// Decodes incoming Spinel PROP_STREAM_RAW (0x71) RX frame from OpenThread RCP.
// Extracts PSDU without trailing 2-byte FCS, plus signed RSSI (dBm) and LQI (0..255).
inline bool parse_spinel_raw_rx(const uint8_t* sp,
                                size_t sp_len,
                                std::vector<uint8_t>& psdu_out,
                                int8_t& rssi_out,
                                uint8_t& lqi_out) {
    if (!sp || sp_len < 6) return false;
    if (sp[1] != 0x06 || sp[2] != 0x71) return false; // CMD_PROP_VALUE_IS, PROP_STREAM_RAW
    size_t off = 3;
    if (off + 2 > sp_len) return false;
    const uint16_t frame_len = read_le16(sp + off);
    off += 2;
    if (frame_len < 3 || off + frame_len > sp_len) return false;
    psdu_out.assign(sp + off, sp + off + frame_len - 2); // strip 2-byte PHY FCS
    off += frame_len;
    rssi_out = (off < sp_len) ? static_cast<int8_t>(sp[off++]) : -60;
    // OpenThread raw stream metadata: int8 rssi, int8 noise, uint8 flags, uint8 channel, uint8 lqi, uint64 ts ...
    if (off + 4 <= sp_len) {
        lqi_out = sp[off + 3];
    } else {
        const int norm = std::clamp((static_cast<int>(rssi_out) + 100) * 4, 0, 255);
        lqi_out = static_cast<uint8_t>(norm);
    }
    return true;
}

// ---------------- Zigbee AES-128-MMO / HMAC-MMO / AES-CCM* ----------------

inline std::array<uint8_t, 16> zigbee_aes_mmo_hash(const uint8_t* data, size_t len) {
    std::array<uint8_t, 16> hash{};
    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);

    auto compress_block = [&](const uint8_t* blk) {
        std::array<uint8_t, 16> cipher{};
        mbedtls_aes_setkey_enc(&aes, hash.data(), 128);
        mbedtls_aes_crypt_ecb(&aes, MBEDTLS_AES_ENCRYPT, blk, cipher.data());
        for (int i = 0; i < 16; ++i) {
            hash[i] = static_cast<uint8_t>(cipher[i] ^ blk[i]);
        }
    };

    size_t off = 0;
    while (off + 16 <= len) {
        compress_block(data + off);
        off += 16;
    }

    const size_t rem = len - off;
    const uint64_t bit_len = static_cast<uint64_t>(len) * 8ULL;
    std::array<uint8_t, 16> pad{};
    for (size_t i = 0; i < rem; ++i) pad[i] = data[off + i];
    pad[rem] = 0x80;

    if (rem < 14) {
        pad[14] = static_cast<uint8_t>((bit_len >> 8) & 0xFF);
        pad[15] = static_cast<uint8_t>(bit_len & 0xFF);
        compress_block(pad.data());
    } else {
        compress_block(pad.data());
        std::array<uint8_t, 16> pad2{};
        pad2[14] = static_cast<uint8_t>((bit_len >> 8) & 0xFF);
        pad2[15] = static_cast<uint8_t>(bit_len & 0xFF);
        compress_block(pad2.data());
    }

    mbedtls_aes_free(&aes);
    return hash;
}

inline std::array<uint8_t, 16> zigbee_hmac_mmo(const std::array<uint8_t, 16>& key,
                                               const uint8_t* data,
                                               size_t len) {
    std::vector<uint8_t> inner;
    inner.reserve(16 + len);
    for (int i = 0; i < 16; ++i) inner.push_back(static_cast<uint8_t>(key[i] ^ 0x36));
    inner.insert(inner.end(), data, data + len);
    auto ihash = zigbee_aes_mmo_hash(inner.data(), inner.size());

    std::vector<uint8_t> outer;
    outer.reserve(32);
    for (int i = 0; i < 16; ++i) outer.push_back(static_cast<uint8_t>(key[i] ^ 0x5C));
    outer.insert(outer.end(), ihash.begin(), ihash.end());
    return zigbee_aes_mmo_hash(outer.data(), outer.size());
}

inline std::array<uint8_t, 13> make_zigbee_nonce(uint64_t src_ieee_le,
                                                 uint32_t frame_counter,
                                                 uint8_t sec_ctrl) {
    std::array<uint8_t, 13> nonce{};
    for (int i = 0; i < 8; ++i) nonce[i] = static_cast<uint8_t>((src_ieee_le >> (i * 8)) & 0xFF);
    nonce[8] = static_cast<uint8_t>(frame_counter & 0xFF);
    nonce[9] = static_cast<uint8_t>((frame_counter >> 8) & 0xFF);
    nonce[10] = static_cast<uint8_t>((frame_counter >> 16) & 0xFF);
    nonce[11] = static_cast<uint8_t>((frame_counter >> 24) & 0xFF);
    nonce[12] = sec_ctrl;
    return nonce;
}

inline bool zigbee_ccm_encrypt(const std::array<uint8_t, 16>& key,
                               const std::array<uint8_t, 13>& nonce,
                               const uint8_t* aad,
                               size_t aad_len,
                               const uint8_t* plain,
                               size_t plain_len,
                               std::vector<uint8_t>& out_cipher,
                               std::array<uint8_t, 4>& out_mic) {
    mbedtls_ccm_context ccm;
    mbedtls_ccm_init(&ccm);
    if (mbedtls_ccm_setkey(&ccm, MBEDTLS_CIPHER_ID_AES, key.data(), 128) != 0) {
        mbedtls_ccm_free(&ccm);
        return false;
    }
    out_cipher.resize(plain_len);
    const int rc = mbedtls_ccm_encrypt_and_tag(
        &ccm, plain_len, nonce.data(), nonce.size(),
        aad, aad_len, plain, out_cipher.data(), out_mic.data(), out_mic.size());
    mbedtls_ccm_free(&ccm);
    return rc == 0;
}

inline bool zigbee_ccm_decrypt(const std::array<uint8_t, 16>& key,
                               const std::array<uint8_t, 13>& nonce,
                               const uint8_t* aad,
                               size_t aad_len,
                               const uint8_t* cipher,
                               size_t cipher_len,
                               const uint8_t* mic4,
                               std::vector<uint8_t>& out_plain) {
    mbedtls_ccm_context ccm;
    mbedtls_ccm_init(&ccm);
    if (mbedtls_ccm_setkey(&ccm, MBEDTLS_CIPHER_ID_AES, key.data(), 128) != 0) {
        mbedtls_ccm_free(&ccm);
        return false;
    }
    out_plain.resize(cipher_len);
    const int rc = mbedtls_ccm_auth_decrypt(
        &ccm, cipher_len, nonce.data(), nonce.size(),
        aad, aad_len, cipher, out_plain.data(), mic4, 4);
    mbedtls_ccm_free(&ccm);
    return rc == 0;
}

// ---------------- IEEE 802.15.4 MAC Frame Codec ----------------

struct MacFrame {
    uint16_t fcf = 0;
    uint8_t frame_type = 0; // 0=Beacon, 1=Data, 2=Ack, 3=Cmd
    bool security = false;
    bool frame_pending = false;
    bool ack_req = false;
    bool pan_id_compress = false;
    uint8_t dst_mode = 0; // 0=none, 2=short, 3=ext
    uint8_t src_mode = 0;
    uint8_t seq = 0;
    uint16_t dst_pan = 0xFFFF;
    uint16_t dst_short = 0xFFFF;
    uint64_t dst_ext = 0;
    uint16_t src_pan = 0xFFFF;
    uint16_t src_short = 0xFFFF;
    uint64_t src_ext = 0;
    std::vector<uint8_t> payload;
};

inline bool parse_mac_frame(const std::vector<uint8_t>& psdu, MacFrame& out) {
    if (psdu.size() < 3) return false;
    out = MacFrame{};
    out.fcf = read_le16(psdu.data());
    out.frame_type = static_cast<uint8_t>(out.fcf & 0x07);
    out.security = (out.fcf & (1u << 3)) != 0;
    out.frame_pending = (out.fcf & (1u << 4)) != 0;
    out.ack_req = (out.fcf & (1u << 5)) != 0;
    out.pan_id_compress = (out.fcf & (1u << 6)) != 0;
    out.dst_mode = static_cast<uint8_t>((out.fcf >> 10) & 0x03);
    out.src_mode = static_cast<uint8_t>((out.fcf >> 14) & 0x03);
    out.seq = psdu[2];
    if (out.frame_type == 2) return true; // IMM-ACK

    size_t off = 3;
    if (out.dst_mode == 2) {
        if (off + 4 > psdu.size()) return false;
        out.dst_pan = read_le16(psdu.data() + off);
        out.dst_short = read_le16(psdu.data() + off + 2);
        off += 4;
    } else if (out.dst_mode == 3) {
        if (off + 10 > psdu.size()) return false;
        out.dst_pan = read_le16(psdu.data() + off);
        out.dst_ext = read_le64(psdu.data() + off + 2);
        off += 10;
    }

    if (out.src_mode == 2) {
        if (!out.pan_id_compress || out.dst_mode == 0) {
            if (off + 2 > psdu.size()) return false;
            out.src_pan = read_le16(psdu.data() + off);
            off += 2;
        } else {
            out.src_pan = out.dst_pan;
        }
        if (off + 2 > psdu.size()) return false;
        out.src_short = read_le16(psdu.data() + off);
        off += 2;
    } else if (out.src_mode == 3) {
        if (!out.pan_id_compress || out.dst_mode == 0) {
            if (off + 2 > psdu.size()) return false;
            out.src_pan = read_le16(psdu.data() + off);
            off += 2;
        } else {
            out.src_pan = out.dst_pan;
        }
        if (off + 8 > psdu.size()) return false;
        out.src_ext = read_le64(psdu.data() + off);
        off += 8;
    }

    if (out.security) return false; // Zigbee uses NWK/APS security, not 802.15.4 MAC aux security
    out.payload.assign(psdu.begin() + static_cast<std::ptrdiff_t>(off), psdu.end());
    return true;
}

inline std::vector<uint8_t> build_mac_data_short(uint8_t seq,
                                                 uint16_t pan_id,
                                                 uint16_t dst_short,
                                                 uint16_t src_short,
                                                 bool ack_req,
                                                 const std::vector<uint8_t>& payload) {
    uint16_t fcf = 0x0001 | 0x0040 | (2u << 10) | (2u << 14); // Data + PAN compress + short/short
    if (ack_req && dst_short != 0xFFFF) fcf |= 0x0020;
    std::vector<uint8_t> out;
    out.reserve(9 + payload.size());
    write_le16(out, fcf);
    out.push_back(seq);
    write_le16(out, pan_id);
    write_le16(out, dst_short);
    write_le16(out, src_short);
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

inline std::vector<uint8_t> build_mac_zigbee_beacon(uint8_t seq,
                                                    uint16_t pan_id,
                                                    uint64_t ext_pan_id,
                                                    bool permit_join,
                                                    uint8_t nwk_update_id = 0) {
    // FCF: FrameType=Beacon(0), SrcAddrMode=Short(2), DstAddrMode=None(0), Ver=0 -> 0x8000
    std::vector<uint8_t> out;
    write_le16(out, 0x8000);
    out.push_back(seq);
    write_le16(out, pan_id);
    write_le16(out, 0x0000); // Coordinator short address

    // 802.15.4 Superframe spec: BO=15, SO=15, FinalCAP=15, PANCoord=1, AssocPermit=permit_join
    uint16_t sf = 0x0FFF | (1u << 14) | (permit_join ? (1u << 15) : 0u);
    write_le16(out, sf);
    out.push_back(0x00); // GTS spec = 0
    out.push_back(0x00); // Pending address spec = 0

    // Zigbee PRO Beacon Payload (15 bytes)
    out.push_back(0x00); // Protocol ID = Zigbee
    out.push_back(0x22); // StackProfile=2 (Zigbee PRO), nwkcProtocolVersion=2
    // Byte 2: Reserved(2) | RouterCap(1=bit2) | DeviceDepth(4=bits3..6) | EndDevCap(1=bit7)
    out.push_back(0x84); // RouterCapacity=1, Depth=0, EndDeviceCapacity=1
    write_le64(out, ext_pan_id);
    out.push_back(0xFF);
    out.push_back(0xFF);
    out.push_back(0xFF); // TxOffset = 0xFFFFFF
    out.push_back(nwk_update_id);
    return out;
}

inline std::vector<uint8_t> build_mac_assoc_response(uint8_t seq,
                                                     uint16_t pan_id,
                                                     uint64_t dst_ext,
                                                     uint64_t src_ext,
                                                     uint16_t assigned_short,
                                                     uint8_t status = 0x00) {
    // FCF: Cmd(3), AckReq(0x20), PANCompress(0x40), DstMode=Ext(3), SrcMode=Ext(3) -> 0xCC63
    std::vector<uint8_t> out;
    write_le16(out, 0xCC63);
    out.push_back(seq);
    write_le16(out, pan_id);
    write_le64(out, dst_ext);
    write_le64(out, src_ext);
    out.push_back(0x02); // Association Response Cmd
    write_le16(out, assigned_short);
    out.push_back(status);
    return out;
}

// ---------------- Zigbee NWK + APS Frame Codec ----------------

struct NwkFrame {
    uint16_t fcf = 0;
    uint8_t frame_type = 0; // 0=Data, 1=Cmd
    bool security = false;
    uint16_t dst_short = 0;
    uint16_t src_short = 0;
    uint8_t radius = 0;
    uint8_t seq = 0;
    bool has_dst_ext = false;
    uint64_t dst_ext = 0;
    bool has_src_ext = false;
    uint64_t src_ext = 0;
    uint32_t frame_counter = 0;
    uint64_t sec_src_ext = 0;
    uint8_t key_seq = 0;
    std::vector<uint8_t> payload;
};

inline bool parse_nwk_frame(const std::vector<uint8_t>& mac_pay,
                            const std::array<uint8_t, 16>& nwk_key,
                            uint64_t fallback_src_ieee,
                            NwkFrame& out) {
    if (mac_pay.size() < 8) return false;
    out = NwkFrame{};
    out.fcf = read_le16(mac_pay.data());
    out.frame_type = static_cast<uint8_t>(out.fcf & 0x03);
    out.security = (out.fcf & (1u << 9)) != 0;
    const bool has_dst_ieee = (out.fcf & (1u << 11)) != 0;
    const bool has_src_ieee = (out.fcf & (1u << 12)) != 0;
    const bool has_multicast = (out.fcf & (1u << 10)) != 0;
    const bool src_route = (out.fcf & (1u << 14)) != 0;

    out.dst_short = read_le16(mac_pay.data() + 2);
    out.src_short = read_le16(mac_pay.data() + 4);
    out.radius = mac_pay[6];
    out.seq = mac_pay[7];
    size_t off = 8;

    if (has_dst_ieee) {
        if (off + 8 > mac_pay.size()) return false;
        out.has_dst_ext = true;
        out.dst_ext = read_le64(mac_pay.data() + off);
        off += 8;
    }
    if (has_src_ieee) {
        if (off + 8 > mac_pay.size()) return false;
        out.has_src_ext = true;
        out.src_ext = read_le64(mac_pay.data() + off);
        off += 8;
    }
    if (has_multicast) {
        if (off >= mac_pay.size()) return false;
        ++off;
    }
    if (src_route) {
        if (off + 2 > mac_pay.size()) return false;
        uint8_t cnt = mac_pay[off];
        off += 2 + static_cast<size_t>(cnt) * 2;
        if (off > mac_pay.size()) return false;
    }

    if (!out.security) {
        out.payload.assign(mac_pay.begin() + static_cast<std::ptrdiff_t>(off), mac_pay.end());
        return true;
    }

    if (off + 5 > mac_pay.size()) return false;
    const uint8_t sec_ctrl = mac_pay[off];
    out.frame_counter = read_le32(mac_pay.data() + off + 1);
    size_t sec_hdr_len = 5;
    if (sec_ctrl & 0x20) {
        if (off + sec_hdr_len + 8 > mac_pay.size()) return false;
        out.sec_src_ext = read_le64(mac_pay.data() + off + sec_hdr_len);
        sec_hdr_len += 8;
    } else {
        out.sec_src_ext = out.has_src_ext ? out.src_ext : fallback_src_ieee;
    }
    if (((sec_ctrl >> 3) & 0x03) == 0x01) { // Network Key carries 1-byte key seq
        if (off + sec_hdr_len + 1 > mac_pay.size()) return false;
        out.key_seq = mac_pay[off + sec_hdr_len];
        sec_hdr_len += 1;
    }

    const size_t aad_len = off + sec_hdr_len;
    if (aad_len + 4 > mac_pay.size()) return false;
    const size_t cipher_len = mac_pay.size() - aad_len - 4;
    if (out.sec_src_ext == 0) return false;

    // Zigbee spec requires sec_ctrl in nonce & AAD to use security level 5 (ENC-MIC-32) when decrypting NWK frames
    std::vector<uint8_t> aad(mac_pay.begin(), mac_pay.begin() + static_cast<std::ptrdiff_t>(aad_len));
    const uint8_t eff_sec_ctrl = static_cast<uint8_t>((sec_ctrl & 0xF8) | 0x05);
    aad[off] = eff_sec_ctrl;
    const auto nonce = make_zigbee_nonce(out.sec_src_ext, out.frame_counter, eff_sec_ctrl);
    return zigbee_ccm_decrypt(
        nwk_key, nonce, aad.data(), aad.size(),
        mac_pay.data() + aad_len, cipher_len, mac_pay.data() + aad_len + cipher_len, out.payload);
}

inline std::vector<uint8_t> build_nwk_frame(uint8_t frame_type,
                                            uint16_t dst_short,
                                            uint16_t src_short,
                                            uint8_t nwk_seq,
                                            const std::vector<uint8_t>& nwk_payload,
                                            bool secure,
                                            const std::array<uint8_t, 16>& nwk_key,
                                            uint32_t frame_counter,
                                            uint64_t src_ieee_le,
                                            bool include_src_ext = false,
                                            uint64_t dst_ext = 0,
                                            bool include_dst_ext = false,
                                            uint8_t radius = 30) {
    uint16_t fcf = static_cast<uint16_t>((frame_type & 0x03) | (2u << 2) | (1u << 6)); // ver=2, disc_route=1
    if (secure) fcf |= (1u << 9);
    if (include_dst_ext) fcf |= (1u << 11);
    if (include_src_ext || secure) {
        // Include source IEEE when secure or requested so end devices can always construct the nonce cleanly
        fcf |= (1u << 12);
    }

    std::vector<uint8_t> hdr;
    write_le16(hdr, fcf);
    write_le16(hdr, dst_short);
    write_le16(hdr, src_short);
    hdr.push_back(radius);
    hdr.push_back(nwk_seq);
    if (include_dst_ext) write_le64(hdr, dst_ext);
    if (include_src_ext || secure) write_le64(hdr, src_ieee_le);

    if (!secure) {
        hdr.insert(hdr.end(), nwk_payload.begin(), nwk_payload.end());
        return hdr;
    }

    // NWK aux sec header: sec_ctrl=0x28 (level 0 implied / 0x2D = level 5; Zigbee puts 0x28 on wire & signs with level 5)
    const size_t sec_off = hdr.size();
    const uint8_t wire_sec_ctrl = 0x28; // KeyID=1(NwkKey), ExtNonce=1, SecLevel=0 on wire per Zigbee PRO
    const uint8_t ccm_sec_ctrl = 0x2D;  // Same bits with SecLevel=5 (ENC-MIC-32)
    hdr.push_back(ccm_sec_ctrl);
    write_le32(hdr, frame_counter);
    write_le64(hdr, src_ieee_le);
    hdr.push_back(0x00); // KeySeq = 0

    const auto nonce = make_zigbee_nonce(src_ieee_le, frame_counter, ccm_sec_ctrl);
    std::vector<uint8_t> cipher;
    std::array<uint8_t, 4> mic{};
    zigbee_ccm_encrypt(nwk_key, nonce, hdr.data(), hdr.size(),
                       nwk_payload.data(), nwk_payload.size(), cipher, mic);
    hdr[sec_off] = wire_sec_ctrl;
    hdr.insert(hdr.end(), cipher.begin(), cipher.end());
    hdr.insert(hdr.end(), mic.begin(), mic.end());
    return hdr;
}

struct ApsFrame {
    uint8_t fcf = 0;
    uint8_t frame_type = 0; // 0=Data, 1=Cmd, 2=Ack
    uint8_t delivery_mode = 0;
    bool security = false;
    bool ack_req = false;
    uint8_t dst_ep = 0;
    uint16_t group_addr = 0;
    uint16_t cluster_id = 0;
    uint16_t profile_id = 0;
    uint8_t src_ep = 0;
    uint8_t aps_counter = 0;
    std::vector<uint8_t> payload;
};

inline bool parse_aps_frame(const std::vector<uint8_t>& nwk_pay,
                            const std::array<uint8_t, 16>& link_key,
                            uint64_t src_ieee_le,
                            ApsFrame& out) {
    if (nwk_pay.size() < 2) return false;
    out = ApsFrame{};
    out.fcf = nwk_pay[0];
    out.frame_type = static_cast<uint8_t>(out.fcf & 0x03);
    out.delivery_mode = static_cast<uint8_t>((out.fcf >> 2) & 0x03);
    out.security = (out.fcf & (1u << 5)) != 0;
    out.ack_req = (out.fcf & (1u << 6)) != 0;

    size_t off = 1;
    if (out.frame_type == 0 || out.frame_type == 2) { // Data or Ack
        const bool ack_fmt = (out.fcf & (1u << 7)) != 0;
        if (!(out.frame_type == 2 && ack_fmt)) {
            if (out.delivery_mode != 3) {
                if (off >= nwk_pay.size()) return false;
                out.dst_ep = nwk_pay[off++];
            } else {
                if (off + 2 > nwk_pay.size()) return false;
                out.group_addr = read_le16(nwk_pay.data() + off);
                off += 2;
            }
            if (off + 5 > nwk_pay.size()) return false;
            out.cluster_id = read_le16(nwk_pay.data() + off);
            out.profile_id = read_le16(nwk_pay.data() + off + 2);
            out.src_ep = nwk_pay[off + 4];
            off += 5;
        }
    }
    if (off >= nwk_pay.size()) return false;
    out.aps_counter = nwk_pay[off++];

    if (!out.security) {
        out.payload.assign(nwk_pay.begin() + static_cast<std::ptrdiff_t>(off), nwk_pay.end());
        return true;
    }
    if (off + 5 > nwk_pay.size()) return false;
    const uint8_t sec_ctrl = nwk_pay[off];
    const uint32_t fc = read_le32(nwk_pay.data() + off + 1);
    size_t sec_hdr = 5;
    uint64_t sec_src = src_ieee_le;
    if (sec_ctrl & 0x20) {
        if (off + sec_hdr + 8 > nwk_pay.size()) return false;
        sec_src = read_le64(nwk_pay.data() + off + sec_hdr);
        sec_hdr += 8;
    }
    const size_t aad_len = off + sec_hdr;
    if (aad_len + 4 > nwk_pay.size() || sec_src == 0) return false;
    const uint8_t key_id = static_cast<uint8_t>((sec_ctrl >> 3) & 0x03);
    std::array<uint8_t, 16> eff_key = link_key;
    if (key_id == 0x02) {
        const uint8_t tag = 0x00;
        eff_key = zigbee_hmac_mmo(link_key, &tag, 1);
    } else if (key_id == 0x03) {
        const uint8_t tag = 0x02;
        eff_key = zigbee_hmac_mmo(link_key, &tag, 1);
    }
    std::vector<uint8_t> aad(nwk_pay.begin(), nwk_pay.begin() + static_cast<std::ptrdiff_t>(aad_len));
    const uint8_t eff_sec_ctrl = static_cast<uint8_t>((sec_ctrl & 0xF8) | 0x05);
    aad[off] = eff_sec_ctrl;
    const auto nonce = make_zigbee_nonce(sec_src, fc, eff_sec_ctrl);
    return zigbee_ccm_decrypt(
        eff_key, nonce, aad.data(), aad.size(),
        nwk_pay.data() + aad_len, nwk_pay.size() - aad_len - 4,
        nwk_pay.data() + nwk_pay.size() - 4, out.payload);
}

inline std::vector<uint8_t> build_aps_data(uint8_t dst_ep,
                                           uint16_t cluster_id,
                                           uint16_t profile_id,
                                           uint8_t src_ep,
                                           uint8_t aps_counter,
                                           bool ack_req,
                                           const std::vector<uint8_t>& app_payload) {
    uint8_t fcf = 0x00 | (ack_req ? 0x40 : 0x00);
    std::vector<uint8_t> out;
    out.reserve(8 + app_payload.size());
    out.push_back(fcf);
    out.push_back(dst_ep);
    write_le16(out, cluster_id);
    write_le16(out, profile_id);
    out.push_back(src_ep);
    out.push_back(aps_counter);
    out.insert(out.end(), app_payload.begin(), app_payload.end());
    return out;
}

inline std::vector<uint8_t> build_aps_ack(const ApsFrame& in) {
    const uint8_t fcf = static_cast<uint8_t>(0x02 | (in.delivery_mode << 2));
    std::vector<uint8_t> out{fcf, in.src_ep};
    write_le16(out, in.cluster_id);
    write_le16(out, in.profile_id);
    out.push_back(in.dst_ep);
    out.push_back(in.aps_counter);
    return out;
}

// Builds APS Transport Key (Standard Network Key) encrypted with ZigBeeAlliance09 Key-Transport key.
inline std::vector<uint8_t> build_aps_transport_network_key(uint8_t aps_counter,
                                                            uint64_t dst_ieee_le,
                                                            uint64_t src_ieee_le,
                                                            const std::array<uint8_t, 16>& nwk_key,
                                                            const std::array<uint8_t, 16>& tclk,
                                                            uint32_t aps_frame_counter,
                                                            uint8_t key_seq = 0) {
    std::vector<uint8_t> hdr;
    hdr.push_back(0x21); // FrameType=Cmd(1), Security=1 (bit5), AckReq=0
    hdr.push_back(aps_counter);

    const uint8_t wire_sec_ctrl = 0x30; // KeyID=2(KeyTransport), ExtNonce=1, SecLevel=0 on wire
    const uint8_t ccm_sec_ctrl = 0x35;  // Same with SecLevel=5
    const size_t sec_off = hdr.size();
    hdr.push_back(ccm_sec_ctrl);
    write_le32(hdr, aps_frame_counter);
    write_le64(hdr, src_ieee_le);

    // Payload: CmdID=0x05(TransportKey), KeyType=0x01(StdNwkKey), Key(16), KeySeq(1), DstIEEE(8), SrcIEEE(8)
    std::vector<uint8_t> cmd{0x05, 0x01};
    cmd.insert(cmd.end(), nwk_key.begin(), nwk_key.end());
    cmd.push_back(key_seq);
    write_le64(cmd, dst_ieee_le);
    write_le64(cmd, src_ieee_le);

    const uint8_t tag = 0x00;
    const auto kt_key = zigbee_hmac_mmo(tclk, &tag, 1);
    const auto nonce = make_zigbee_nonce(src_ieee_le, aps_frame_counter, ccm_sec_ctrl);
    std::vector<uint8_t> cipher;
    std::array<uint8_t, 4> mic{};
    zigbee_ccm_encrypt(kt_key, nonce, hdr.data(), hdr.size(), cmd.data(), cmd.size(), cipher, mic);
    hdr[sec_off] = wire_sec_ctrl;
    hdr.insert(hdr.end(), cipher.begin(), cipher.end());
    hdr.insert(hdr.end(), mic.begin(), mic.end());
    return hdr;
}

// Builds APS Transport Key (Trust Center Link Key, KeyType=0x04) encrypted with Key-Load key.
inline std::vector<uint8_t> build_aps_transport_link_key(uint8_t aps_counter,
                                                         uint64_t dst_ieee_le,
                                                         uint64_t src_ieee_le,
                                                         const std::array<uint8_t, 16>& new_tclk,
                                                         const std::array<uint8_t, 16>& base_tclk,
                                                         uint32_t aps_frame_counter) {
    std::vector<uint8_t> hdr{0x21, aps_counter};
    const uint8_t wire_sec = 0x38; // KeyID=3(KeyLoad), ExtNonce=1
    const uint8_t ccm_sec = 0x3D;  // Same with SecLevel=5
    const size_t sec_off = hdr.size();
    hdr.push_back(ccm_sec);
    write_le32(hdr, aps_frame_counter);
    write_le64(hdr, src_ieee_le);

    std::vector<uint8_t> body{0x05, 0x04};
    body.insert(body.end(), new_tclk.begin(), new_tclk.end());
    write_le64(body, dst_ieee_le);
    write_le64(body, src_ieee_le);

    const uint8_t tag = 0x02;
    const auto klk = zigbee_hmac_mmo(base_tclk, &tag, 1);
    const auto nonce = make_zigbee_nonce(src_ieee_le, aps_frame_counter, ccm_sec);
    std::vector<uint8_t> cipher;
    std::array<uint8_t, 4> mic{};
    zigbee_ccm_encrypt(klk, nonce, hdr.data(), hdr.size(), body.data(), body.size(), cipher, mic);
    hdr[sec_off] = wire_sec;
    hdr.insert(hdr.end(), cipher.begin(), cipher.end());
    hdr.insert(hdr.end(), mic.begin(), mic.end());
    return hdr;
}

inline bool verify_aps_key_hash(const std::array<uint8_t, 16>& key, const uint8_t* expected16) {
    if (!expected16) return false;
    const uint8_t tag = 0x03;
    const auto actual = zigbee_hmac_mmo(key, &tag, 1);
    return std::memcmp(actual.data(), expected16, 16) == 0;
}

inline std::vector<uint8_t> build_aps_verify_key_confirm(uint8_t aps_counter,
                                                         uint64_t partner_ieee_le,
                                                         const std::array<uint8_t, 16>& /*key_to_confirm*/,
                                                         const std::array<uint8_t, 16>& /*tclk*/,
                                                         uint32_t /*aps_frame_counter*/,
                                                         uint8_t status = 0x00,
                                                         uint8_t key_type = 0x04) {
    // Zigbee PRO / BDB Confirm-Key (0x10): APS FCF=0x01 (no APS sec, protected by NWK sec)
    // Body: [Cmd=0x10, Status(1), KeyType(1)=0x04(TCLK), DestinationAddress(8)]
    std::vector<uint8_t> out{0x01, aps_counter, 0x10, status, key_type};
    write_le64(out, partner_ieee_le);
    return out;
}

// ---------------- ZCL Decoded Event ----------------

struct ZclAttrUpdate {
    uint16_t cluster_id = 0;
    uint8_t endpoint = 1;
    std::string key;
    bool is_bool = false;
    bool is_num = false;
    bool is_str = false;
    bool bool_val = false;
    double num_val = 0.0;
    std::string str_val;
};

// Advance cursor over a ZCL attribute value of `type` and optionally parse simple string/scalar.
inline bool skip_or_read_zcl_value(const uint8_t* p,
                                   size_t len,
                                   size_t& off,
                                   uint8_t type,
                                   int64_t& int_out,
                                   uint64_t& uint_out,
                                   bool& bool_out,
                                   std::string& str_out) {
    int_out = 0;
    uint_out = 0;
    bool_out = false;
    str_out.clear();

    if (type == 0x10) { // BOOLEAN
        if (off + 1 > len) return false;
        bool_out = (p[off++] != 0);
        uint_out = bool_out ? 1 : 0;
        int_out = bool_out ? 1 : 0;
        return true;
    }
    if (type == 0x08 || type == 0x18 || type == 0x20 || type == 0x30) { // uint8/enum8/bitmap8
        if (off + 1 > len) return false;
        uint_out = p[off++];
        int_out = static_cast<int64_t>(uint_out);
        return true;
    }
    if (type == 0x28) { // int8
        if (off + 1 > len) return false;
        int_out = static_cast<int8_t>(p[off++]);
        return true;
    }
    if (type == 0x09 || type == 0x19 || type == 0x21 || type == 0x31) { // uint16/enum16/bitmap16/cluster
        if (off + 2 > len) return false;
        uint_out = read_le16(p + off);
        int_out = static_cast<int64_t>(uint_out);
        off += 2;
        return true;
    }
    if (type == 0x29) { // int16
        if (off + 2 > len) return false;
        int_out = static_cast<int16_t>(read_le16(p + off));
        off += 2;
        return true;
    }
    if (type == 0x22) { // uint24
        if (off + 3 > len) return false;
        uint_out = p[off] | (static_cast<uint64_t>(p[off + 1]) << 8) | (static_cast<uint64_t>(p[off + 2]) << 16);
        int_out = static_cast<int64_t>(uint_out);
        off += 3;
        return true;
    }
    if (type == 0x0A || type == 0x1A || type == 0x23 || type == 0xE2) { // uint32 / UTC time
        if (off + 4 > len) return false;
        uint_out = read_le32(p + off);
        int_out = static_cast<int64_t>(uint_out);
        off += 4;
        return true;
    }
    if (type == 0x2B) { // int32
        if (off + 4 > len) return false;
        int_out = static_cast<int32_t>(read_le32(p + off));
        off += 4;
        return true;
    }
    if (type == 0x25) { // uint48
        if (off + 6 > len) return false;
        for (int i = 0; i < 6; ++i) uint_out |= static_cast<uint64_t>(p[off + i]) << (i * 8);
        off += 6;
        return true;
    }
    if (type == 0xF0) { // IEEE addr (8 bytes)
        if (off + 8 > len) return false;
        uint_out = read_le64(p + off);
        off += 8;
        return true;
    }
    if (type == 0x42 || type == 0x41) { // Char string / Octet string
        if (off >= len) return false;
        uint8_t sl = p[off++];
        if (sl == 0xFF) return true;
        if (off + sl > len) return false;
        if (type == 0x42) str_out.assign(reinterpret_cast<const char*>(p + off), sl);
        off += sl;
        return true;
    }
    if (type == 0x43 || type == 0x44) { // Long string
        if (off + 2 > len) return false;
        uint16_t sl = read_le16(p + off);
        off += 2;
        if (sl == 0xFFFF) return true;
        if (off + sl > len) return false;
        off += sl;
        return true;
    }
    return false;
}

// Aqara Wireless Mini Switch T1 omits both FCC0 and Multistate Input from
// its simple descriptor. Only opt in by model, never by its editable name.
inline bool is_aqara_t1_button(const std::string& model) {
    return model == "lumi.remote.b1acn02" || model == "WXKG13LM";
}

inline std::vector<uint8_t> aqara_event_mode_write(uint8_t tsn) {
    // EP1, FCC0, manufacturer 0x115F, Write Attributes, mode (0x0009) uint8 = 1.
    return {0x14, 0x5F, 0x11, tsn, 0x02, 0x09, 0x00, 0x20, 0x01};
}

inline const char* aqara_button_action(uint64_t value) {
    static constexpr const char* presses[] = {
        "hold", "single", "double", "triple", "quadruple", "quintuple", "many"
    };
    if (value < 7) return presses[value];
    return value == 255 ? "release" : nullptr;
}

inline std::vector<ZclAttrUpdate> decode_zcl_frame(uint16_t cluster_id,
                                                   uint8_t src_ep,
                                                   const std::vector<uint8_t>& payload,
                                                   uint8_t& out_cmd_id,
                                                   uint8_t& out_tsn,
                                                   bool& out_cluster_specific,
                                                   bool aqara_t1 = false) {
    std::vector<ZclAttrUpdate> updates;
    if (payload.size() < 3) return updates;
    const uint8_t fc = payload[0];
    const bool mfg_spec = (fc & 0x04) != 0;
    out_cluster_specific = (fc & 0x03) == 0x01;
    size_t off = 1 + (mfg_spec ? 2 : 0);
    if (off + 2 > payload.size()) return updates;
    out_tsn = payload[off++];
    out_cmd_id = payload[off++];

    if (out_cluster_specific) {
        if (cluster_id == 0x0006) {
            ZclAttrUpdate u{cluster_id, src_ep, "action", false, false, true, false, 0.0, ""};
            if (out_cmd_id == 0x00) u.str_val = "off";
            else if (out_cmd_id == 0x01) u.str_val = "on";
            else if (out_cmd_id == 0x02) u.str_val = "toggle";
            if (!u.str_val.empty()) updates.push_back(std::move(u));
        } else if (cluster_id == 0x0500 && out_cmd_id == 0x00 && off + 2 <= payload.size()) {
            const uint16_t zstatus = read_le16(payload.data() + off);
            const bool alarm = (zstatus & 0x0003) != 0;
            const bool tamper = (zstatus & 0x0004) != 0;
            const bool low_bat = (zstatus & 0x0008) != 0;
            updates.push_back(ZclAttrUpdate{cluster_id, src_ep, "alarm", true, false, false, alarm, 0.0, ""});
            updates.push_back(ZclAttrUpdate{cluster_id, src_ep, "contact", true, false, false, !alarm, 0.0, ""});
            if (tamper) updates.push_back(ZclAttrUpdate{cluster_id, src_ep, "tamper", true, false, false, true, 0.0, ""});
            if (low_bat) updates.push_back(ZclAttrUpdate{cluster_id, src_ep, "battery_low", true, false, false, true, 0.0, ""});
        } else if (cluster_id == 0xEF00 && (out_cmd_id == 0x01 || out_cmd_id == 0x02 || out_cmd_id == 0x05 || out_cmd_id == 0x06)) {
            // Tuya MCU protocol: 2-byte seq + repeated [dp_id(1), dp_type(1), len_be(2), val(len)]
            if (off + 2 <= payload.size()) {
                off += 2; // seq
                while (off + 4 <= payload.size()) {
                    const uint8_t dp_id = payload[off];
                    const uint8_t dp_type = payload[off + 1];
                    const uint16_t dp_len = static_cast<uint16_t>((static_cast<uint16_t>(payload[off + 2]) << 8) | payload[off + 3]);
                    off += 4;
                    if (off + dp_len > payload.size()) break;
                    const uint8_t* dp_val = payload.data() + off;
                    off += dp_len;
                    auto parse_be32 = [&](int& val_out) -> bool {
                        if (dp_len == 4) {
                            uint32_t u = (static_cast<uint32_t>(dp_val[0]) << 24) |
                                         (static_cast<uint32_t>(dp_val[1]) << 16) |
                                         (static_cast<uint32_t>(dp_val[2]) << 8) |
                                         static_cast<uint32_t>(dp_val[3]);
                            val_out = static_cast<int32_t>(u);
                            return true;
                        }
                        if (dp_len == 2) {
                            int16_t v = static_cast<int16_t>((static_cast<uint16_t>(dp_val[0]) << 8) | dp_val[1]);
                            val_out = v;
                            return true;
                        }
                        return false;
                    };
                    auto norm_tuya_temp = [](int raw) -> double {
                        if (raw >= 500 || raw <= -500) return static_cast<double>(raw) / 100.0;
                        if (raw >= 50 || raw <= -50) return static_cast<double>(raw) / 10.0;
                        return static_cast<double>(raw);
                    };
                    if (dp_type == 1 && dp_len >= 1) { // Bool
                        const bool b = (dp_val[0] != 0);
                        if (dp_id == 1) {
                            updates.push_back({cluster_id, src_ep, "on", true, false, false, b, 0.0, ""});
                            updates.push_back({cluster_id, src_ep, "hvac_mode", false, false, true, false, 0.0, b ? "heat" : "off"});
                        }
                    } else if (dp_type == 2) { // Value (int32 BE)
                        int raw = 0;
                        if (parse_be32(raw)) {
                            if (dp_id == 2 || dp_id == 16 || dp_id == 102) {
                                updates.push_back({cluster_id, src_ep, "target_temp", false, true, false, false, norm_tuya_temp(raw), ""});
                            } else if (dp_id == 3 || dp_id == 24 || dp_id == 103) {
                                updates.push_back({cluster_id, src_ep, "temperature", false, true, false, false, norm_tuya_temp(raw), ""});
                            } else if ((dp_id == 15 || dp_id == 21 || dp_id == 35) && raw >= 0 && raw <= 100) {
                                updates.push_back({cluster_id, src_ep, "battery", false, true, false, false, static_cast<double>(raw), ""});
                            }
                        }
                    } else if (dp_type == 4 && dp_len >= 1) { // Enum
                        const uint8_t ev = dp_val[0];
                        if (dp_id == 2 || dp_id == 4) {
                            const char* mode = (ev == 0) ? "auto" : (ev == 1 ? "heat" : "off");
                            updates.push_back({cluster_id, src_ep, "hvac_mode", false, false, true, false, 0.0, mode});
                        }
                    }
                }
            }
        }
        return updates;
    }

    // Foundation commands: ReadAttributesRsp(0x01) or ReportAttributes(0x0A)
    if (out_cmd_id != 0x01 && out_cmd_id != 0x0A) return updates;
    while (off + 3 <= payload.size()) {
        const uint16_t attr_id = read_le16(payload.data() + off);
        off += 2;
        if (out_cmd_id == 0x01) {
            const uint8_t status = payload[off++];
            if (status != 0x00) continue;
            if (off >= payload.size()) break;
        }
        const uint8_t dtype = payload[off++];
        int64_t iv = 0;
        uint64_t uv = 0;
        bool bv = false;
        std::string sv;
        if (!skip_or_read_zcl_value(payload.data(), payload.size(), off, dtype, iv, uv, bv, sv)) break;

        if (cluster_id == 0x0000) {
            if (attr_id == 0x0004 && !sv.empty()) updates.push_back({cluster_id, src_ep, "manufacturer", false, false, true, false, 0.0, sv});
            if (attr_id == 0x0005 && !sv.empty()) updates.push_back({cluster_id, src_ep, "model", false, false, true, false, 0.0, sv});
        } else if (cluster_id == 0x0001) {
            if (attr_id == 0x0021) updates.push_back({cluster_id, src_ep, "battery", false, true, false, false, static_cast<double>(uv) * 0.5, ""});
            if (attr_id == 0x0020) updates.push_back({cluster_id, src_ep, "battery_voltage", false, true, false, false, static_cast<double>(uv) * 0.1, ""});
        } else if (aqara_t1 && cluster_id == 0x0012 && src_ep == 1 && attr_id == 0x0055 &&
                   (fc & 0x03) == 0 && out_cmd_id == 0x0A &&
                   (dtype == 0x20 || dtype == 0x21 || dtype == 0x30 || dtype == 0x31)) {
            // Only live PresentValue reports. A Read Attributes response may be stale.
            if (const char* action = aqara_button_action(uv))
                updates.push_back({cluster_id, src_ep, "action", false, false, true, false, 0.0, action});
        } else if (cluster_id == 0x0006 && attr_id == 0x0000) {
            updates.push_back({cluster_id, src_ep, "on", true, false, false, bv, 0.0, ""});
        } else if (cluster_id == 0x0008 && attr_id == 0x0000) {
            const double pct = std::clamp(static_cast<double>(uv) * 100.0 / 254.0, 0.0, 100.0);
            updates.push_back({cluster_id, src_ep, "brightness", false, true, false, false, pct, ""});
        } else if (cluster_id == 0x0201) {
            if (attr_id == 0x0000 && iv != static_cast<int16_t>(0x8000)) {
                updates.push_back({cluster_id, src_ep, "temperature", false, true, false, false, static_cast<double>(iv) / 100.0, ""});
            } else if (attr_id == 0x0012 && iv != static_cast<int16_t>(0x8000)) {
                updates.push_back({cluster_id, src_ep, "target_temp", false, true, false, false, static_cast<double>(iv) / 100.0, ""});
            } else if (attr_id == 0x0011 && iv != static_cast<int16_t>(0x8000)) {
                updates.push_back({cluster_id, src_ep, "cool_setpoint", false, true, false, false, static_cast<double>(iv) / 100.0, ""});
            } else if (attr_id == 0x001C) {
                const char* m = (uv == 0) ? "off" : (uv == 1 ? "auto" : (uv == 3 ? "cool" : "heat"));
                updates.push_back({cluster_id, src_ep, "hvac_mode", false, false, true, false, 0.0, m});
            } else if (attr_id == 0x0029) {
                updates.push_back({cluster_id, src_ep, "hvac_running", true, false, false, (uv & 0x03u) != 0, 0.0, ""});
            }
        } else if (cluster_id == 0x0300 && attr_id == 0x0007) {
            updates.push_back({cluster_id, src_ep, "color_temp", false, true, false, false, static_cast<double>(uv), ""});
        } else if (cluster_id == 0x0400 && attr_id == 0x0000) {
            const double lux = (uv > 0) ? std::pow(10.0, (static_cast<double>(uv) - 1.0) / 10000.0) : 0.0;
            updates.push_back({cluster_id, src_ep, "illuminance", false, true, false, false, lux, ""});
        } else if (cluster_id == 0x0402 && attr_id == 0x0000 && iv != static_cast<int16_t>(0x8000)) {
            updates.push_back({cluster_id, src_ep, "temperature", false, true, false, false, static_cast<double>(iv) / 100.0, ""});
        } else if (cluster_id == 0x0403 && attr_id == 0x0000) {
            updates.push_back({cluster_id, src_ep, "pressure", false, true, false, false, static_cast<double>(iv), ""});
        } else if (cluster_id == 0x0405 && attr_id == 0x0000 && uv != 0xFFFF) {
            updates.push_back({cluster_id, src_ep, "humidity", false, true, false, false, static_cast<double>(uv) / 100.0, ""});
        } else if (cluster_id == 0x0406 && attr_id == 0x0000) {
            updates.push_back({cluster_id, src_ep, "occupancy", true, false, false, (uv & 1u) != 0, 0.0, ""});
        } else if (cluster_id == 0x0500 && attr_id == 0x0002) {
            updates.push_back({cluster_id, src_ep, "alarm", true, false, false, (uv & 3u) != 0, 0.0, ""});
        } else if (cluster_id == 0x0B04) {
            if (attr_id == 0x050B) updates.push_back({cluster_id, src_ep, "power", false, true, false, false, static_cast<double>(iv), ""});
            if (attr_id == 0x0505) updates.push_back({cluster_id, src_ep, "voltage", false, true, false, false, static_cast<double>(uv), ""});
            if (attr_id == 0x0508) updates.push_back({cluster_id, src_ep, "current", false, true, false, false, static_cast<double>(uv) / 1000.0, ""});
        }
    }
    return updates;
}

// ---------------- Thermostat & Addressing Helpers ----------------

inline bool is_valid_device_short_addr(uint16_t short_addr) {
    return short_addr != 0x0000 && short_addr < 0xFFF8;
}

inline bool ascii_icontains(std::string_view haystack, std::string_view needle) {
    if (needle.empty()) return true;
    auto it = std::search(
        haystack.begin(), haystack.end(),
        needle.begin(), needle.end(),
        [](char a, char b) {
            return std::tolower(static_cast<unsigned char>(a)) ==
                   std::tolower(static_cast<unsigned char>(b));
        });
    return it != haystack.end();
}

inline bool is_yndx_00518_device(std::string_view model,
                                 std::string_view manufacturer = {},
                                 std::string_view name = {}) {
    (void)manufacturer;
    return ascii_icontains(model, "YNDX-00518") ||
           ascii_icontains(model, "YNDX00518") ||
           ascii_icontains(name, "YNDX-00518") ||
           ascii_icontains(name, "YNDX00518");
}

// Only supersede earlier writes for the same property. A sleeping valve
// may still be waiting for its mode change when a new setpoint arrives.
enum class PendingWrite : uint8_t { Other, Setpoint, Mode, AqaraEventMode, RejoinResponse };

template <typename Queue>
void replace_pending_write(Queue& queue, uint64_t ieee, PendingWrite kind) {
    if (kind == PendingWrite::Other) return;
    queue.erase(std::remove_if(queue.begin(), queue.end(), [&](const auto& entry) {
        return entry.dst_ieee == ieee && !entry.is_assoc_rsp && entry.kind == kind;
    }), queue.end());
}

inline bool valid_hvac_mode(int value) {
    return value == 0 || value == 1 || value == 3 || value == 4;
}

inline double normalize_thermostat_target_temp(int value, bool is_yndx_00518) {
    const double max_c = is_yndx_00518 ? 30.0 : 45.0;
    const double raw_c = (value >= 50 && value <= 450)
        ? (static_cast<double>(value) / 10.0)
        : static_cast<double>(value);
    return std::clamp(raw_c, 5.0, max_c);
}

inline std::vector<uint8_t> build_zcl_write_thermostat_limits_payload(int16_t min_centi = 500,
                                                                      int16_t max_centi = 3000) {
    std::vector<uint8_t> pl{0x15, 0x00, 0x29};
    write_le16(pl, static_cast<uint16_t>(min_centi));
    pl.push_back(0x16);
    pl.push_back(0x00);
    pl.push_back(0x29);
    write_le16(pl, static_cast<uint16_t>(max_centi));
    return pl;
}

inline std::vector<uint8_t> build_zcl_write_thermostat_setpoint_payload(double temp_c) {
    const int16_t cc = static_cast<int16_t>(std::llround(temp_c * 100.0));
    std::vector<uint8_t> pl{0x12, 0x00, 0x29};
    write_le16(pl, static_cast<uint16_t>(cc));
    return pl;
}

inline std::vector<uint8_t> build_zcl_configure_reporting_thermostat_payload() {
    std::vector<uint8_t> pl;
    // 0x0000 LocalTemperature: int16 (0x29), min=10s, max=1800s, change=10 (0.10C)
    pl.push_back(0x00);
    write_le16(pl, 0x0000);
    pl.push_back(0x29);
    write_le16(pl, 10);
    write_le16(pl, 1800);
    write_le16(pl, 10);

    // 0x0012 OccupiedHeatingSetpoint: int16 (0x29), min=1s, max=1800s, change=10 (0.10C)
    pl.push_back(0x00);
    write_le16(pl, 0x0012);
    pl.push_back(0x29);
    write_le16(pl, 1);
    write_le16(pl, 1800);
    write_le16(pl, 10);

    // 0x001C SystemMode: enum8 (0x30), min=1s, max=3600s (discrete)
    pl.push_back(0x00);
    write_le16(pl, 0x001C);
    pl.push_back(0x30);
    write_le16(pl, 1);
    write_le16(pl, 3600);
    return pl;
}

} // namespace openstation::zigbee
