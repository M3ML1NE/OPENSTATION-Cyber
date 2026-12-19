#pragma once
#include "assistant/quick_commands.hpp"
#include "config.hpp"
#include "assistant/cloud_chat.hpp"
#include "net/http_client.hpp"
#include <algorithm>
#include <charconv>
#include <string>
#include <string_view>

namespace openstation::local_voice {
enum class Kind { Unknown, Media, Volume, Timer, Remaining, CancelTimer, ZigbeeOn, ZigbeeOff,
                  Library, Remember, Time, Invalid, Scene };
struct Intent {
    Kind kind = Kind::Unknown;
    int number = 0;
    std::string text;
    QuickAction media;
    Intent(Kind k = Kind::Unknown, int n = 0, std::string s = {}, QuickAction q = {})
        : kind(k), number(n), text(std::move(s)), media(std::move(q)) {}
};
inline std::string_view clean(std::string_view s) {
    auto begin = s.find_first_not_of(" ,\t\r\n");
    if (begin == s.npos) return {};
    s.remove_prefix(begin);
    s = s.substr(0, s.find_last_not_of(" .!?,\r\n\t")+1);
    return s;
}
inline std::string_view strip_name(std::string_view s, std::string_view name) {
    s = clean(s);
    if (!name.empty() && s.substr(0,name.size()) == name &&
        (s.size() == name.size() || s[name.size()] == ' ' || s[name.size()] == ','))
        return clean(s.substr(name.size()));
    return s;
}
inline int number(std::string_view s) {
    if (s == "ноль" || s == "0") return 0;
    if (s == "одна") return 1;
    if (s == "сто") return 100;
    constexpr std::string_view tens[]{"шестьдесят","семьдесят","восемьдесят","девяносто"};
    for (int i=0; i<4; ++i) {
        auto rest = s;
        if (take_prefix(rest,tens[i])) {
            if (rest.empty()) return 60+10*i;
            if (!take_prefix(rest," ")) return -1;
            const int n = quick_duration_number(rest);
            return n > 0 && n < 10 ? 60+10*i+n : -1;
        }
    }
    int n = quick_duration_number(s);
    return n > 0 ? n : -1;
}
inline int duration(std::string_view s) {
    if (s == "полчаса") return 1800;
    if (s == "полторы минуты") return 90;
    if (s == "полтора часа") return 5400;
    if (s == "минуту" || s == "минута") return 60;
    if (s == "час") return 3600;
    int unit = 0;
    if (take_suffix(s," секунд") || take_suffix(s," секунды") || take_suffix(s," секунду") || take_suffix(s," секунда")) unit=1;
    else if (take_suffix(s," минут") || take_suffix(s," минуты") || take_suffix(s," минуту") || take_suffix(s," минута")) unit=60;
    else if (take_suffix(s," часов") || take_suffix(s," часа") || take_suffix(s," час")) unit=3600;
    if (!unit) return -1;
    const int n = number(s);
    return n > 0 && n <= 86400/unit ? n*unit : -1;
}

// Arguments are normalized to lower case by the ASR/text entry point.
// Only exact, bounded commands may operate hardware. No partial ASR hypotheses.
inline Intent parse(std::string_view text, std::string_view name = {}) {
    auto s = strip_name(text, name);
    if (s.empty()) return {};
    if (s == "который час" || s == "сколько времени" || s == "сколько сейчас времени") return {Kind::Time};
    if (s == "сколько осталось" || s == "сколько осталось на таймере" || s == "сколько осталось до таймера")
        return {Kind::Remaining};
    if (s == "отмени таймер" || s == "отмени последний таймер" || s == "выключи таймер" ||
        s == "останови таймер" || s == "сбрось таймер") return {Kind::CancelTimer};
    auto q = s;
    if (take_prefix(q,"поставь таймер ") || take_prefix(q,"таймер ") ||
        take_prefix(q,"заведи таймер ") || take_prefix(q,"установи таймер ")) {
        take_prefix(q,"на ");
        const int seconds = duration(q);
        return seconds > 0 ? Intent{Kind::Timer,seconds} : Intent{Kind::Invalid,0,"Уточните длительность таймера."};
    }
    q = s;
    if (take_prefix(q,"громкость ") || take_prefix(q,"поставь громкость ") ||
        take_prefix(q,"установи громкость ") || take_prefix(q,"сделай громкость ")) {
        take_prefix(q,"на ");
        if (!take_suffix(q," процентов") && !take_suffix(q," процента") && !take_suffix(q," процент")) take_suffix(q,"%");
        const int pct = number(clean(q));
        return pct >= 0 && pct <= 100 ? Intent{Kind::Volume,pct} : Intent{Kind::Invalid,0,"Назовите громкость от 0 до 100 процентов."};
    }
    q = s;
    if (take_prefix(q,"запомни ") || take_prefix(q,"запомни,")) {
        q = clean(q);
        return !q.empty() && q.size() <= 240 ? Intent{Kind::Remember,0,std::string(q)} :
            Intent{Kind::Invalid,0,"Продиктуйте одну короткую заметку."};
    }
    for (auto prefix : {"включи местную музыку","включи мою музыку","включи музыку с колонки",
                        "включи локальную музыку","включи музыку с диска","включи из библиотеки"}) {
        q=s;
        if (take_prefix(q,prefix) && (q.empty() || q.front()==' '))
            return {Kind::Library,0,std::string(clean(q))};
    }
    q = s;
    if (take_prefix(q,"запусти сценарий ") || take_prefix(q,"включи сценарий ") || take_prefix(q,"сценарий ")) {
        q = clean(q);
        if (!q.empty() && q.size()<=80) return {Kind::Scene,1,std::string(q)};
    }
    if (s=="я дома" || s=="спокойной ночи" || s=="кино") return {Kind::Scene,0,std::string(s)};
    auto action = quick_command_from_transcript(s);
    if (action.command != QuickCommand::None) return {Kind::Media,0,{},action};
    q = s;
    const bool on = take_prefix(q,"включи ");
    if ((on || take_prefix(q,"выключи ")) && !q.empty() && q.size() <= 120)
        return {on ? Kind::ZigbeeOn : Kind::ZigbeeOff,0,std::string(q)};
    return {};
}

inline bool uses_internet(QuickCommand command) {
    return command == QuickCommand::YouTube || command == QuickCommand::YouTubeSearch ||
        command == QuickCommand::RadioPlay || command == QuickCommand::RadioNext || command == QuickCommand::RadioPrev;
}

// A configured PC is an explicit private IPv4 address and TCP port. We construct
// the only supported path here, rather than accepting arbitrary URLs or redirects.
inline bool valid_pc(const std::string& value) {
    std::string_view rest(value);
    int parts[5]{};
    for (int i=0;i<5;++i) {
        auto pos = i == 4 ? rest.size() : rest.find(i==3 ? ':' : '.');
        if (pos == rest.npos || !pos || pos>5 || (pos>1 && rest.front()=='0')) return false;
        auto r = std::from_chars(rest.data(), rest.data()+pos, parts[i]);
        if (r.ec != std::errc{} || r.ptr != rest.data()+pos || parts[i]<0 ||
            parts[i] > (i == 4 ? 65535 : 255)) return false;
        if (i<4) rest.remove_prefix(pos+1);
    }
    return parts[4] > 0 && (parts[0]==10 || (parts[0]==192 && parts[1]==168) ||
        (parts[0]==172 && parts[1]>=16 && parts[1]<=31));
}
inline json::Value chat_body(const AssistantConfig& cfg, const std::string& text) {
    using json::Value;
    auto body=Value::make_obj();
    const bool hosted = cfg.routing == "cloud";
    body["model"]=Value::make_str(hosted ? cfg.cloud_model : cfg.pc_model);
    body["stream"]=Value::make_bool(false);
    const bool openai = hosted && cfg.cloud_provider == "openai";
    body[openai ? "max_completion_tokens" : "max_tokens"]=Value::make_int(hosted ? 1024 : 320);
    auto messages=Value::make_arr();
    auto add=[&](const std::string& role,const std::string& content){
        auto m=Value::make_obj();
        m["role"]=Value::make_str(role);
        m["content"]=Value::make_str(content);
        messages.push(std::move(m));
    };
    add("system","Тебя зовут "+cfg.name+". Ответь по-русски кратко. Ты не управляешь устройствами и не имеешь инструментов.");
    add("user",text);
    body["messages"]=std::move(messages);
    return body;
}
inline bool make_chat_request(const AssistantConfig& cfg, const std::string& text, HttpClientRequest& req) {
    req = HttpClientRequest{};
    if (cfg.routing == "cloud") {
        req.url = cloud_chat::endpoint(cfg.cloud_provider, cfg.cloud_workspace);
        if (req.url.empty() || cfg.cloud_model.empty() || !cloud_chat::valid_key(cfg.cloud_api_key))
            return false;
        req.headers["Authorization"] = "Bearer " + cfg.cloud_api_key;
    } else if (cfg.routing == "pc" && valid_pc(cfg.pc_address) && !cfg.pc_model.empty()) {
        req.url = "http://" + cfg.pc_address + "/v1/chat/completions";
    } else return false;
    req.method = "POST";
    req.headers["Content-Type"] = "application/json";
    req.body = chat_body(cfg, text).dump(-1);
    req.timeout_ms = 30000;
    req.max_redirects = 0;
    req.max_body_bytes = 64*1024;
    return true;
}
inline std::string chat_answer(const json::Value& reply) {
    auto choices=reply.get("choices");
    if (!choices || !choices->is_arr() || choices->arr_val.empty()) return {};
    auto message=choices->arr_val.front().get("message");
    if (!message || !message->get("content")) return {};
    auto answer=message->get("content")->as_str();
    utf8_truncate(answer,3200);
    return answer;
}
} // namespace openstation::local_voice
