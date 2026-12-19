// Exercise real MQTT framing on a private loopback socket with no radio or external broker.
#include "net/mqtt_client.hpp"
#include <arpa/inet.h>
#include <cassert>
#include <poll.h>
#include <set>
#include <sys/socket.h>
#include <unistd.h>

static std::string read_frame(int fd, uint8_t expected) {
    uint8_t header[2];
    assert(recv(fd, header, 2, MSG_WAITALL) == 2);
    assert(header[0] == expected && header[1] < 128);
    std::string body(header[1], '\0');
    assert(recv(fd, body.data(), body.size(), MSG_WAITALL) == static_cast<ssize_t>(body.size()));
    return body;
}

static void command(int fd, const std::string& topic, bool retained = false) {
    std::string packet{static_cast<char>(retained ? 0x31 : 0x30),
                       static_cast<char>(topic.size() + 4), 0, static_cast<char>(topic.size())};
    packet += topic + "ON";
    assert(send(fd, packet.data(), packet.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(packet.size()));
}

int main() {
    const int server = socket(AF_INET, SOCK_STREAM, 0);
    assert(server >= 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    assert(bind(server, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    socklen_t len = sizeof(addr);
    assert(getsockname(server, reinterpret_cast<sockaddr*>(&addr), &len) == 0);
    assert(listen(server, 1) == 0);
    openstation::MqttConfig cfg;
    cfg.enabled = true;
    cfg.host = "127.0.0.1";
    cfg.port = ntohs(addr.sin_port);
    cfg.base_topic = "room";
    cfg.discovery = false;
    cfg.zigbee_mirror = true;
    std::atomic<int> sessions{0};
    std::atomic<int> received{0};
    openstation::MqttClient client;
    client.start(cfg, [&](const std::string& suffix, const std::string& payload) {
        assert(payload == "ON");
        assert(suffix == "zigbee2mqtt/Kitchen/set" || suffix == "zigbee/abcd/set");
        ++received;
    }, [&](const openstation::MqttConfig& current, bool connected) {
        if (connected) {
            assert(current.base_topic == "room");
            ++sessions;
        }
    });
    for (int attempt = 1; attempt <= 2; ++attempt) {
        pollfd pfd{server, POLLIN, 0};
        assert(poll(&pfd, 1, 5000) == 1);
        int fd = accept(server, nullptr, nullptr);
        assert(fd >= 0);
        timeval timeout{4, 0};
        assert(setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0);
        read_frame(fd, 0x10);
        const uint8_t ack[]{0x20, 2, 0, 0};
        assert(send(fd, ack, 4, MSG_NOSIGNAL) == 4);
        std::set<std::string> expected{"room/+/set", "room/zigbee/+/set", "room/zigbee/+/set_mode",
            "room/zigbee/+/set_temp", "zigbee2mqtt/+/set", "zigbee2mqtt/+/set_temp", "zigbee2mqtt/+/set_mode"};
        while (!expected.empty()) {
            const auto body = read_frame(fd, 0x82);
            assert(expected.erase(body.substr(4, body.size() - 5)) == 1);
        }
        assert(read_frame(fd, 0x31).substr(2) == "room/availabilityonline");
        command(fd, "room/zigbee/permit_join/set"); // disabled by default
        command(fd, "room/zigbee/abcd/set", true);
        command(fd, "zigbee2mqtt/Kitchen/set", true);
        command(fd, "room/zigbee/abcd/set");
        command(fd, "zigbee2mqtt/Kitchen/set");
        for (int i = 0; i < 300 && received.load() < attempt * 2; ++i) usleep(10000);
        assert(received == attempt * 2 && sessions == attempt);
        if (attempt == 2) client.stop();
        close(fd);
    }
    close(server);
}
