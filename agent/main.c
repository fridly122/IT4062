/*
 * agent/main.c - Chương trình agent chạy trên từng máy trong phòng lab
 *
 * Cách dùng: ./bin/agent [tuỳ chọn] <server> <port> [hostname]
 *   server:   IP hoặc tên miền của server (vd tên DNS public của EC2).
 *   hostname: tuỳ chọn, mặc định lấy bằng gethostname().
 *             Dùng khi chạy nhiều agent trên cùng 1 máy để demo.
 *   Tuỳ chọn (đặt ở bất kỳ vị trí nào):
 *     --allow-exec   cho phép admin chạy lệnh (EXEC); mặc định từ chối (307)
 *     --allow-power  tắt/khởi động lại máy thật; mặc định chỉ giả lập
 *     --no-popup     NOTIFY chỉ in ra terminal, không hiện popup
 *
 * Hoạt động:
 *   1. Kết nối server, gửi "HELLO AGENT <hostname> <ip>", chờ "100 OK".
 *   2. Cứ HEARTBEAT_INTERVAL giây gửi "HEARTBEAT <hostname> cpu=<n> ram=<n>".
 *   3. Nhận "JOB ..." từ server -> thực hiện (agent/jobs.c), trả OUT/END.
 *   4. Server đóng kết nối -> in thông báo và thoát. Ctrl+C -> gửi QUIT rồi thoát.
 */

#include <arpa/inet.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/select.h>
#include <sys/socket.h>

#include "jobs.h"
#include "net.h"
#include "protocol.h"
#include "stream.h"

/* Đổi thành 0 khi nhấn Ctrl+C */
static volatile sig_atomic_t running = 1;

static void on_sigint(int sig)
{
    (void)sig;
    running = 0;
}

static void print_usage(const char *prog)
{
    fprintf(stderr, "Usage: %s [--allow-exec] [--allow-power] [--no-popup] "
                    "<server> <port> [hostname]\n", prog);
    fprintf(stderr, "Vi du: %s 127.0.0.1 %d\n", prog, DEFAULT_PORT);
    fprintf(stderr, "       %s --allow-exec monitor.example.com %d lab1-pc01\n",
            prog, DEFAULT_PORT);
}

/* Ký tự được phép trong hostname theo giao thức: chữ, số, '-', '_', '.' */
static int hostname_char_ok(char ch)
{
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
           (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.';
}

/* Hostname người dùng truyền vào có hợp lệ không: 1..63 ký tự cho phép */
static int valid_hostname(const char *s)
{
    size_t n = strlen(s);
    if (n < 1 || n >= MAX_HOSTNAME)
        return 0;
    for (; *s; s++)
        if (!hostname_char_ok(*s))
            return 0;
    return 1;
}

/* Lấy hostname của máy, sửa cho hợp lệ theo giao thức:
 * tối đa 63 ký tự, ký tự lạ (ngoài chữ, số, - _ .) đổi thành '-'. */
static void get_hostname(char *out, int size)
{
    if (gethostname(out, size) != 0 || out[0] == '\0')
        snprintf(out, size, "unknown");
    out[size - 1] = '\0';   /* gethostname có thể không thêm '\0' nếu tên quá dài */

    for (char *p = out; *p; p++) {
        if (!hostname_char_ok(*p))
            *p = '-';
    }
}

/* Lấy IP của chính máy này trên kết nối tới server.
 * getsockname() cho biết địa chỉ phía "mình" của socket đã kết nối. */
static void get_local_ip(int fd, char *out, int size)
{
    struct sockaddr_in addr;
    socklen_t len = sizeof(addr);
    if (getsockname(fd, (struct sockaddr *)&addr, &len) < 0 ||
        inet_ntop(AF_INET, &addr.sin_addr, out, size) == NULL)
        snprintf(out, size, "0.0.0.0");
}

/* Giới hạn giá trị vào 0..100 (giao thức chỉ nhận phần trăm hợp lệ) */
static int clamp_percent(long long v)
{
    return v < 0 ? 0 : v > 100 ? 100 : (int)v;
}

/*
 * % CPU đang dùng, đọc từ dòng đầu của /proc/stat (chỉ có trên Linux):
 *     cpu  user nice system idle iowait irq softirq steal ...
 * Các số là tổng thời gian CPU (đơn vị tick) từ lúc bật máy. Lấy hiệu số giữa
 * 2 lần đọc liên tiếp:  % CPU = (Δtổng - Δrảnh) / Δtổng * 100,
 * với rảnh = idle + iowait. Lần gọi đầu tiên tính trung bình từ lúc bật máy.
 * Trả -1 nếu không đọc được (vd chạy trên macOS).
 */
static int read_cpu_percent(void)
{
    static unsigned long long prev_total = 0, prev_idle = 0;   /* Lần đọc trước */

    FILE *f = fopen("/proc/stat", "r");
    if (f == NULL)
        return -1;
    unsigned long long user, nice, sys, idle, iowait, irq, softirq, steal = 0;
    int n = fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu",
                   &user, &nice, &sys, &idle, &iowait, &irq, &softirq, &steal);
    fclose(f);
    if (n < 7)
        return -1;

    unsigned long long idle_all = idle + iowait;
    unsigned long long total = user + nice + sys + idle_all + irq + softirq + steal;
    unsigned long long d_total = total - prev_total;
    unsigned long long d_idle = idle_all - prev_idle;
    prev_total = total;
    prev_idle = idle_all;

    if (d_total == 0)
        return 0;
    return clamp_percent((long long)((d_total - d_idle) * 100 / d_total));
}

