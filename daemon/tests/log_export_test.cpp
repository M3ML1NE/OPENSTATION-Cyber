#include "utils/log_export.hpp"
#include <cassert>
#include <string>

#ifndef _WIN32
#include "utils/logger.hpp"
#endif

using namespace openstation;

static std::string check(const std::string& raw) {
    auto bytes = log_export::format("2.0.9", raw);
    assert(bytes.size() == 1048576);
    std::string text(bytes.begin(), bytes.end());
    assert(text.back() == '\n');
    assert(utf8_is_valid(text));
    assert(text.find('\0') == std::string::npos);
    assert(text.find("# End of log.") != std::string::npos);
    return text;
}

int main() {
    check("");
    std::string tiny = check("01:02:03.456 [I] Audio: ready\n01:02:03.457 [I] Main: загрузка\n");
    assert(tiny.find("ready") < tiny.find(u8"загрузка"));
    assert(tiny.find("ready") == tiny.rfind("ready"));
    std::string sensitive = check(
        "01:02:03.458 [I] Main: Authorization: Bearer private1\n"
        "01:02:03.459 [I] Assistant: ToolCall: search(private2)\n"
        "01:02:03.460 [I] Main: {\"apiKey\":\"private3\"}\n"
        "01:02:03.461 [I] Main: https://example.org/private4\n"
        "01:02:03.462 [W] Proxy: Password=private5\n"
        "01:02:03.463 [W] Proxy: Bearer \nprivate6\n"
        "01:02:03.464 [I] Location: private7\n"
        "01:02:03.465 [I] private8=token: private9\n");
    assert(sensitive.find("private") == std::string::npos);
    assert(sensitive.find("[redacted]") != std::string::npos);
    std::string bad = check("01:02:03.466 [E] Test: bad\xff\n01:02:03.467 [W] Test: ok\n01:02:03.468 [I] Test: uncompleted");
    assert(bad.find("ok\n") != std::string::npos && bad.find("uncompleted") == std::string::npos);
    std::string large = "01:02:03.456 [I] Test: oldest\n";
    for (int i = 0; i < 25000; ++i) large += u8"01:02:03.456 [I] Audio: проверка звука " + std::to_string(i) + "\n";
    large += "01:02:03.456 [I] Test: newest\n";
    auto full = check(large);
    assert(full.find("Test: oldest\n") == std::string::npos);
    assert(full.find("24999\n01:02:03.456 [I] Test: newest\n# End") != std::string::npos);
    assert(full.find("# End") > 1048000);
#ifndef _WIN32
    // Rotation and snapshot boundaries, using temporary files only.
    char snap_path[] = "./os_log_snap_XXXXXX";
    const int snap_fd = mkstemp(snap_path);
    assert(snap_fd >= 0);
    unlink(snap_path);
    FILE* file = fdopen(snap_fd, "w+b");
    assert(file);
    std::fputs("old\n1234\nlast\n", file);
    log_export::Snapshot snapshot(file);
    assert(snapshot.tail(10) == "1234\nlast\n");
    assert(snapshot.tail(9) == "last\n");
    assert(snapshot.tail(4).empty());
    std::fseek(file, 0, SEEK_END);
    std::fputs("later\n", file);
    assert(snapshot.tail(999) == "old\n1234\nlast\n");

    char path[] = "./os_log_test_XXXXXX";
    const int fd = mkstemp(path);
    assert(fd >= 0);
    FILE* log = fdopen(fd, "wb");
    assert(log);
    std::fwrite(large.data(), 1, large.size(), log);
    std::fwrite(large.data(), 1, large.size(), log);
    std::fclose(log);
    auto& logger = Logger::instance();
    logger.init(path);
    logger.log("I", "Test", "after rotation");
    const auto body = logger.download("2.0.9");
    std::string result(body.begin(), body.end());
    assert(result.size() == 1048576);
    assert(result.find("newest") < result.find("after rotation"));
    assert(result.find("after rotation") != std::string::npos);
    assert(logger.recent(1).size() == 1);
    unlink(path);
    unlink((std::string(path) + ".old").c_str());
#endif
    return 0;
}
