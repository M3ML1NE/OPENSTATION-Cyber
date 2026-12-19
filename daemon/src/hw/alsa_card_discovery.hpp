#pragma once

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <optional>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace openstation::hw {

struct AlsaCardInfo {
    int index = -1;
    std::string id;
    std::string name;
};

struct AlsaPcmEntry {
    int card = -1;
    int device = -1;
    std::string name;
    bool has_playback = false;
    bool has_capture = false;

    std::string dev_path(bool capture) const {
        return "/dev/snd/pcmC" + std::to_string(card) + "D" + std::to_string(device) +
               (capture ? "c" : "p");
    }
};

struct AlsaPcmOpenCandidate {
    std::string dev_path;
    std::string port_name;
};

inline std::string ascii_lower(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

inline std::string ascii_trim(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n' || s.back() == '\0')) {
        s.pop_back();
    }
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n' || s[i] == '\0')) {
        ++i;
    }
    if (i > 0) s.erase(0, i);
    return s;
}

inline bool contains_ci(const std::string& haystack, const char* needle) {
    if (!needle || !*needle) return false;
    return ascii_lower(haystack).find(ascii_lower(needle)) != std::string::npos;
}

inline bool is_loopback_card_id(const std::string& id) {
    return contains_ci(id, "loopback") || contains_ci(id, "aloop");
}

inline std::vector<AlsaCardInfo> parse_asound_cards(const std::string& text) {
    std::vector<AlsaCardInfo> out;
    std::istringstream iss(text);
    std::string line;
    while (std::getline(iss, line)) {
        const size_t lb = line.find('[');
        const size_t rb = (lb != std::string::npos) ? line.find(']', lb + 1) : std::string::npos;
        if (lb == std::string::npos || rb == std::string::npos) continue;

        std::string idx_str = ascii_trim(line.substr(0, lb));
        if (idx_str.empty()) continue;
        bool all_digits = true;
        for (char c : idx_str) {
            if (!std::isdigit(static_cast<unsigned char>(c))) {
                all_digits = false;
                break;
            }
        }
        if (!all_digits) continue;

        AlsaCardInfo info;
        info.index = std::atoi(idx_str.c_str());
        info.id = ascii_trim(line.substr(lb + 1, rb - lb - 1));
        const size_t colon = line.find(':', rb + 1);
        if (colon != std::string::npos) {
            info.name = ascii_trim(line.substr(colon + 1));
        }
        out.push_back(std::move(info));
    }
    return out;
}

inline bool is_preferred_amlogic_card(const AlsaCardInfo& c) {
    if (is_loopback_card_id(c.id) || is_loopback_card_id(c.name)) return false;
    return contains_ci(c.id, "AMLAUGESOUND") || contains_ci(c.id, "AUGESOUND") ||
           contains_ci(c.name, "AUGESOUND") || contains_ci(c.id, "AMLMESON") ||
           contains_ci(c.id, "MESON");
}

/**
 * Finds the primary real audio hardware card, ignoring virtual ALSA Loopback cards.
 * Returns std::nullopt when only Loopback (or no card) is registered.
 */
inline std::optional<AlsaCardInfo> find_primary_hw_card(const std::vector<AlsaCardInfo>& cards) {
    for (const auto& c : cards) {
        if (is_preferred_amlogic_card(c)) return c;
    }
    for (const auto& c : cards) {
        if (!is_loopback_card_id(c.id) && !is_loopback_card_id(c.name)) {
            return c;
        }
    }
    return std::nullopt;
}

inline std::string format_cards_summary(const std::vector<AlsaCardInfo>& cards) {
    if (cards.empty()) return "none";
    std::string out;
    for (size_t i = 0; i < cards.size(); ++i) {
        if (i > 0) out += ",";
        out += std::to_string(cards[i].index);
        out += ":";
        out += cards[i].id.empty() ? "?" : cards[i].id;
    }
    return out;
}

inline std::vector<AlsaPcmEntry> parse_asound_pcm(const std::string& text) {
    std::vector<AlsaPcmEntry> out;
    std::istringstream iss(text);
    std::string line;
    while (std::getline(iss, line)) {
        const size_t dash = line.find('-');
        const size_t colon = (dash != std::string::npos) ? line.find(':', dash + 1) : std::string::npos;
        if (dash == std::string::npos || colon == std::string::npos || dash > colon) continue;

        const std::string c_str = ascii_trim(line.substr(0, dash));
        const std::string d_str = ascii_trim(line.substr(dash + 1, colon - dash - 1));
        if (c_str.empty() || d_str.empty()) continue;
        auto is_num = [](const std::string& s) {
            return !s.empty() && std::all_of(s.begin(), s.end(), [](unsigned char ch) {
                return std::isdigit(ch) != 0;
            });
        };
        if (!is_num(c_str) || !is_num(d_str)) continue;

        AlsaPcmEntry entry;
        entry.card = std::atoi(c_str.c_str());
        entry.device = std::atoi(d_str.c_str());

        const size_t name_end = line.find(':', colon + 1);
        if (name_end != std::string::npos) {
            entry.name = ascii_trim(line.substr(colon + 1, name_end - colon - 1));
        } else {
            entry.name = ascii_trim(line.substr(colon + 1));
        }
        const std::string low = ascii_lower(line);
        entry.has_playback = (low.find(": playback") != std::string::npos);
        entry.has_capture = (low.find(": capture") != std::string::npos);
        out.push_back(std::move(entry));
    }
    return out;
}