/*
 * % RAM đang dùng, đọc từ /proc/meminfo (chỉ có trên Linux):
 *     % RAM = (MemTotal - MemAvailable) / MemTotal * 100
 * MemAvailable là lượng RAM còn dùng được (tính cả cache có thể giải phóng),
 * nên phản ánh đúng hơn MemFree. Trả -1 nếu không đọc được.
 */
static int read_ram_percent(void)
{
    FILE *f = fopen("/proc/meminfo", "r");
    if (f == NULL)
        return -1;

    long long total = -1, avail = -1, value;
    char key[64];
    /* Mỗi dòng dạng "MemTotal:       16318756 kB" */
    while (fscanf(f, "%63s %lld %*[^\n]", key, &value) == 2) {
        if (strcmp(key, "MemTotal:") == 0)
            total = value;
        else if (strcmp(key, "MemAvailable:") == 0)
            avail = value;
    }
    fclose(f);

    if (total <= 0 || avail < 0)
        return -1;
    return clamp_percent((total - avail) * 100 / total);
}

/* Gửi 1 heartbeat. Trả 0 nếu ok, -1 nếu gửi lỗi. */
static int send_heartbeat(int fd, const char *hostname)
{
    int cpu = read_cpu_percent();
    int ram = read_ram_percent();

    /* Hệ thống không có /proc (vd macOS): dùng số ngẫu nhiên để vẫn demo được */
    if (cpu < 0)
        cpu = rand() % 101;     /* 0..100 */
    if (ram < 0)
        ram = rand() % 101;

    char line[MAX_LINE];
    snprintf(line, sizeof(line), "%s %s cpu=%d ram=%d", CMD_HEARTBEAT, hostname, cpu, ram);
    if (send_line(fd, line) < 0)
        return -1;
    printf("[agent] -> %s\n", line);
    return 0;
}

