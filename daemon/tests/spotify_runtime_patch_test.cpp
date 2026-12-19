#include "net/spotify_runtime_patch.hpp"

#include <cassert>
#include <string>

int main() {
    using openstation::build_resolv_conf_content;
    using openstation::is_usable_resolv_nameserver;
    using openstation::patch_librespot_resolv_path_bytes;

    assert(!is_usable_resolv_nameserver(""));
    assert(!is_usable_resolv_nameserver("127.0.0.1"));
    assert(!is_usable_resolv_nameserver("::1"));
    assert(!is_usable_resolv_nameserver("fe80::1%wlan0"));
    assert(!is_usable_resolv_nameserver("fe80::1"));
    assert(is_usable_resolv_nameserver("192.168.88.253"));
    assert(is_usable_resolv_nameserver("8.8.8.8"));

    const std::string rc = build_resolv_conf_content({"fe80::1%wlan0", "192.168.88.253", "192.168.88.253"});
    assert(rc.find("fe80") == std::string::npos);
    assert(rc.find("nameserver 192.168.88.253\n") != std::string::npos);
    assert(rc.find("nameserver 1.1.1.1\n") != std::string::npos);
    assert(rc.find("nameserver 8.8.8.8\n") != std::string::npos);

    std::string bin("HEAD");
    bin.append("/etc/resolv.conf", 17);
    bin.append("TAIL", 4);
    bool mod = false;
    assert(patch_librespot_resolv_path_bytes(bin, &mod));
    assert(mod);
    assert(bin.find("/etc/resolv.conf") == std::string::npos);
    assert(bin.find(std::string("/tmp/resolv.conf", 17)) == 4);

    // Idempotent second call must report already patched and keep bytes unchanged.
    bool mod2 = false;
    assert(patch_librespot_resolv_path_bytes(bin, &mod2));
    assert(!mod2);
    return 0;
}
