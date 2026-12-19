#pragma once
#include <algorithm>
#include <string>
#include <string_view>

namespace openstation::cloud_chat {
// No user-defined URLs. Workspace is a single DNS label followed by a region.
inline std::string endpoint(std::string_view provider, const std::string& workspace) {
    if (provider == "deepseek") return "https://api.deepseek.com/chat/completions";
    if (provider == "glm") return "https://api.z.ai/api/paas/v4/chat/completions";
    if (provider == "openai") return "https://api.openai.com/v1/chat/completions";
    if (provider != "qwen") return {};
    auto dot = workspace.find('.');
    if (dot == 0 || dot > 63 || workspace.front() == '-' || workspace[dot-1] == '-') return {};
    for (size_t i = 0; i < dot; ++i) {
        char c = workspace[i];
        if (!(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9') && c != '-') return {};
    }
    const auto region = workspace.substr(dot + 1);
    if (region != "ap-southeast-1" && region != "cn-beijing" && region != "cn-hongkong" &&
        region != "us-east-1" && region != "ap-northeast-1") return {};
    return "https://" + workspace + ".maas.aliyuncs.com/compatible-mode/v1/chat/completions";
}

inline bool valid_key(std::string_view key) {
    return !key.empty() && key.size() <= 512 && std::all_of(key.begin(), key.end(),
        [](unsigned char ch) { return ch >= 33 && ch <= 126; });
}
} // namespace openstation::cloud_chat