inline void push_unique_candidate(std::vector<AlsaPcmOpenCandidate>& dst,
                                  const std::string& path,
                                  const std::string& port_name) {
    for (const auto& existing : dst) {
        if (existing.dev_path == path) return;
    }
    dst.push_back(AlsaPcmOpenCandidate{path, port_name});
}

inline std::vector<AlsaPcmOpenCandidate> select_capture_pcm_candidates(
    const std::vector<AlsaPcmEntry>& entries, int hw_card, int force_device = -1) {
    std::vector<AlsaPcmOpenCandidate> out;
    if (hw_card < 0) return out;

    struct Ranked {
        int rank;
        int device;
        AlsaPcmOpenCandidate cand;
    };
    std::vector<Ranked> ranked;
    for (const auto& e : entries) {
        if (e.card != hw_card || !e.has_capture) continue;
        const bool is_hdmi = contains_ci(e.name, "hdmi") || contains_ci(e.name, "i2s2hdmi");
        const bool is_spdif = contains_ci(e.name, "spdif");
        int rank = 3;
        if (force_device >= 0 && e.device == force_device && !is_hdmi && !is_spdif) {
            rank = -1;
        } else if (contains_ci(e.name, "pdm") && !is_hdmi && !is_spdif) {
            rank = 0;
        } else if ((contains_ci(e.name, "tdm") || contains_ci(e.name, "i2s") ||
                    contains_ci(e.name, "tlv320") || contains_ci(e.name, "es7210") ||
                    contains_ci(e.name, "multicodec")) &&
                   !is_hdmi && !is_spdif) {
            rank = 1;
        } else if (!is_hdmi && !is_spdif) {
            rank = 2;
        } else {
            rank = 9; // Skip HDMI/SPDIF capture unless explicitly needed elsewhere
        }
        if (rank <= 2) {
            ranked.push_back(Ranked{rank, e.device, AlsaPcmOpenCandidate{e.dev_path(true), e.name}});
        }
    }
    std::stable_sort(ranked.begin(), ranked.end(), [](const Ranked& a, const Ranked& b) {
        if (a.rank != b.rank) return a.rank < b.rank;
        return a.device < b.device;
    });
    if (force_device >= 0 && ranked.empty()) {
        push_unique_candidate(out, "/dev/snd/pcmC" + std::to_string(hw_card) + "D" +
                                  std::to_string(force_device) + "c", "forced");
    }
    for (const auto& r : ranked) {
        push_unique_candidate(out, r.cand.dev_path, r.cand.port_name);
    }

    // Backstops for the discovered hardware card if /proc/asound/pcm omitted a node.
    if (force_device >= 0) {
        push_unique_candidate(out, "/dev/snd/pcmC" + std::to_string(hw_card) + "D" +
                                  std::to_string(force_device) + "c", "forced-fallback");
    }
    push_unique_candidate(out, "/dev/snd/pcmC" + std::to_string(hw_card) + "D1c", "fallback-pdm");
    push_unique_candidate(out, "/dev/snd/pcmC" + std::to_string(hw_card) + "D0c", "fallback-tdm");
    return out;
}

inline std::vector<AlsaPcmOpenCandidate> select_playback_pcm_candidates(
    const std::vector<AlsaPcmEntry>& entries, int hw_card, bool prefer_hdmi = false) {
    std::vector<AlsaPcmOpenCandidate> out;
    if (hw_card < 0) return out;

    struct Ranked {
        int rank;
        int device;
        AlsaPcmOpenCandidate cand;
    };
    std::vector<Ranked> ranked;
    for (const auto& e : entries) {
        if (e.card != hw_card || !e.has_playback) continue;
        const bool is_hdmi = contains_ci(e.name, "hdmi") || contains_ci(e.name, "i2s2hdmi");
        const bool is_spdif = contains_ci(e.name, "spdif");
        const bool is_spk = (contains_ci(e.name, "tdm") || contains_ci(e.name, "i2s") ||
                             contains_ci(e.name, "sy6045") || contains_ci(e.name, "tas58") ||
                             contains_ci(e.name, "pcm1774") || contains_ci(e.name, "es8156") ||
                             contains_ci(e.name, "multicodec")) &&
                            !is_hdmi && !is_spdif;
        int rank = 4;
        if (prefer_hdmi) {
            if (is_hdmi) rank = 0;
            else if (is_spk) rank = 1;
            else if (!is_spdif) rank = 2;
            else rank = 3;
        } else {
            if (is_spk) rank = 0;
            else if (!is_hdmi && !is_spdif) rank = 1;
            else if (is_spdif) rank = 2;
            else rank = 3;
        }
        ranked.push_back(Ranked{rank, e.device, AlsaPcmOpenCandidate{e.dev_path(false), e.name}});
    }
    std::stable_sort(ranked.begin(), ranked.end(), [](const Ranked& a, const Ranked& b) {
        if (a.rank != b.rank) return a.rank < b.rank;
        return a.device < b.device;
    });
    for (const auto& r : ranked) {
        push_unique_candidate(out, r.cand.dev_path, r.cand.port_name);
    }

    if (prefer_hdmi) {
        push_unique_candidate(out, "/dev/snd/pcmC" + std::to_string(hw_card) + "D3p", "fallback-hdmi");
    }
    push_unique_candidate(out, "/dev/snd/pcmC" + std::to_string(hw_card) + "D0p", "fallback-tdm");
    return out;
}

