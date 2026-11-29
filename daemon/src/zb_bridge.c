#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <termios.h>
#include <signal.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/stat.h>

static int g_running = 1;
static void sig_handler(int sig) { (void)sig; g_running = 0; }

static void set_gpio(const char* path, const char* val) {
    int fd = open(path, O_WRONLY);
    if (fd >= 0) {
        write(fd, val, strlen(val));
        close(fd);
    }
}

static void reset_telink(void) {
    printf("[zb_bridge] Releasing boot pin (zb-boot = 0)...\n");
    set_gpio("/sys/devices/platform/zigbee/zb-boot/value", "0");
    usleep(20000);
    printf("[zb_bridge] Pulsing reset pin (zb-reset 1 -> 0)...\n");
    set_gpio("/sys/devices/platform/zigbee/zb-reset/value", "1");
    usleep(200000);
    set_gpio("/sys/devices/platform/zigbee/zb-reset/value", "0");
    usleep(200000);
    printf("[zb_bridge] Telink MCU reset cycle complete.\n");
}

static int open_uart(const char* path, int baud) {
    int fd = open(path, O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) {
        perror("open uart");
        return -1;
    }

    struct termios tio;
    memset(&tio, 0, sizeof(tio));
    if (tcgetattr(fd, &tio) != 0) {
        perror("tcgetattr");
        close(fd);
        return -1;
    }

    cfmakeraw(&tio);
    speed_t spd = B115200;
    if (baud == 57600) spd = B57600;
    else if (baud == 38400) spd = B38400;
    else if (baud == 19200) spd = B19200;
    else if (baud == 9600) spd = B9600;

    cfsetispeed(&tio, spd);
    cfsetospeed(&tio, spd);

    tio.c_cflag |= (CS8 | CREAD | CLOCAL);
    tio.c_cflag &= ~(PARENB | CSTOPB | CRTSCTS);
    tio.c_cc[VMIN] = 0;
    tio.c_cc[VTIME] = 0;

    if (tcsetattr(fd, TCSANOW, &tio) != 0) {
        perror("tcsetattr");
        close(fd);
        return -1;
    }

    tcflush(fd, TCIOFLUSH);
    return fd;
}

int main(int argc, char** argv) {
    int port = 8888;
    int baud = 115200;
    const char* dev = "/dev/lp_uart";
    int verbose = 1;

    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "-p") && i + 1 < argc) port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-d") && i + 1 < argc) dev = argv[++i];
        else if (!strcmp(argv[i], "-b") && i + 1 < argc) baud = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-q")) verbose = 0;
    }

    signal(SIGINT, sig_handler);
    signal(SIGTERM, sig_handler);
    signal(SIGPIPE, SIG_IGN);

    printf("[zb_bridge] Starting Zigbee Bridge on port %d, device: %s (%d baud)\n", port, dev, baud);
    reset_telink();

    int uart_fd = open_uart(dev, baud);
    if (uart_fd < 0) {
        fprintf(stderr, "[zb_bridge] Failed to open %s\n", dev);
        return 1;
    }

    int server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd < 0) {
        perror("socket");
        close(uart_fd);
        return 1;
    }

    int opt = 1;
    setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_addr.s_addr = INADDR_ANY;
    sin.sin_port = htons(port);

    if (bind(server_fd, (struct sockaddr*)&sin, sizeof(sin)) < 0) {
        perror("bind");
        close(server_fd);
        close(uart_fd);
        return 1;
    }

    if (listen(server_fd, 1) < 0) {
        perror("listen");
        close(server_fd);
        close(uart_fd);
        return 1;
    }

    printf("[zb_bridge] Listening for Home Assistant / Zigbee2MQTT on 0.0.0.0:%d\n", port);

    while (g_running) {
        struct sockaddr_in cin;
        socklen_t clen = sizeof(cin);
        printf("[zb_bridge] Waiting for TCP connection...\n");
        int client_fd = accept(server_fd, (struct sockaddr*)&cin, &clen);
        if (client_fd < 0) {
            if (errno == EINTR) break;
            perror("accept");
            sleep(1);
            continue;
        }

        int nodelay = 1;
        setsockopt(client_fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
        printf("[zb_bridge] Client connected! Starting bidirectional bridge...\n");
        tcflush(uart_fd, TCIOFLUSH);

        uint8_t buf[2048];
        while (g_running) {
            fd_set rfds;
            FD_ZERO(&rfds);
            FD_SET(uart_fd, &rfds);
            FD_SET(client_fd, &rfds);
            int max_fd = uart_fd > client_fd ? uart_fd : client_fd;

            struct timeval tv = {1, 0};
            int sel = select(max_fd + 1, &rfds, NULL, NULL, &tv);
            if (sel < 0) {
                if (errno == EINTR) break;
                perror("select");
                break;
            }
            if (sel == 0) continue;

            // UART -> TCP
            if (FD_ISSET(uart_fd, &rfds)) {
                ssize_t n = read(uart_fd, buf, sizeof(buf));
                if (n > 0) {
                    if (verbose) {
                        printf("[UART -> TCP] %zd bytes:", n);
                        for (ssize_t j = 0; j < (n > 32 ? 32 : n); ++j) printf(" %02x", buf[j]);
                        if (n > 32) printf(" ...");
                        printf("\n");
                        fflush(stdout);
                    }
                    ssize_t written = 0;
                    while (written < n) {
                        ssize_t w = write(client_fd, buf + written, n - written);
                        if (w <= 0) break;
                        written += w;
                    }
                }
            }

            // TCP -> UART
            if (FD_ISSET(client_fd, &rfds)) {
                ssize_t n = read(client_fd, buf, sizeof(buf));
                if (n <= 0) {
                    printf("[zb_bridge] Client disconnected.\n");
                    break;
                }
                if (verbose) {
                    printf("[TCP -> UART] %zd bytes:", n);
                    for (ssize_t j = 0; j < (n > 32 ? 32 : n); ++j) printf(" %02x", buf[j]);
                    if (n > 32) printf(" ...");
                    printf("\n");
                    fflush(stdout);
                }
                ssize_t written = 0;
                while (written < n) {
                    ssize_t w = write(uart_fd, buf + written, n - written);
                    if (w <= 0) break;
                    written += w;
                }
            }
        }

        close(client_fd);
    }

    close(server_fd);
    close(uart_fd);
    printf("[zb_bridge] Stopped.\n");
    return 0;
}
