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
 *     --recv-dir D   thư mục lưu file admin gửi xuống (PUT), mặc định ./received
 *     --key-file F   file khoá agent (phải giống file của server), mặc định agent.key
 *                    nếu có. Khoá được gửi trong HELLO để server xác thực agent.
 *
 * Hoạt động:
 *   1. Kết nối server, gửi "HELLO AGENT <hostname> <ip> [<khoá>]", chờ "100 OK".
 *   2. Cứ HEARTBEAT_INTERVAL giây gửi "HEARTBEAT <hostname> cpu=<n> ram=<n>".
 *   3. Nhận "JOB ..." từ server -> thực hiện (agent/jobs.c), trả OUT/END.
 *      "DATA ..."/"EOF ..." là dữ liệu của file đang nhận (JOB PUT).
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
#include "keyfile.h"
#include "sysinfo.h"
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
    fprintf(stderr, "Usage: %s [--allow-exec] [--allow-power] [--no-popup] [--key-file F] "
                    "[--recv-dir D] <server> <port> [hostname]\n", prog);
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

/* Gửi 1 heartbeat. Trả 0 nếu ok, -1 nếu gửi lỗi. */
static int send_heartbeat(int fd, const char *hostname)
{
    static CpuSample prev = { 0, 0 };   /* Lần đọc CPU trước (giữ giữa các lần gọi) */
    int cpu = sysinfo_cpu(&prev);       /* Linux: /proc, macOS: API Mach */
    MemInfo mem = { 0, 0 };
    int ram = sysinfo_mem(&mem);        /* % RAM, kèm MB đã dùng / tổng */

    /* Hệ điều hành khác không đọc được: gửi 0 (giao thức bắt buộc có số) */
    if (cpu < 0)
        cpu = 0;
    if (ram < 0)
        ram = 0;

    char line[MAX_LINE];
    int n = snprintf(line, sizeof(line), "%s %s cpu=%d ram=%d", CMD_HEARTBEAT, hostname, cpu, ram);
    if (mem.total_mb > 0)               /* Trường tuỳ chọn: RAM đã dùng / tổng (MB) */
        snprintf(line + n, sizeof(line) - n, " mem=%lld/%lld", mem.used_mb, mem.total_mb);
    if (send_line(fd, line) < 0)
        return -1;
    printf("[agent] -> %s\n", line);
    return 0;
}

int main(int argc, char *argv[])
{
    /* Tách các cờ "--..." ra khỏi tham số vị trí (server, port, hostname) */
    AgentOptions opt = { 0, 0, 1, NULL };
    const char *pos[3];
    int npos = 0;
    const char *key_file = NULL;        /* NULL = dùng agent.key nếu có */
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--key-file") == 0 && i + 1 < argc)
            key_file = argv[++i];
        else if (strcmp(argv[i], "--recv-dir") == 0 && i + 1 < argc)
            opt.recv_dir = argv[++i];
        else if (strcmp(argv[i], "--allow-exec") == 0)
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

    /* Khoá agent: có --key-file thì file bắt buộc phải có; mặc định agent.key có thể thiếu */
    char key[MAX_AGENT_KEY] = "";
    int kr = key_load(key_file ? key_file : "agent.key", key, sizeof(key));
    if (kr == KEY_INVALID || (kr == KEY_NO_FILE && key_file != NULL)) {
        fprintf(stderr, "[agent] %s file khoa: %s (can %d-%d ky tu, khong dau cach)\n",
                kr == KEY_NO_FILE ? "khong mo duoc" : "sai dinh dang",
                key_file ? key_file : "agent.key", MIN_AGENT_KEY, MAX_AGENT_KEY - 1);
        return 1;
    }

    printf("[agent] connecting to %s:%ld...\n", server_host, port);
    printf("[agent] quyen: EXEC %s, POWER %s; khoa agent: %s\n",
           opt.allow_exec ? "BAT" : "tat (tra 307)",
           opt.allow_power ? "THAT" : "gia lap",
           key[0] ? (key_file ? key_file : "agent.key") : "khong co");
    int fd = tcp_connect(server_host, (int)port);
    if (fd < 0)
        return 1;

    Conn conn;
    conn_init(&conn, fd);

    /* ---- Bước 1: đăng ký với server ---- */
    char ip[INET_ADDRSTRLEN];
    get_local_ip(fd, ip, sizeof(ip));

    char line[MAX_LINE];
    int hl = snprintf(line, sizeof(line), "%s %s %s %s", CMD_HELLO, ROLE_AGENT, hostname, ip);
    printf("[agent] -> %s%s\n", line, key[0] ? " <khoa>" : "");   /* Không in khoá */
    if (key[0])
        snprintf(line + hl, sizeof(line) - hl, " %s", key);
    if (send_line(fd, line) < 0) {
        fprintf(stderr, "[agent] gui HELLO that bai\n");
        close(fd);
        return 1;
    }

    int n = recv_line(&conn, line, sizeof(line));
    if (n < 0) {
        fprintf(stderr, "[agent] mat ket noi khi cho phan hoi HELLO\n");
        close(fd);
        return 1;
    }
    printf("[agent] <- %s\n", line);
    if (atoi(line) != RES_OK) {     /* atoi đọc số ở đầu chuỗi, vd "304 ..." -> 304 */
        fprintf(stderr, "[agent] server tu choi dang ky: %s\n", line);
        if (atoi(line) == RES_WRONG_PASS)
            fprintf(stderr, "[agent] sai hoac thieu khoa agent: dung --key-file voi file "
                            "giong agent.key cua server\n");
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
                int r = 0, handled = 1;
                if (strncmp(line, CMD_JOB, strlen(CMD_JOB)) == 0 &&
                    (line[strlen(CMD_JOB)] == ' ' || line[strlen(CMD_JOB)] == '\0'))
                    r = handle_job(fd, line, &opt);
                else if (strncmp(line, CMD_DATA " ", strlen(CMD_DATA) + 1) == 0 ||
                         strncmp(line, CMD_EOF " ", strlen(CMD_EOF) + 1) == 0)
                    r = handle_transfer(fd, line);      /* Dữ liệu file (PUT), không in */
                else
                    handled = 0;
                if (r < 0) {
                    printf("[agent] mat ket noi toi server, thoat.\n");
                    close(fd);
                    return 1;
                }
                if (!handled)
                    printf("[agent] <- %s\n", line);
            }
        }

        transfer_check_timeout();      /* File nhận dở quá lâu không có dữ liệu -> bỏ */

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
