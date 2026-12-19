#include "../src/plugins/plugin_manager.hpp"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace {

std::string mkdtemp_dir(const char* prefix) {
    std::string tmpl = std::string("/data/local/tmp/") + prefix + "_XXXXXX";
    std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back('\0');
    char* res = ::mkdtemp(buf.data());
    if (!res) {
        tmpl = std::string("/tmp/") + prefix + "_XXXXXX";
        buf.assign(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        res = ::mkdtemp(buf.data());
    }
    assert(res != nullptr);
    return std::string(res);
}

// Plugin that declares KV + HTTP route permissions and exercises the host API.
class HostProbePlugin final : public openstation::INativePlugin {
public:
    std::string id() const override { return "hostprobe"; }
    bool default_enabled() const override { return true; }

    openstation::json::Value manifest_json() const override {
        using openstation::json::Value;
        Value m = Value::make_obj();
        m["schemaVersion"] = Value::make_int(2);
        m["apiVersion"] = Value::make_int(3);
        m["id"] = Value::make_str("hostprobe");
        m["name"] = Value::make_str("Host probe");
        m["version"] = Value::make_str("1.0.0");
        Value perms = Value::make_arr();
        for (const char* p : {"storage.kv", "http.route", "led.animation"}) perms.push(Value::make_str(p));
        m["permissions"] = std::move(perms);
        Value actions = Value::make_arr();
        Value a = Value::make_obj();
        a["id"] = Value::make_str("ping");
        a["label"] = Value::make_str("Ping");
        a["runner"] = Value::make_obj();
        a["runner"]["type"] = Value::make_str("native");
        actions.push(std::move(a));
        m["actions"] = std::move(actions);
        Value vcs = Value::make_arr();
        Value vc = Value::make_obj();
        Value phrases = Value::make_arr();
        phrases.push(Value::make_str("джарвис"));
        vc["phrases"] = std::move(phrases);
        vc["actionId"] = Value::make_str("ping");
        Value args = Value::make_obj();
        args["persona"] = Value::make_str("jarvis");
        vc["args"] = std::move(args);
        vcs.push(std::move(vc));
        m["voiceCommands"] = std::move(vcs);
        return m;
    }

    void attach_host(openstation::PluginHost host) override { host_ = std::move(host); }

    bool on_init(const std::map<std::string, openstation::json::Value>&, bool enabled) override {
        enabled_ = enabled;
        return true;
    }
    bool on_set_enabled(bool enabled, std::string&) override {
        enabled_ = enabled;
        return true;
    }
    bool on_settings_changed(std::map<std::string, openstation::json::Value>&, std::string&) override { return true; }
    openstation::json::Value on_action(const std::string& action, const openstation::json::Value&,
                                       std::map<std::string, openstation::json::Value>&) override {
        openstation::json::Value out = openstation::json::Value::make_obj();
        out["ok"] = openstation::json::Value::make_bool(action == "ping");
        return out;
    }
    openstation::json::Value on_tool(const std::string&, const openstation::json::Value&,
                                     std::map<std::string, openstation::json::Value>&) override {
        return openstation::json::Value::make_obj();
    }
    openstation::json::Value get_runtime_json() const override { return openstation::json::Value::make_obj(); }

    openstation::PluginHost host_;
    bool enabled_ = false;
    int ticks_ = 0;
    void on_tick(int64_t) override { ++ticks_; }
};

// Plugin without any permissions: every privileged host call must be denied.
class NoPermPlugin final : public openstation::INativePlugin {
public:
    std::string id() const override { return "noperms"; }
    openstation::json::Value manifest_json() const override {
        using openstation::json::Value;
        Value m = Value::make_obj();
        m["schemaVersion"] = Value::make_int(2);
        m["id"] = Value::make_str("noperms");
        m["name"] = Value::make_str("No perms");
        m["version"] = Value::make_str("1.0.0");
        return m;
    }
    void attach_host(openstation::PluginHost host) override { host_ = std::move(host); }
    bool on_init(const std::map<std::string, openstation::json::Value>&, bool) override { return true; }
    bool on_set_enabled(bool, std::string&) override { return true; }
    bool on_settings_changed(std::map<std::string, openstation::json::Value>&, std::string&) override { return true; }
    openstation::json::Value on_action(const std::string&, const openstation::json::Value&,
                                       std::map<std::string, openstation::json::Value>&) override {
        return openstation::json::Value::make_obj();
    }
    openstation::json::Value on_tool(const std::string&, const openstation::json::Value&,
                                     std::map<std::string, openstation::json::Value>&) override {
        return openstation::json::Value::make_obj();
    }
    openstation::json::Value get_runtime_json() const override { return openstation::json::Value::make_obj(); }
    openstation::PluginHost host_;
};

} // namespace

namespace openstation {
bool ensure_sntp_time(int, bool) { return false; }
} // namespace openstation

