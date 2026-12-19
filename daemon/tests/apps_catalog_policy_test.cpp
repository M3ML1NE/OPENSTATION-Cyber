#include "system/apps_catalog_policy.hpp"

#include <cassert>

int main() {
    using namespace openstation;

    // 1. Forced market + music entries are always injected first even when cache is empty
    {
        const json::Value merged = merge_forced_station_apps(json::Value::make_arr());
        assert(merged.is_arr());
        assert(merged.arr_val.size() == 2);
        assert(merged.arr_val[0].get("package")->as_str() == kVirtualMarketPkg);
        assert(merged.arr_val[0].get("label")->as_str() == kVirtualMarketLabel);
        assert(merged.arr_val[1].get("package")->as_str() == kVirtualMusicPkg);
    }

    // 2. Duplicate/legacy virtual entries inside cached list are deduped cleanly
    {
        json::Value cached = json::Value::make_arr();
        {
            json::Value legacy_mkt = json::Value::make_obj();
            legacy_mkt["package"] = json::Value::make_str(kVirtualMarketPkg);
            legacy_mkt["label"] = json::Value::make_str("Old Market");
            cached.push(std::move(legacy_mkt));
        }
        {
            json::Value legacy_ym = json::Value::make_obj();
            legacy_ym["package"] = json::Value::make_str("com.openstation.launcher/.YandexMusicActivity");
            legacy_ym["label"] = json::Value::make_str("YM");
            cached.push(std::move(legacy_ym));
        }
        {
            json::Value yt = json::Value::make_obj();
            yt["package"] = json::Value::make_str("org.smarttube.stable");
            yt["label"] = json::Value::make_str("SmartTube");
            cached.push(std::move(yt));
        }

        const json::Value merged = merge_forced_station_apps(cached);
        assert(merged.arr_val.size() == 3);
        assert(merged.arr_val[0].get("package")->as_str() == kVirtualMarketPkg);
        assert(merged.arr_val[1].get("package")->as_str() == kVirtualMusicPkg);
        assert(merged.arr_val[2].get("package")->as_str() == "org.smarttube.stable");
    }

    // 3. Cyrillic UTF-8 & Latin queries resolve to Market cleanly
    assert(is_market_query("Маркет приложений"));
    assert(is_market_query("ОТКРОЙ МАРКЕТ"));
    assert(is_market_query("магазин приложений"));
    assert(is_market_query("OpenStation Apps"));
    assert(is_market_query("com.openstation.market"));
    assert(!is_market_query("SmartTube"));

    // 4. Protected packages include virtual Market/Music IDs
    assert(is_protected_app_package(kVirtualMarketPkg));
    assert(is_protected_app_package(kVirtualMusicPkg));
    assert(is_protected_app_package("com.openstation.launcher"));
    assert(!is_protected_app_package("org.smarttube.stable"));

    return 0;
}
