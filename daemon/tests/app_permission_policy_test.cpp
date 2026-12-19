#include "system/app_permission_policy.hpp"

#include <cassert>
#include <string>

int main() {
    using namespace openstation;

    // Android 9 `dumpsys package` layout (trimmed from a real station dump).
    const std::string dump =
        "Packages:\n"
        "  Package [com.wireguard.android] (30e03d):\n"
        "    versionCode=519 minSdk=24 targetSdk=34\n"
        "    declared permissions:\n"
        "      com.wireguard.android.permission.CONTROL_TUNNELS: prot=dangerous, INSTALLED\n"
        "    requested permissions:\n"
        "      android.permission.INTERNET\n"
        "      android.permission.CAMERA\n"
        "      android.permission.RECORD_AUDIO: restricted=true\n"
        "      android.permission.SYSTEM_ALERT_WINDOW\n"
        "      android.permission.REQUEST_INSTALL_PACKAGES\n"
        "      android.permission.REQUEST_IGNORE_BATTERY_OPTIMIZATIONS\n"
        "      android.permission.CAMERA\n"
        "    install permissions:\n"
        "      android.permission.INTERNET: granted=true\n"
        "    User 0: ceDataInode=684 installed=true\n"
        "      runtime permissions:\n"
        "        android.permission.CAMERA: granted=false\n"
        "Service Resolver Table:\n"
        "  Non-Data Actions:\n"
        "      android.net.VpnService:\n"
        "        5b7c3a com.wireguard.android/.backend.GoBackend$VpnService permission android.permission.BIND_VPN_SERVICE\n";

    const auto perms = parse_requested_permissions(dump);
    assert(perms.size() == 6);  // duplicate CAMERA collapsed, block stops at "install permissions:"
    assert(perms[0] == "android.permission.INTERNET");
    assert(perms[2] == "android.permission.RECORD_AUDIO");  // ": restricted=true" suffix stripped
    assert(perms[5] == "android.permission.REQUEST_IGNORE_BATTERY_OPTIMIZATIONS");

    const std::string script = build_grant_all_permissions_script("com.wireguard.android", dump);
    assert(script.find("P=com.wireguard.android\n") == 0);
    assert(script.find("pm grant --user 0 $P android.permission.CAMERA") != std::string::npos);
    assert(script.find("pm grant --user 0 $P android.permission.RECORD_AUDIO") != std::string::npos);
    // Normal/install-time permissions are not passed to pm grant.
    assert(script.find("pm grant --user 0 $P android.permission.INTERNET") == std::string::npos);
    assert(script.find("pm grant --user 0 $P android.permission.SYSTEM_ALERT_WINDOW") == std::string::npos);
    // Special access goes through app-ops / deviceidle.
    assert(script.find("appops set $P SYSTEM_ALERT_WINDOW allow") != std::string::npos);
    assert(script.find("appops set $P REQUEST_INSTALL_PACKAGES allow") != std::string::npos);
    assert(script.find("dumpsys deviceidle whitelist +$P") != std::string::npos);
    assert(script.find("appops set $P ACTIVATE_VPN allow") != std::string::npos);
    assert(script.find("appops set $P WRITE_SETTINGS") == std::string::npos);
    assert(script.find("GRANT_DONE") != std::string::npos);

    // No VPN consent for apps without a VpnService.
    const std::string plain =
        "    requested permissions:\n"
        "      android.permission.READ_EXTERNAL_STORAGE\n"
        "    install permissions:\n";
    const std::string s2 = build_grant_all_permissions_script("org.smarttube.stable", plain);
    assert(s2.find("ACTIVATE_VPN") == std::string::npos);
    assert(s2.find("pm grant --user 0 $P android.permission.READ_EXTERNAL_STORAGE") != std::string::npos);

    // Shell-injection guard on package names and missing permission block.
    assert(build_grant_all_permissions_script("com.evil;reboot", dump).empty());
    assert(build_grant_all_permissions_script("com.x $(id)", dump).empty());
    assert(parse_requested_permissions("no permissions here").empty());
    return 0;
}