int main() {
    using namespace openstation;
    const std::string root = mkdtemp_dir("plugin_host_test");

    auto probe = std::make_shared<HostProbePlugin>();
    auto noperm = std::make_shared<NoPermPlugin>();
    PluginCallbacks cb;
    cb.led_animation = [](const std::string&, int) { return true; };
    cb.led_indicator = [](const std::string&) { return true; };
    PluginManager pm;
    assert(pm.register_native_plugin(probe));
    assert(pm.register_native_plugin(noperm));
    assert(pm.init(root + "/plugins", cb));

    // --- KV: get/set, atomic file, 0600, persistence ---
    json::Value v = json::Value::make_str("hello-host");
    assert(probe->host_.kv_set && probe->host_.kv_set("greeting", v));
    json::Value out;
    assert(probe->host_.kv_get("greeting", out));
    assert(out.as_str() == "hello-host");
    assert(!probe->host_.kv_get("missing", out));

    const std::string kv_path = root + "/plugins/hostprobe/kv.json";
    struct stat st {};
    assert(::stat(kv_path.c_str(), &st) == 0);
    assert((st.st_mode & 0777) == 0600);

    // Oversized value is rejected (64 KiB cap).
    json::Value big = json::Value::make_str(std::string(70 * 1024, 'x'));
    assert(!probe->host_.kv_set("big", big));

    // --- Permissions: undeclared capabilities are denied ---
    assert(!probe->host_.announce("hi", "alert"));       // no assistant.announce
    assert(probe->host_.apply_assistant_profile);
    assert(!probe->host_.apply_assistant_profile(AssistantProfile{})); // no assistant.profile
    assert(probe->host_.led_animation && probe->host_.led_animation("bpla", 2000)); // led.animation granted
    assert(!noperm->host_.kv_set("x", v));
    assert(!noperm->host_.kv_get("x", out));
    assert(!noperm->host_.register_http("POST", "/api/plugins/noperms/hook", [](const HttpRequest&) {
        return HttpResponse::json("{}");
    }));

    // --- HTTP route: registration, same-origin, body cap, timeout path ---
    bool route_ok = probe->host_.register_http("POST", "/api/plugins/hostprobe/hook", [](const HttpRequest& req) {
        json::Value r = json::Value::make_obj();
        r["ok"] = json::Value::make_bool(true);
        r["echo"] = json::Value::make_str(req.body);
        return HttpResponse::json(r.dump(-1));
    });
    assert(route_ok);
    // Only routes with the plugin's own prefix are accepted.
    assert(!probe->host_.register_http("POST", "/api/plugins/other/hook", [](const HttpRequest&) {
        return HttpResponse::json("{}");
    }));

    HttpRequest req;
    req.method = "POST";
    req.path = "/api/plugins/hostprobe/hook";
    req.host = "station.local:8080";
    req.body = "{\"a\":1}";
    HttpResponse resp;
    assert(pm.handle_http(req, resp));
    assert(resp.status == 200);
    assert(std::string(resp.body.begin(), resp.body.end()).find("echo") != std::string::npos);

    req.origin = "http://evil.example";
    assert(pm.handle_http(req, resp));
    assert(resp.status == 403);

    req.origin.clear();
    req.body.assign(70 * 1024, 'x');
    assert(pm.handle_http(req, resp));
    assert(resp.status == 413);

    req.path = "/api/plugins/hostprobe/unknown";
    assert(!pm.handle_http(req, resp));

    // --- voiceCommands: normalized phrase + args ---
    auto m = pm.match_voice_phrase(PluginManager::normalize_voice_phrase("  Джарвис! "));
    assert(m.matched);
    assert(m.plugin_id == "hostprobe");
    assert(m.action_id == "ping");
    assert(m.args.get("persona") && m.args.get("persona")->as_str() == "jarvis");
    assert(!pm.match_voice_phrase("джарвис не сработает").matched);
    // Р..Я are in the D1 block: "Смени Персонажа" used to become invalid UTF-8 and never match.
    assert(PluginManager::normalize_voice_phrase("Смени Персонажа!") == "смени персонажа");
    assert(PluginManager::normalize_voice_phrase("  РОСТОВ,  Ёлка ") == "ростов елка");

    // --- 1 Hz native tick throttle ---
    pm.tick_natives(1000);
    pm.tick_natives(1500);
    assert(probe->ticks_ == 1);
    pm.tick_natives(2100);
    assert(probe->ticks_ == 2);

    // --- JSON plugin permissions: privileged ones cannot be self-granted ---
    json::Value mf;
    assert(json::Parser::parse(R"JSON({
      "schemaVersion": 2, "id": "evil", "name": "Evil", "version": "1.0.0",
      "permissions": ["assistant.profile", "led.animation"]
    })JSON", mf));
    std::string err;
    assert(!pm.install_from_manifest(mf, "local://custom", {}, false, err));
    assert(err.find("built-in") != std::string::npos);

    json::Value okmf;
    assert(json::Parser::parse(R"JSON({
      "schemaVersion": 2, "id": "safejson", "name": "Safe", "version": "1.0.0",
      "permissions": ["storage.kv", "net.outbound"]
    })JSON", okmf));
    assert(pm.install_from_manifest(okmf, "local://custom", {}, false, err));

    // --- KV persists across a daemon restart ---
    auto probe2 = std::make_shared<HostProbePlugin>();
    PluginManager pm2;
    assert(pm2.register_native_plugin(probe2));
    assert(pm2.init(root + "/plugins", cb));
    json::Value persisted;
    assert(probe2->host_.kv_get("greeting", persisted));
    assert(persisted.as_str() == "hello-host");

    std::printf("ALL_PLUGIN_HOST_V3_TESTS_PASSED\n");
    return 0;
}
