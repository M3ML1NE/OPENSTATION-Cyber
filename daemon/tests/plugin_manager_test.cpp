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

void write_raw_file(const std::string& path, const std::string& content) {
    FILE* f = std::fopen(path.c_str(), "wb");
    assert(f != nullptr);
    assert(std::fwrite(content.data(), 1, content.size(), f) == content.size());
    std::fclose(f);
}

class StubNativePlugin final : public openstation::INativePlugin {
public:
    std::string id() const override { return "dsp"; }
    bool default_enabled() const override { return true; }

    openstation::json::Value manifest_json() const override {
        using openstation::json::Value;
        Value m = Value::make_obj();
        m["schemaVersion"] = Value::make_int(2);
        m["id"] = Value::make_str("dsp");
        m["name"] = Value::make_str("DSP Audio Studio");
        m["version"] = Value::make_str("2.0.0");
        m["uiMode"] = Value::make_str("dsp");
        Value ss = Value::make_arr();
        Value p = Value::make_obj();
        p["key"] = Value::make_str("preset");
        p["type"] = Value::make_str("string");
        p["default"] = Value::make_str("studio");
        ss.push(std::move(p));
        m["settingsSchema"] = std::move(ss);
        Value acts = Value::make_arr();
        Value a = Value::make_obj();
        a["id"] = Value::make_str("ping");
        a["label"] = Value::make_str("Ping");
        a["runner"] = Value::make_obj();
        a["runner"]["type"] = Value::make_str("native");
        acts.push(std::move(a));
        m["actions"] = std::move(acts);
        Value tools = Value::make_arr();
        Value t = Value::make_obj();
        t["name"] = Value::make_str("plugin_dsp");
        t["description"] = Value::make_str("Control DSP");
        t["runner"] = Value::make_obj();
        t["runner"]["type"] = Value::make_str("native");
        tools.push(std::move(t));
        m["tools"] = std::move(tools);
        return m;
    }

    bool on_init(const std::map<std::string, openstation::json::Value>& settings, bool enabled) override {
        init_calls++;
        last_enabled = enabled;
        auto it = settings.find("preset");
        if (it != settings.end()) last_preset = it->second.as_str();
        return true;
    }

    bool on_set_enabled(bool enabled, std::string&) override {
        toggle_calls++;
        last_enabled = enabled;
        return true;
    }

    bool on_settings_changed(std::map<std::string, openstation::json::Value>& io_settings, std::string&) override {
        auto it = io_settings.find("preset");
        if (it != io_settings.end()) last_preset = it->second.as_str();
        io_settings["normalized"] = openstation::json::Value::make_bool(true);
        return true;
    }

    openstation::json::Value on_action(const std::string& action_id,
                                       const openstation::json::Value&,
                                       std::map<std::string, openstation::json::Value>& io_settings) override {
        openstation::json::Value out = openstation::json::Value::make_obj();
        out["ok"] = openstation::json::Value::make_bool(action_id == "ping");
        io_settings["acted"] = openstation::json::Value::make_bool(true);
        return out;
    }

    openstation::json::Value on_tool(const std::string&,
                                     const openstation::json::Value& args,
                                     std::map<std::string, openstation::json::Value>& io_settings) override {
        if (const auto* p = args.get("preset"); p && p->is_str()) {
            last_preset = p->as_str();
            io_settings["preset"] = *p;
        }
        openstation::json::Value out = openstation::json::Value::make_obj();
        out["ok"] = openstation::json::Value::make_bool(true);
        out["preset"] = openstation::json::Value::make_str(last_preset);
        return out;
    }

    openstation::json::Value get_runtime_json() const override {
        openstation::json::Value rt = openstation::json::Value::make_obj();
        rt["enabled"] = openstation::json::Value::make_bool(last_enabled);
        rt["preset"] = openstation::json::Value::make_str(last_preset);
        return rt;
    }

    int init_calls = 0;
    int toggle_calls = 0;
    bool last_enabled = false;
    std::string last_preset = "studio";
};

} // namespace

namespace openstation {
bool ensure_sntp_time(int, bool) { return false; }
} // namespace openstation

