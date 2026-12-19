#include "ota/apk_path.hpp"
#include <cassert>
int main() {
    using openstation::base_apk_path_from_pm;
    using openstation::dumpsys_declares_component;
    assert(base_apk_path_from_pm("package:/data/app/a/base.apk\r\npackage:/data/app/a/split.apk\n") == "/data/app/a/base.apk");
    assert(base_apk_path_from_pm("package:/data/app/a/split.apk\npackage:/data/app/a/base.apk\n") == "/data/app/a/base.apk");
    assert(base_apk_path_from_pm("package:/system/priv-app/A/A.apk\n") == "/system/priv-app/A/A.apk");
    assert(base_apk_path_from_pm("Error: unknown package\n").empty());
    assert(dumpsys_declares_component("com.openstation.launcher/.MainActivity\ncom.openstation.launcher/.MarketActivity\n", ".MarketActivity"));
    assert(!dumpsys_declares_component("com.openstation.launcher/.MainActivity\n", ".MarketActivity"));
    assert(!dumpsys_declares_component("", ".MarketActivity"));

    using openstation::ime_list_contains;
    using openstation::kOpenStationImeId;
    using openstation::should_select_openstation_ime;
    const std::string all_imes =
        "com.openstation.ime/.OpenStationImeService\n"
        "com.google.android.inputmethod.latin/com.android.inputmethod.latin.LatinIME\n";
    assert(ime_list_contains(all_imes, kOpenStationImeId));
    assert(ime_list_contains("com.openstation.ime/.OpenStationImeService;-988987337:other/.Ime", kOpenStationImeId));
    assert(!ime_list_contains("other/.Ime\n", kOpenStationImeId));

    assert(should_select_openstation_ime("", all_imes));
    assert(should_select_openstation_ime("null\n", all_imes));
    assert(should_select_openstation_ime("ru.yandex.androidkeyboard.tv/.LatinIme", all_imes));
    assert(should_select_openstation_ime("com.missing.ime/.Service", all_imes));
    assert(!should_select_openstation_ime(kOpenStationImeId, all_imes));
    assert(!should_select_openstation_ime("com.google.android.inputmethod.latin/com.android.inputmethod.latin.LatinIME", all_imes));
}
