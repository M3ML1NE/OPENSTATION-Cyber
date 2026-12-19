#include "zigbee/zigbee_probe_policy.hpp"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace {

std::string mk_tmp_dir() {
    char tpl[] = "/data/local/tmp/zb_probe_test_XXXXXX";
    char* res = ::mkdtemp(tpl);
    if (!res) {
        static int seq = 0;
        std::string p = "/tmp/zb_probe_test_" + std::to_string(getpid()) + "_" + std::to_string(++seq);
        ::mkdir(p.c_str(), 0755);
        return p;
    }
    return std::string(res);
}

void write_file_str(const std::string& p, const std::string& body) {
    int fd = ::open(p.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);
    assert(fd >= 0);
    assert(::write(fd, body.data(), body.size()) == static_cast<ssize_t>(body.size()));
    ::close(fd);
}

std::string read_file_str(const std::string& p) {
    return openstation::zigbee::probe_detail::read_small_clean(p, 1024);
}

void rm_rf(const std::string& p) {
    const std::string cmd = "rm -rf \"" + p + "\"";
    (void)std::system(cmd.c_str());
}

void test_0008_without_zigbee() {
    const std::string root = mk_tmp_dir();
    ::mkdir((root + "/dt").c_str(), 0755);
    write_file_str(root + "/dt/amlogic-dt-id", "g12a_s905x2_rev3f\n");
    write_file_str(root + "/pcba", R"([{"name":"bp","model":8}])");

    openstation::zigbee::ZigbeeProbePaths p;
    p.dev_zigbee_uart = root + "/zigbee_uart";
    p.dev_lp_uart = root + "/lp_uart";
    p.dev_tty_s4 = root + "/ttyS4";
    p.dt_root = root + "/dt";
    p.sys_zigbee = root + "/sys_zigbee";
    p.kernel_module = root + "/zigbee-control.ko";
    p.pcba_ids_path = root + "/pcba";
    p.loaded_dt_path = root + "/dt/amlogic-dt-id";

    const auto r = openstation::zigbee::probe_zigbee_hardware(p);
    assert(!r.hardware_present);
    assert(!r.expected_by_hw);
    assert(!r.dt_present);
    assert(!r.pcba_has_zigbee);
    assert(r.diagnostic_error.empty());
    rm_rf(root);
}

void test_fallback_ttys4_creates_symlink_and_powers_zb_power() {
    const std::string root = mk_tmp_dir();
    ::mkdir((root + "/dt").c_str(), 0755);
    ::mkdir((root + "/dt/zigbee").c_str(), 0755);
    write_file_str(root + "/dt/zigbee/status", "okay");
    write_file_str(root + "/dt/amlogic-dt-id", "g12a_s905x2_rev40f\n");
    write_file_str(root + "/pcba", R"([{"name":"bp","model":53}])");
    write_file_str(root + "/ttyS4", "");
    write_file_str(root + "/zigbee-control.ko", "dummy");

    bool insmod_called = false;
    openstation::zigbee::ZigbeeProbePaths p;
    p.dev_zigbee_uart = root + "/zigbee_uart";
    p.dev_lp_uart = root + "/lp_uart";
    p.dev_tty_s4 = root + "/ttyS4";
    p.dt_root = root + "/dt";
    p.sys_zigbee = root + "/sys_zigbee";
    p.kernel_module = root + "/zigbee-control.ko";
    p.pcba_ids_path = root + "/pcba";
    p.loaded_dt_path = root + "/dt/amlogic-dt-id";
    p.insmod_hook = [&](const std::string&) {
        insmod_called = true;
        ::mkdir((root + "/sys_zigbee").c_str(), 0755);
        ::mkdir((root + "/sys_zigbee/zb-power").c_str(), 0755);
        ::mkdir((root + "/sys_zigbee/zb-reset").c_str(), 0755);
        ::mkdir((root + "/sys_zigbee/zb-boot").c_str(), 0755);
        write_file_str(root + "/sys_zigbee/zb-power/value", "0\n");
        write_file_str(root + "/sys_zigbee/zb-reset/value", "0\n");
        write_file_str(root + "/sys_zigbee/zb-boot/value", "0\n");
        return true;
    };

    bool tried = false;
    const auto r = openstation::zigbee::probe_zigbee_hardware(p, &tried);
    assert(tried && insmod_called);
    assert(r.hardware_present);
    assert(r.dt_present);
    assert(r.pcba_has_zigbee);
    assert(r.ctrl_present);
    assert(r.uart_path == p.dev_zigbee_uart);
    assert(read_file_str(root + "/sys_zigbee/zb-power/value") == "1");
    rm_rf(root);
}

void test_00053_wrong_dtb_diagnostic() {
    const std::string root = mk_tmp_dir();
    ::mkdir((root + "/dt").c_str(), 0755);
    write_file_str(root + "/dt/amlogic-dt-id", "g12a_s905x2_rev3f\n");
    write_file_str(root + "/pcba", R"([{"name":"bp","model":53}])");

    openstation::zigbee::ZigbeeProbePaths p;
    p.dev_zigbee_uart = root + "/zigbee_uart";
    p.dev_lp_uart = root + "/lp_uart";
    p.dev_tty_s4 = root + "/ttyS4";
    p.dt_root = root + "/dt";
    p.sys_zigbee = root + "/sys_zigbee";
    p.kernel_module = "";
    p.pcba_ids_path = root + "/pcba";
    p.loaded_dt_path = root + "/dt/amlogic-dt-id";
    p.try_repair_fs = false;

    const auto r = openstation::zigbee::probe_zigbee_hardware(p);
    assert(!r.hardware_present);
    assert(r.expected_by_hw);
    assert(r.pcba_has_zigbee);
    assert(!r.dt_present);
    assert(!r.diagnostic_error.empty());
    rm_rf(root);
}

void test_lp_uart_fallback_without_symlink() {
    const std::string root = mk_tmp_dir();
    ::mkdir((root + "/dt").c_str(), 0755);
    ::mkdir((root + "/dt/zigbee").c_str(), 0755);
    write_file_str(root + "/dt/zigbee/status", "okay");
    write_file_str(root + "/lp_uart", "");

    openstation::zigbee::ZigbeeProbePaths p;
    p.dev_zigbee_uart = root + "/zigbee_uart";
    p.dev_lp_uart = root + "/lp_uart";
    p.dev_tty_s4 = root + "/ttyS4";
    p.dt_root = root + "/dt";
    p.sys_zigbee = root + "/sys_zigbee";
    p.kernel_module = "";
    p.pcba_ids_path = root + "/pcba";
    p.loaded_dt_path = root + "/dt/amlogic-dt-id";

    const auto r = openstation::zigbee::probe_zigbee_hardware(p);
    assert(r.hardware_present);
    assert(r.uart_path == p.dev_zigbee_uart);
    rm_rf(root);
}

} // namespace

int main() {
    test_0008_without_zigbee();
    test_fallback_ttys4_creates_symlink_and_powers_zb_power();
    test_00053_wrong_dtb_diagnostic();
    test_lp_uart_fallback_without_symlink();
    std::printf("zigbee_probe_policy_test: OK\n");
    return 0;
}
