/* mavtest: send and count real MAVLink v2 HEARTBEAT frames (packed with the project's own
 * mavlink_c_library_v2) for the mavlink-router QNX run. Host or QNX.
 *   mavtest udp-send <ip> <port> <count> <sysid> <interval_ms>
 *   mavtest dev-send <device> <count> <sysid> <interval_ms> [delay_ms]   (e.g. a pty master;
 *       opens it at once, sends after delay_ms: QNX's devc-pty wants the master open first)
 *   mavtest udp-recv <port> <seconds>    prints frames parsed (CRC-checked) per sysid
 *   mavtest dev-info <device>            speed and RTS/CTS flags as tcgetattr() reads them */
#include <arpa/inet.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <common/mavlink.h>

static long long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

static int pack(uint8_t *buf, int sysid)
{
    mavlink_message_t m;
    mavlink_msg_heartbeat_pack((uint8_t)sysid, 1, &m, MAV_TYPE_QUADROTOR, MAV_AUTOPILOT_PX4,
                               MAV_MODE_FLAG_CUSTOM_MODE_ENABLED, 0, MAV_STATE_ACTIVE);
    return mavlink_msg_to_send_buffer(buf, &m);
}

int main(int argc, char **argv)
{
    uint8_t buf[MAVLINK_MAX_PACKET_LEN];
    if (argc >= 7 && !strcmp(argv[1], "udp-send")) {
        int fd = socket(AF_INET, SOCK_DGRAM, 0);
        struct sockaddr_in a = {0};
        a.sin_family = AF_INET;
        a.sin_port = htons(atoi(argv[3]));
        inet_pton(AF_INET, argv[2], &a.sin_addr);
        int n = atoi(argv[4]), sys = atoi(argv[5]), iv = atoi(argv[6]), sent = 0;
        for (int i = 0; i < n; i++) {
            int len = pack(buf, sys);
            sent += sendto(fd, buf, len, 0, (struct sockaddr *)&a, sizeof a) == len;
            usleep(iv * 1000);
        }
        printf("udp-send: %d HEARTBEAT frames (sysid %d) to %s:%s\n", sent, sys, argv[2], argv[3]);
        return 0;
    }
    if (argc >= 6 && !strcmp(argv[1], "dev-send")) {
        int fd = open(argv[2], O_RDWR | O_NOCTTY);
        if (fd < 0) { perror(argv[2]); return 1; }
        int n = atoi(argv[3]), sys = atoi(argv[4]), iv = atoi(argv[5]), sent = 0;
        if (argc >= 7)
            usleep(atoi(argv[6]) * 1000);
        for (int i = 0; i < n; i++) {
            int len = pack(buf, sys);
            sent += write(fd, buf, len) == len;
            usleep(iv * 1000);
        }
        printf("dev-send: %d HEARTBEAT frames (sysid %d) into %s\n", sent, sys, argv[2]);
        return 0;
    }
    if (argc >= 4 && !strcmp(argv[1], "udp-recv")) {
        int fd = socket(AF_INET, SOCK_DGRAM, 0);
        struct sockaddr_in a = {0};
        a.sin_family = AF_INET;
        a.sin_port = htons(atoi(argv[2]));
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (bind(fd, (struct sockaddr *)&a, sizeof a) < 0) { perror("bind"); return 1; }
        long long end = now_ms() + atoi(argv[3]) * 1000LL;
        int per[256] = {0}, total = 0, bad = 0;
        mavlink_message_t m;
        mavlink_status_t st;
        memset(&st, 0, sizeof st);
        while (now_ms() < end) {
            struct pollfd p = {fd, POLLIN, 0};
            if (poll(&p, 1, 100) != 1)
                continue;
            ssize_t r = recv(fd, buf, sizeof buf, 0);
            for (ssize_t i = 0; i < r; i++)
                if (mavlink_parse_char(MAVLINK_COMM_0, buf[i], &m, &st) == MAVLINK_FRAMING_OK) {
                    total++;
                    if (m.msgid == MAVLINK_MSG_ID_HEARTBEAT) per[m.sysid]++;
                }
            bad = st.packet_rx_drop_count;
        }
        printf("udp-recv: %d MAVLink frames parsed with good CRC, %d dropped/bad;", total, bad);
        for (int s = 0; s < 256; s++)
            if (per[s]) printf(" sysid %d: %d HEARTBEAT", s, per[s]);
        printf("\n");
        return 0;
    }
    if (argc >= 3 && !strcmp(argv[1], "dev-info")) {
        struct termios t;
        int fd = open(argv[2], O_RDONLY | O_NOCTTY | O_NONBLOCK);
        if (fd < 0 || tcgetattr(fd, &t) < 0) { perror(argv[2]); return 1; }
#ifdef __QNX__
        int fl = (t.c_cflag & IHFLOW) && (t.c_cflag & OHFLOW);
#else
        int fl = !!(t.c_cflag & CRTSCTS);
#endif
        printf("dev-info %s: ispeed %lu ospeed %lu, hardware flow control %s\n", argv[2],
               (unsigned long)cfgetispeed(&t), (unsigned long)cfgetospeed(&t), fl ? "on" : "off");
        return 0;
    }
    fprintf(stderr, "usage: see the comment at the top of mavtest.c\n");
    return 2;
}