int main(int argc, char *argv[])
{
    /* Tách các cờ "--..." ra khỏi tham số vị trí (server, port, hostname) */
    AgentOptions opt = { 0, 0, 1 };
    const char *pos[3];
    int npos = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--allow-exec") == 0)
            opt.allow_exec = 1;
        else if (strcmp(argv[i], "--allow-power") == 0)
            opt.allow_power = 1;
        else if (strcmp(argv[i], "--no-popup") == 0)
            opt.popup = 0;
        else if (strncmp(argv[i], "--", 2) == 0 || npos == 3) {
            if (strncmp(argv[i], "--", 2) == 0)
                fprintf(stderr, "[agent] tuy chon khong hop le: %s\n", argv[i]);
            print_usage(argv[0]);
            return 1;
        } else
            pos[npos++] = argv[i];
    }
    if (npos != 2 && npos != 3) {
        print_usage(argv[0]);
        return 1;
    }

    const char *server_host = pos[0];
    char *end;
    long port = strtol(pos[1], &end, 10);
    if (*end != '\0' || port <= 0 || port > 65535) {
        fprintf(stderr, "[agent] port khong hop le: %s\n", pos[1]);
        return 1;
    }

    signal(SIGPIPE, SIG_IGN);   /* Server tắt đột ngột: send() trả lỗi thay vì chết */

    /* In từng dòng ngay lập tức, kể cả khi chuyển output vào file (./bin/agent ... > a.log) */
    setvbuf(stdout, NULL, _IOLBF, 0);

    /* Ctrl+C ngắt được select() (không có SA_RESTART) để thoát gọn */
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_sigint;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);

    /* Số ngẫu nhiên chỉ dùng khi không đọc được /proc (xem send_heartbeat) */
    srand((unsigned)(time(NULL) ^ getpid()));   /* Mỗi agent 1 dãy số ngẫu nhiên khác */

    char hostname[MAX_HOSTNAME];
    if (npos == 3) {
        /* Báo lỗi ngay thay vì kết nối rồi mới bị server trả 201 BAD_SYNTAX */
        if (!valid_hostname(pos[2])) {
            fprintf(stderr, "[agent] hostname khong hop le: %s\n", pos[2]);
            fprintf(stderr, "        (1-%d ky tu, chi gom chu, so, '-', '_', '.')\n",
                    MAX_HOSTNAME - 1);
            return 1;
        }
        snprintf(hostname, sizeof(hostname), "%s", pos[2]);
    } else
        get_hostname(hostname, sizeof(hostname));

    printf("[agent] connecting to %s:%ld...\n", server_host, port);
    printf("[agent] quyen: EXEC %s, POWER %s\n",
           opt.allow_exec ? "BAT" : "tat (tra 307)",
           opt.allow_power ? "THAT" : "gia lap");
    int fd = tcp_connect(server_host, (int)port);
    if (fd < 0)
        return 1;

    Conn conn;
    conn_init(&conn, fd);

    /* ---- Bước 1: đăng ký với server ---- */
    char ip[INET_ADDRSTRLEN];
    get_local_ip(fd, ip, sizeof(ip));

    char line[MAX_LINE];
    snprintf(line, sizeof(line), "%s %s %s %s", CMD_HELLO, ROLE_AGENT, hostname, ip);
    if (send_line(fd, line) < 0) {
        fprintf(stderr, "[agent] gui HELLO that bai\n");
        close(fd);
        return 1;
    }
    printf("[agent] -> %s\n", line);

    int n = recv_line(&conn, line, sizeof(line));
    if (n < 0) {
        fprintf(stderr, "[agent] mat ket noi khi cho phan hoi HELLO\n");
        close(fd);
        return 1;
    }
    printf("[agent] <- %s\n", line);
    if (atoi(line) != RES_OK) {     /* atoi đọc số ở đầu chuỗi, vd "304 ..." -> 304 */
        fprintf(stderr, "[agent] server tu choi dang ky: %s\n", line);
        close(fd);
        return 1;
    }
    printf("[agent] dang ky thanh cong: %s (%s)\n", hostname, ip);

    /* ---- Bước 2: gửi heartbeat định kỳ ---- */
    if (send_heartbeat(fd, hostname) < 0) {
        fprintf(stderr, "[agent] mat ket noi toi server\n");
        close(fd);
        return 1;
    }
    time_t next_hb = time(NULL) + HEARTBEAT_INTERVAL;   /* Lúc gửi heartbeat tiếp */

    while (running) {
        /* Vừa chờ đến lúc gửi heartbeat, vừa theo dõi socket: nếu server
         * đóng kết nối, select() báo "đọc được" và recv() trả 0. */
        time_t now = time(NULL);
        struct timeval tv;
        tv.tv_sec = next_hb > now ? next_hb - now : 0;
        tv.tv_usec = 0;

        fd_set readfds;
        FD_ZERO(&readfds);
        FD_SET(fd, &readfds);

        int ready = select(fd + 1, &readfds, NULL, NULL, &tv);
        if (ready < 0) {
            if (errno == EINTR)     /* Ctrl+C: vòng lặp kiểm tra lại running */
                continue;
            perror("select");
            break;
        }

        if (ready > 0) {
            int r = conn_read(&conn);
            if (r <= 0) {
                printf("[agent] mat ket noi toi server, thoat.\n");
                close(fd);
                return 1;
            }
            /* Dòng "JOB ..." -> thực hiện lệnh điều khiển.
             * Dòng khác: HEARTBEAT thành công không có phản hồi, nên đó là báo lỗi -> in ra. */
            while ((n = conn_get_line(&conn, line, sizeof(line))) != STREAM_NO_LINE) {
                if (n < 0)
                    continue;
                if (strncmp(line, CMD_JOB, strlen(CMD_JOB)) == 0 &&
                    (line[strlen(CMD_JOB)] == ' ' || line[strlen(CMD_JOB)] == '\0')) {
                    if (handle_job(fd, line, &opt) < 0) {
                        printf("[agent] mat ket noi toi server, thoat.\n");
                        close(fd);
                        return 1;
                    }
                } else
                    printf("[agent] <- %s\n", line);
            }
        }

        if (time(NULL) >= next_hb) {
            if (send_heartbeat(fd, hostname) < 0) {
                printf("[agent] mat ket noi toi server, thoat.\n");
                close(fd);
                return 1;
            }
            /* Tính từ bây giờ: sau 1 job chạy lâu không gửi dồn nhiều heartbeat */
            next_hb = time(NULL) + HEARTBEAT_INTERVAL;
        }
    }

    /* ---- Ctrl+C: chào server rồi thoát ---- */
    printf("\n[agent] dang thoat...\n");
    if (send_line(fd, CMD_QUIT) == 0 && recv_line(&conn, line, sizeof(line)) >= 0)
        printf("[agent] <- %s\n", line);
    close(fd);
    return 0;
}