int main() {
    using namespace openstation;
    const std::string root = mkdtemp_dir("plugin_v2_test");

    // 1. Validation & template substitution safety
    assert(PluginManager::is_valid_plugin_id("dsp"));
    assert(PluginManager::is_valid_plugin_id("p1_test"));
    assert(!PluginManager::is_valid_plugin_id("../evil"));
    assert(!PluginManager::is_valid_plugin_id("Upper"));
    assert(PluginManager::is_legacy_removed_plugin_id("cinema-ambilight"));
    assert(PluginManager::is_legacy_removed_plugin_id("wol-pc"));
    assert(!PluginManager::is_legacy_removed_plugin_id("dsp"));
    assert(PluginManager::is_valid_rel_path("run.sh"));
    assert(!PluginManager::is_valid_rel_path("../secret"));

    {
        json::Value args = json::Value::make_obj();
        args["text"] = json::Value::make_str("Привет \"мир\"\nстрока2");
        args["q"] = json::Value::make_str("a b&c");
        std::map<std::string, json::Value> settings;
        settings["tok"] = json::Value::make_str("abc");

        const std::string js = PluginManager::render_template(
            "{\"t\":\"{{args.text}}\",\"k\":\"{{settings.tok|none}}\"}", args, settings, 2);
        json::Value parsed;
        assert(json::Parser::parse(js, parsed));
        assert(parsed["t"].as_str() == "Привет \"мир\"\nстрока2");
        assert(parsed["k"].as_str() == "abc");

        const std::string u = PluginManager::render_template(
            "{{settings.base}}send?q={{args.q}}&m={{args.miss|def}}",
            args,
            {{"base", json::Value::make_str("https://api.example.test/")}},
            1);
        assert(u == "https://api.example.test/send?q=a+b%26c&m=def");
    }

    // 2. Native plugin registration + automatic purge of all 5 legacy v1 marketplace plugins
    {
        const std::string pm_dir = root + "/pm_migrate";
        ::mkdir(pm_dir.c_str(), 0755);
        ::mkdir((pm_dir + "/installed").c_str(), 0755);
        ::mkdir((pm_dir + "/installed/wol-pc").c_str(), 0755);
        ::mkdir((pm_dir + "/installed/crypto-rates").c_str(), 0755);
        write_raw_file(pm_dir + "/catalog_cache.json", "{\"plugins\":[]}\n");
        write_raw_file(pm_dir + "/installed/wol-pc/plugin.json", "{\"id\":\"wol-pc\",\"name\":\"WoL\",\"version\":\"1.0.0\"}\n");
        write_raw_file(pm_dir + "/installed/crypto-rates/plugin.json", "{\"id\":\"crypto-rates\",\"name\":\"Rates\",\"version\":\"1.0.0\"}\n");
        write_raw_file(pm_dir + "/state.json",
                       R"JSON({"schemaVersion":1,"installed":[{"id":"wol-pc","enabled":true},{"id":"crypto-rates","enabled":true}]})JSON");

        auto stub = std::make_shared<StubNativePlugin>();
        int changed = 0;
        PluginCallbacks cb;
        cb.on_plugins_changed = [&]() { ++changed; };

        PluginManager pm;
        assert(pm.register_native_plugin(stub));
        assert(!pm.register_native_plugin(stub)); // duplicate ID blocked
        assert(pm.init(pm_dir, cb));

        // Legacy artifacts must be removed
        assert(::access((pm_dir + "/catalog_cache.json").c_str(), F_OK) != 0);
        assert(::access((pm_dir + "/installed/wol-pc").c_str(), F_OK) != 0);
        assert(::access((pm_dir + "/installed/crypto-rates").c_str(), F_OK) != 0);

        auto list_j = pm.get_plugins_json();
        assert(list_j["schemaVersion"].as_int() == 2);
        assert(list_j["installedCount"].as_int() == 1);
        assert(list_j["enabledCount"].as_int() == 1);
        assert(list_j["plugins"].arr_val[0]["id"].as_str() == "dsp");
        assert(list_j["plugins"].arr_val[0]["builtin"].as_bool(false));
        assert(stub->init_calls == 1);
        assert(pm.has_tool("plugin_dsp"));

        // Builtin cannot be uninstalled
        std::string err;
        assert(!pm.uninstall("dsp", err));

        // Legacy plugin manifests cannot be installed
        json::Value leg_mf;
        assert(json::Parser::parse(R"JSON({"id":"telegram-notifier","name":"TG","version":"1.0.0"})JSON", leg_mf));
        assert(!pm.install_from_manifest(leg_mf, "local://custom", {}, false, err));

        // Native settings normalization, action & tool persistence
        json::Value ns = json::Value::make_obj();
        ns["preset"] = json::Value::make_str("club");
        assert(pm.update_settings("dsp", ns, err));
        assert(stub->last_preset == "club");
        auto pj = pm.get_plugin_json("dsp");
        assert(pj["settings"]["normalized"].as_bool(false));

        auto ares = pm.run_action("dsp", "ping", json::Value::make_obj());
        assert(ares["ok"].as_bool(false));

        json::Value targs = json::Value::make_obj();
        targs["preset"] = json::Value::make_str("night");
        auto tres = pm.execute_tool("plugin_dsp", targs);
        assert(tres["ok"].as_bool(false));
        assert(stub->last_preset == "night");

        // Disable hides tool cleanly and persists across restart
        assert(pm.set_enabled("dsp", false, err));
        assert(!pm.has_tool("plugin_dsp"));
        assert(pm.get_assistant_tool_decls().arr_val.empty());
        assert(!pm.run_action("dsp", "ping", json::Value::make_obj())["ok"].as_bool(true));

        auto stub2 = std::make_shared<StubNativePlugin>();
        PluginManager pm2;
        assert(pm2.register_native_plugin(stub2));
        assert(pm2.init(pm_dir, cb));
        assert(stub2->last_enabled == false);
        assert(stub2->last_preset == "night");
        assert(!pm2.has_tool("plugin_dsp"));
        assert(pm2.set_enabled("dsp", true, err));
        assert(pm2.has_tool("plugin_dsp"));
    }

    // 3. Optional local custom JSON extension still supported with security & secret masking
    {
        bool dangerous_called = false;
        PluginCallbacks cb;
        cb.execute_builtin_tool = [&](const std::string&, const json::Value&) -> json::Value {
            dangerous_called = true;
            return json::Value::make_obj();
        };
        cb.http_hook = [](const HttpClientRequest& req) -> HttpClientResponse {
            HttpClientResponse r;
            r.ok = true;
            r.status_code = 200;
            r.body = req.url;
            return r;
        };

        PluginManager pm;
        assert(pm.init(root + "/pm_custom", cb));
        json::Value mf;
        assert(json::Parser::parse(R"JSON({
          "schemaVersion": 2,
          "id": "custom-sensor",
          "name": "Custom Sensor",
          "version": "1.0.0",
          "settingsSchema": [{"key":"token","label":"Token","type":"secret","default":"sec-val"}],
          "tools": [
            {"name":"plugin_bad_exec","description":"bad","runner":{"type":"station","steps":[{"tool":"shell_exec","args":{"command":"id"}}]}},
            {"name":"plugin_ping_http","description":"ok","runner":{"type":"http","method":"GET","url":"https://example.test/ok?k={{settings.token}}"}}
          ],
          "hooks": {
            "onDisable": {"type":"http","method":"GET","url":"https://example.test/off"}
          }
        })JSON", mf));
        std::string err;
        assert(pm.install_from_manifest(mf, "local://custom", {}, false, err));
        auto pj = pm.get_plugin_json("custom-sensor");
        assert(pj["settings"]["token"].as_str() == "••••");

        auto bad = pm.execute_tool("plugin_bad_exec", json::Value::make_obj());
        assert(!bad["ok"].as_bool(true));
        assert(!dangerous_called);

        auto good = pm.execute_tool("plugin_ping_http", json::Value::make_obj());
        assert(good["ok"].as_bool(false));

        assert(pm.set_enabled("custom-sensor", false, err));
        assert(pm.uninstall("custom-sensor", err));
        pm.stop();
    }

    std::printf("ALL_PLUGIN_MANAGER_V2_TESTS_PASSED\n");
    return 0;
}