inline std::string extract_amlogic_dt_id_from_blob(const std::string& blob) {
    const char* key = "androidboot.hardware.amlogic_dt_id=";
    const size_t pos = blob.find(key);
    if (pos == std::string::npos) return "";
    size_t cur = pos + std::strlen(key);
    std::string out;
    while (cur < blob.size() && out.size() < 64) {
        const char ch = blob[cur];
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '\0' || ch == '"' || ch == ';') {
            break;
        }
        out.push_back(ch);
        ++cur;
    }
    return out;
}

inline std::string parse_i2c_audio_codec_tag(const std::string& modalias) {
    const std::string low = ascii_lower(modalias);
    static const char* kCodecs[] = {
        "sy6045s", "tas5825m", "tas5805m", "es8156", "pcm1774", "es7210", "tlv320adc3101"
    };
    for (const char* c : kCodecs) {
        if (low.find(c) != std::string::npos) return c;
    }
    return "";
}

inline std::string read_text_bounded(const char* path, size_t max_bytes = 32768) {
    std::string out;
    if (!path) return out;
    FILE* f = std::fopen(path, "rb");
    if (!f) return out;
    char buf[1024];
    while (out.size() < max_bytes) {
        size_t want = std::min(sizeof(buf), max_bytes - out.size());
        size_t n = std::fread(buf, 1, want, f);
        if (n == 0) break;
        out.append(buf, n);
    }
    std::fclose(f);
    return out;
}

struct LiveAsoundProbe {
    std::vector<AlsaCardInfo> cards;
    std::optional<AlsaCardInfo> hw_card;
    std::vector<AlsaPcmEntry> pcm_entries;
    std::string cards_summary;

    int hw_card_index() const { return hw_card ? hw_card->index : -1; }
    bool has_hw_card() const { return hw_card.has_value(); }
};

inline LiveAsoundProbe probe_live_asound(
    const char* cards_path = "/proc/asound/cards",
    const char* pcm_path = "/proc/asound/pcm") {
    LiveAsoundProbe p;
    p.cards = parse_asound_cards(read_text_bounded(cards_path, 16384));
    p.hw_card = find_primary_hw_card(p.cards);
    p.cards_summary = format_cards_summary(p.cards);
    p.pcm_entries = parse_asound_pcm(read_text_bounded(pcm_path, 16384));
    return p;
}

inline bool hw_pcm_capture_or_playback_node_exists(const LiveAsoundProbe& probe) {
    if (!probe.hw_card) return false;
    const int card = probe.hw_card->index;
    const auto cap_cands = select_capture_pcm_candidates(probe.pcm_entries, card);
    for (const auto& c : cap_cands) {
        if (::access(c.dev_path.c_str(), F_OK) == 0) return true;
    }
    const auto play_cands = select_playback_pcm_candidates(probe.pcm_entries, card, false);
    for (const auto& c : play_cands) {
        if (::access(c.dev_path.c_str(), F_OK) == 0) return true;
    }
    return false;
}

inline std::string scan_sysfs_i2c_audio_codecs(const char* i2c_dir = "/sys/bus/i2c/devices") {
    DIR* dir = ::opendir(i2c_dir);
    if (!dir) return "";
    std::vector<std::string> found;
    while (struct dirent* ent = ::readdir(dir)) {
        if (ent->d_name[0] == '.') continue;
        std::string dev_dir = std::string(i2c_dir) + "/" + ent->d_name;
        std::string mod_path = dev_dir + "/modalias";
        std::string modalias = ascii_trim(read_text_bounded(mod_path.c_str(), 256));
        if (modalias.empty()) {
            std::string name_path = dev_dir + "/name";
            modalias = ascii_trim(read_text_bounded(name_path.c_str(), 256));
        }
        std::string tag = parse_i2c_audio_codec_tag(modalias);
        if (!tag.empty()) {
            struct stat drv_st {};
            const bool bound = (::lstat((dev_dir + "/driver").c_str(), &drv_st) == 0);
            std::string entry = std::string(ent->d_name) + ":" + tag + (bound ? "" : "(no-drv)");
            if (std::find(found.begin(), found.end(), entry) == found.end()) {
                found.push_back(std::move(entry));
            }
        }
    }
    ::closedir(dir);
    std::sort(found.begin(), found.end());
    std::string out;
    for (size_t i = 0; i < found.size(); ++i) {
        if (i > 0) out += ",";
        out += found[i];
    }
    return out;
}

} // namespace openstation::hw
