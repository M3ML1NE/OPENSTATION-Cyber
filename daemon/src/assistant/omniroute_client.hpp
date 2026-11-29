#pragma once

// Omniroute (OpenAI-compatible) one-call client + Wyoming TTS client.
// Наш форк: ассистент ходит прямо с колонки на omniroute-прокси на неттопе,
// TTS берёт из wyoming-piper (nettop :10200). Замена Gemini Live.

#include "utils/json_min.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace openstation {

struct OmniToolCall {
    std::string name;
    std::string args_json;
};

struct OmniReply {
    bool ok = false;
    std::string error;
    std::string text;
    std::vector<OmniToolCall> tool_calls;
};

// pcm16k: монозапись вопроса (может быть пустой); user_text: текстовый ввод (может быть пустым).
// prior_msgs: готовые сообщения для второго раунда (результаты tool-вызовов).
OmniReply omniroute_chat(const std::string& base_url, const std::string& model,
                         const std::string& system_prompt,
                         const std::vector<int16_t>& pcm16k,
                         const std::string& user_text,
                         const json::Value& prior_msgs,
                         int max_tokens, int timeout_ms = 120000,
                         const std::string& api_key = "");

json::Value omniroute_list_models(const std::string& base_url,
                                  const std::string& api_key = "",
                                  int timeout_ms = 8000);

// Wyoming TTS: возвращает mono PCM указанного голоса; out_rate = частота синтеза (обычно 22050).
std::vector<int16_t> wyoming_tts_synthesize(const std::string& host, int port,
                                            const std::string& voice,
                                            const std::string& text,
                                            int* out_rate, int timeout_ms = 20000);

} // namespace openstation
