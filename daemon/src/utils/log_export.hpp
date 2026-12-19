#pragma once

#include "utils/text.hpp"
#include <algorithm>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace openstation::log_export {

constexpr size_t kBytes = 1024 * 1024;

// Capture the handle and the end offset together under the logger lock. Rotation
// may rename or unlink a file while we read it, but never changes our snapshot.
struct Snapshot {
    std::unique_ptr<FILE, decltype(&std::fclose)> file{nullptr, &std::fclose};
    long end = 0;

    explicit Snapshot(FILE* fp = nullptr) : file(fp, &std::fclose) {
        if (fp && std::fseek(fp, 0, SEEK_END) == 0) end = std::max(0L, std::ftell(fp));
    }

    std::string tail(size_t limit) const {
        if (!limit || !end) return {};
        const auto count = std::min(static_cast<size_t>(end), limit + 1);
        const long offset = end - static_cast<long>(count);
        if (std::fseek(file.get(), offset, SEEK_SET) != 0) return {};
        std::string text(count, '\0');
        text.resize(std::fread(text.data(), 1, count, file.get()));
        if (offset > 0 || count > limit) {
            const auto nl = text.find('\n');
            if (nl == std::string::npos) return {};
            text.erase(0, nl + 1);
        }
        // A crash or interrupted write can leave a partial final record.
        const auto nl = text.rfind('\n');
        if (nl == std::string::npos) return {};
        text.resize(nl + 1);
        return text;
    }
};

// Logger emits "HH:MM:SS.mmm [I] Tag: message". A continuation has no
// reliable sensitivity marker of its own, so only export framed records.
inline size_t message_start(std::string_view line) {
    constexpr std::string_view pattern = "00:00:00.000";
    if (line.size() < 20 || line.substr(12, 2) != " [" || line.substr(15, 2) != "] " ||
        (line[14] != 'I' && line[14] != 'E' && line[14] != 'W')) return 0;
    for (size_t i = 0; i < pattern.size(); ++i) {
        if (pattern[i] == '0' ? line[i] < '0' || line[i] > '9' : line[i] != pattern[i]) return 0;
    }
    const auto tag = line.find(": ", 17);
    if (tag <= 17 || tag >= 64) return 0;
    for (char c : line.substr(17, tag - 17)) {
        if (!(c >= 'A' && c <= 'Z') && !(c >= 'a' && c <= 'z') &&
            !(c >= '0' && c <= '9') && c != '-' && c != '_') return 0;
    }
    return tag + 2;
}

// Hide the whole payload, including any tool arguments. A log is still private:
// addresses, device names and other free-form messages may remain.
inline bool private_message(const std::string& line) {
    std::string lower = line;
    for (char& ch : lower) if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    for (const char* marker : {"authorization", "bearer ", "cookie", "token", "password",
                              "passwd", "secret", "api_key", "api-key", "apikey", "key=",
                              "aiza", "sk-", "oauth", "client_id", "location:", "toolcall", "args=", "query=", "ssid",
                              "://", "transcript:", "user text", "user_text", "prompt="}) {
        if (lower.find(marker) != std::string::npos) return true;
    }
    return false;
}

inline std::vector<uint8_t> format(const std::string& version, const std::string& raw) {
    const std::string header = "OpenStation Max " + utf8_prefix(version, 64) +
        " | openstationd.log | UTF-8 | 1048576 bytes\n"
        "# Latest complete records, oldest first. Sensitive entries may be hidden.\n";
    const std::string footer = "# End of log. Unused space below is padding.\n";
    std::vector<uint8_t> out(kBytes);
    std::copy(header.begin(), header.end(), out.begin());
    size_t pos = kBytes;
    // Traverse newest first so a replaced byte or redacted record never
    // displaces the most recent event. The final output is chronological.
    size_t end = raw.rfind('\n');
    while (end != std::string::npos && end > 0) {
        const auto prev = raw.rfind('\n', end - 1);
        const size_t start = prev == std::string::npos ? 0 : prev + 1;
        std::string line = raw.substr(start, end - start);
        end = prev;
        const auto start_of_message = message_start(line);
        if (!start_of_message) continue;
        if (private_message(line)) line.replace(start_of_message, std::string::npos, "[redacted]");
        for (char& ch : line) if (static_cast<unsigned char>(ch) < 32 && ch != '\t') ch = ' ';
        if (!utf8_is_valid(line)) line = utf8_sanitize(line);
        if (header.size() + line.size() + 1 + footer.size() > pos) break;
        out[--pos] = '\n';
        pos -= line.size();
        std::copy(line.begin(), line.end(), out.begin() + pos);
    }
    const size_t used = kBytes - pos;
    if (used) std::memmove(out.data() + header.size(), out.data() + pos, used);
    std::copy(footer.begin(), footer.end(), out.begin() + header.size() + used);
    const size_t free_start = header.size() + used + footer.size();
    std::fill(out.begin() + free_start, out.end(), ' ');
    for (auto i = free_start + 127; i < kBytes; i += 128) out[i] = '\n';
    out.back() = '\n';
    return out;
}

} // namespace openstation::log_export
