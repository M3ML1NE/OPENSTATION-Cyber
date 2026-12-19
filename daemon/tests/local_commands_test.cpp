#include "assistant/local_commands.hpp"
#include <cassert>
#include <cstdio>
#include <unistd.h>

int main() {
    using namespace openstation;
    using namespace openstation::local_voice;
    const auto timer = parse("алиса, поставь таймер на пять минут!", "алиса");
    assert(timer.kind == Kind::Timer && timer.number == 300);
    assert(parse("таймер на 25 часов").kind == Kind::Invalid);
    assert(parse("таймер на ноль секунд").kind == Kind::Invalid);
    assert(parse("сколько осталось на таймере").kind == Kind::Remaining);
    assert(parse("отмени таймер").kind == Kind::CancelTimer);
    assert(parse("громкость двадцать пять процентов").number == 25);
    assert(parse("громкость 0%").kind == Kind::Volume);
    assert(parse("громкость сто").number == 100);
    assert(parse("громкость 101").kind == Kind::Invalid);
    assert(parse("выключи лампу").kind == Kind::ZigbeeOff);
    assert(parse("не выключи лампу").kind == Kind::Unknown);
    assert(parse("включи музыку с колонки").kind == Kind::Library);
    assert(parse("включи из библиотеки кино").text == "кино");
    assert(parse("запомни я люблю зелёный чай").text == "я люблю зелёный чай");
    assert(parse("какая погода завтра").kind == Kind::Unknown);
    for (auto phrase : {"сделай потише","сделай тише","следующий трек"})
        assert(parse(phrase).kind == Kind::Media);
    for (auto addr : {"10.0.0.5:8080","192.168.1.8:1234","172.31.0.8:65535"}) assert(valid_pc(addr));
    for (auto addr : {"example.org:8080","172.32.0.1:8080","192.168.1.8:1234/","192.168.1.8:0",
                      "127.0.0.1:80","10.0.0.1:65536","10.256.0.1:8080"}) assert(!valid_pc(addr));
    DaemonConfig c;
    c.assistant.memory_notes = {"note_only"};
    c.assistant.gemini_api_key = "private_key";
    c.assistant.pc_model = "test_model";
    const auto body = chat_body(c.assistant,"привет").dump(-1);
    assert(body.find("test_model") != body.npos && body.find("привет") != body.npos);
    assert(body.find("note_only") == body.npos && body.find("private_key") == body.npos);
    {
        DaemonConfig test;
        auto& a = test.assistant;
        a.routing="cloud";
        a.cloud_model="test-model";
        a.cloud_api_key="test-key";
        a.gemini_api_key="other-key";
        a.memory_notes={"private-note"};
        HttpClientRequest req;
        assert(make_chat_request(a,"привет",req));
        assert(req.url=="https://api.deepseek.com/chat/completions" && req.verify_tls && req.max_redirects==0);
        assert(req.headers.at("Authorization")=="Bearer test-key" && req.method=="POST");
        for (auto v:{"private-note","other-key","test-key"}) assert(req.body.find(v)==body.npos);
        assert(req.body.find("test-model")!=body.npos);
        json::Value update;
        assert(json::Parser::parse(R"({"assistant":{"cloudProvider":"glm"}})",update));
        test.from_json(update);
        assert(a.cloud_api_key.empty() && !make_chat_request(a,"hi",req));
        a.cloud_api_key="test-key";
        assert(make_chat_request(a,"hi",req) && req.url=="https://api.z.ai/api/paas/v4/chat/completions");
        a.cloud_provider="qwen";
        for (auto v:{"","foo","a.b.cn-beijing","foo@bar.cn-beijing","/test.cn-beijing","x.example"}) {
            a.cloud_workspace=v;
            assert(!make_chat_request(a,"hi",req));
        }
        a.cloud_workspace="ws-test.ap-southeast-1";
        assert(make_chat_request(a,"hi",req) && req.url=="https://ws-test.ap-southeast-1.maas.aliyuncs.com/compatible-mode/v1/chat/completions");
        a.cloud_provider="openai";
        assert(make_chat_request(a,"hi",req) && req.body.find("max_completion_tokens")!=body.npos);
        a.cloud_api_key="bad\r\nvalue";
        assert(!make_chat_request(a,"hi",req));
        a.cloud_api_key="test-key";
        a.routing="pc"; a.pc_model="local"; a.pc_address="192.168.1.12:8000";
        assert(make_chat_request(a,"hi",req) && !req.headers.count("Authorization"));
        a.routing="live";
        assert(!make_chat_request(a,"hi",req));
        assert(json::Parser::parse(R"({"assistant":{"clearCloudKey":true}})",update));
        test.from_json(update);
        assert(a.cloud_api_key.empty());
    }
    json::Value reply;
    assert(chat_answer(reply).empty());
    assert(json::Parser::parse(R"({"choices":[{"message":{"content":"Привет!"}}]})",reply));
    assert(chat_answer(reply) == "Привет!");
    assert(c.change_listener("create","Маша"));
    assert(c.assistant.memory_notes.empty() && c.to_json().dump(-1).find("note_only")==body.npos);
    assert(!c.change_listener("delete","Общий"));
    assert(!c.change_listener("create","Маша"));
    c.assistant.voice_name="Kore";
    c.assistant.memory_notes={"вторая заметка"};
    c.assistant.routing="hybrid";
    c.path="listener_test_"+std::to_string(getpid())+".json";
    assert(c.save());
    DaemonConfig d;
    d.path=c.path;
    bool ok=d.load();
    std::remove(c.path.c_str());
    assert(ok && d.assistant.listener=="Маша" && d.assistant.routing=="live");
    assert(d.change_listener("select","Общий") && d.assistant.memory_notes.at(0)=="note_only");
    assert(d.change_listener("select","Маша") && d.assistant.memory_notes.at(0)=="вторая заметка");
    assert(d.assistant.voice_name=="Kore");
    assert(d.change_listener("select","Общий") && d.change_listener("delete","Маша"));
    assert(!d.change_listener("select","Маша"));
}
