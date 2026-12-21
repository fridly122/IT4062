/*
 * server/main.c - Server trung tâm, phục vụ nhiều client cùng lúc bằng select()
 *
 * Cách dùng: ./bin/server [--agent-key FILE] [--cpu-alert N] [--ram-alert N] <port> [accounts_file]
 *   accounts_file: file tài khoản admin, mặc định accounts.txt (xem accounts.h)
 *   --agent-key FILE: khoá chung của agent (common/keyfile.h), mặc định agent.key.
 *       Có file -> agent phải gửi đúng khoá trong HELLO mới được đăng ký.
 *       Không truyền cờ và không có agent.key -> tắt xác thực agent (có cảnh báo).
 *   --cpu-alert N, --ram-alert N: ngưỡng cảnh báo (%, 1..100), mặc định 90 (xem agents.h).
 *
 * Ý tưởng: chỉ có 1 tiến trình, 1 luồng. select() chờ đến khi có ít nhất
 * 1 socket "sẵn sàng" (có kết nối mới hoặc có dữ liệu), rồi server xử lý
 * lần lượt các socket đó, xong quay lại chờ tiếp.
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

#include "accounts.h"
#include "agents.h"
#include "client.h"
#include "handler.h"
#include "jobs.h"
#include "keyfile.h"
#include "log.h"
#include "protocol.h"
#include "stream.h"

#define BACKLOG   16            /* Số kết nối chờ accept tối đa trong hàng đợi */
#define LOG_FILE  "server.log"
#define ACCOUNTS_FILE "accounts.txt"    /* File tài khoản admin mặc định */
#define AGENT_KEY_FILE "agent.key"      /* File khoá agent mặc định */

Client clients[MAX_CLIENTS];            /* Ô active = 0 là ô trống (xem client.h) */

/* Đổi thành 0 khi nhấn Ctrl+C để thoát vòng lặp chính gọn gàng.
 * volatile sig_atomic_t: kiểu an toàn để sửa trong signal handler. */
static volatile sig_atomic_t running = 1;

static void on_sigint(int sig)
{
    (void)sig;      /* Không dùng tham số: tránh warning */
    running = 0;
}

static void print_usage(const char *prog)
{
    fprintf(stderr, "Usage: %s [--agent-key FILE] [--cpu-alert N] [--ram-alert N] "
                    "<port> [accounts_file]\n", prog);
    fprintf(stderr, "Vi du: %s %d %s\n", prog, DEFAULT_PORT, ACCOUNTS_FILE);
    fprintf(stderr, "       %s --agent-key /etc/monitor/agent.key %d\n", prog, DEFAULT_PORT);
}

/* Tạo socket lắng nghe: socket -> setsockopt -> bind -> listen.
 * Trả fd, hoặc -1 nếu lỗi. */
static int create_listen_socket(int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        perror("socket");
        return -1;
    }

    /* SO_REUSEADDR: cho phép chạy lại server ngay trên cùng port,
     * không phải đợi port được giải phóng (trạng thái TIME_WAIT). */
    int opt = 1;
    if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0) {
        perror("setsockopt");
        close(fd);
        return -1;
    }

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);   /* Nhận kết nối trên mọi card mạng */
    addr.sin_port = htons((unsigned short)port);  /* htons: đổi sang thứ tự byte mạng */

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind");
        close(fd);
        return -1;
    }
    if (listen(fd, BACKLOG) < 0) {
        perror("listen");
        close(fd);
        return -1;
    }
    return fd;
}

/* Đóng kết nối và trả ô về trạng thái trống */
static void close_client(Client *cl, const char *reason)
{
    write_log("disconnect %s:%d (%s)", cl->ip, cl->port, reason);

    int slot = (int)(cl - clients);     /* Vị trí của client trong mảng */

    /* Kết nối của agent bị đóng -> máy chuyển offline (vẫn giữ trong danh sách),
     * job đang chạy trên máy đó kết thúc với 306 AGENT_OFFLINE */
    if (cl->type == CLIENT_AGENT) {
        agent_set_offline(cl->agent_idx, reason);
        jobs_on_agent_closed(slot);
    }
    /* Admin thoát -> huỷ job đang chờ của admin đó */
    if (cl->type == CLIENT_ADMIN)
        jobs_on_admin_closed(slot);

    close(cl->conn.fd);
    cl->active = 0;
}

/* Gọi mỗi vòng lặp (ít nhất 1 lần/giây):
 *   - agent nào quá AGENT_TIMEOUT giây không gửi heartbeat thì coi như đã chết
 *     -> đóng kết nối, chuyển offline;
 *   - job nào quá JOB_TIMEOUT giây chưa có kết quả -> trả 502 cho admin. */
static void check_timeouts(void)
{
    time_t now = time(NULL);
    for (int i = 0; i < MAX_CLIENTS; i++) {
        Client *cl = &clients[i];
        if (!cl->active || cl->type != CLIENT_AGENT)
            continue;
        if (now - agent_get(cl->agent_idx)->last_heartbeat > AGENT_TIMEOUT)
            close_client(cl, "heartbeat timeout");
    }
    jobs_check_timeouts(now);
}

/* Có kết nối mới trên socket lắng nghe: accept và lưu vào ô trống */
static void accept_client(int listen_fd)
{
    struct sockaddr_in addr;
    socklen_t addrlen = sizeof(addr);
    int fd = accept(listen_fd, (struct sockaddr *)&addr, &addrlen);
    if (fd < 0) {
        perror("accept");
        return;
    }

    char ip[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &addr.sin_addr, ip, sizeof(ip));  /* IP dạng số -> chuỗi */
    int port = ntohs(addr.sin_port);

    /* Tìm ô trống */
    int slot = -1;
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (!clients[i].active) {
            slot = i;
            break;
        }
    }

    if (slot < 0) {
        /* Hết chỗ: báo cho client rồi đóng ngay */
        char line[MAX_LINE];
        snprintf(line, sizeof(line), "%d SERVER_FULL", RES_SERVER_FULL);
        send_line(fd, line);
        close(fd);
        write_log("reject %s:%d (server full)", ip, port);
        return;
    }

    Client *cl = &clients[slot];
    memset(cl, 0, sizeof(*cl));
    conn_init(&cl->conn, fd);
    cl->active = 1;
    strcpy(cl->ip, ip);
    cl->port = port;
    write_log("connect %s:%d (slot %d)", ip, port, slot);
}

/* Client có dữ liệu: đọc 1 lần, rồi xử lý hết các dòng hoàn chỉnh trong buffer */
static void handle_client_data(Client *cl)
{
    int n = conn_read(&cl->conn);
    if (n == 0) {
        close_client(cl, "closed by peer");
        return;
    }
    if (n < 0) {
        close_client(cl, "read error or line too long");
        return;
    }

    /* 1 lần recv có thể chứa 0, 1 hoặc nhiều dòng -> lặp đến khi hết dòng */
    char line[MAX_LINE];
    int len;
    while ((len = conn_get_line(&cl->conn, line, sizeof(line))) != STREAM_NO_LINE) {
        if (len == STREAM_TOO_LONG) {
            send_response(cl, RES_LINE_TOO_LONG, "LINE_TOO_LONG");
            continue;
        }
        if (handle_line(cl, line) == HANDLE_CLOSE) {
            close_client(cl, "quit");
            return;     /* Bỏ phần dữ liệu còn lại của client này */
        }
    }
}

int main(int argc, char *argv[])
{
    /* Tách cờ "--..." (kèm giá trị) ra khỏi tham số vị trí (port, accounts_file) */
    const char *pos[2];
    int npos = 0;
    const char *key_file = NULL;            /* NULL = dùng mặc định agent.key nếu có */
    int limits[2] = { DEFAULT_ALERT_CPU, DEFAULT_ALERT_RAM };   /* CPU, RAM */
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--agent-key") == 0 && i + 1 < argc)
            key_file = argv[++i];
        else if ((strcmp(argv[i], "--cpu-alert") == 0 || strcmp(argv[i], "--ram-alert") == 0) &&
                 i + 1 < argc) {
            int which = argv[i][2] == 'r';      /* 0 = cpu, 1 = ram */
            char *e;
            long v = strtol(argv[++i], &e, 10);
            if (*e != '\0' || v < 1 || v > 100) {
                fprintf(stderr, "[server] nguong canh bao phai tu 1 den 100: %s\n", argv[i]);
                return 1;
            }
            limits[which] = (int)v;
        }
        else if (strncmp(argv[i], "--", 2) == 0 || npos == 2) {
            if (strncmp(argv[i], "--", 2) == 0)
                fprintf(stderr, "[server] tuy chon khong hop le: %s\n", argv[i]);
            print_usage(argv[0]);
            return 1;
        } else
            pos[npos++] = argv[i];
    }
    if (npos == 0) {
        print_usage(argv[0]);
        return 1;
    }
    const char *accounts_file = npos == 2 ? pos[1] : ACCOUNTS_FILE;

    char *end;
    long port = strtol(pos[0], &end, 10);
    if (*end != '\0' || port <= 0 || port > 65535) {
        fprintf(stderr, "[server] port khong hop le: %s\n", pos[0]);
        return 1;
    }

    /* Khoá agent: cờ --agent-key thì file bắt buộc phải có; mặc định thì có thể thiếu */
    char key[MAX_AGENT_KEY];
    int kr = key_load(key_file ? key_file : AGENT_KEY_FILE, key, sizeof(key));
    if (kr == KEY_INVALID || (kr == KEY_NO_FILE && key_file != NULL)) {
        fprintf(stderr, "[server] %s file khoa agent: %s (can %d-%d ky tu, khong dau cach)\n",
                kr == KEY_NO_FILE ? "khong mo duoc" : "sai dinh dang",
                key_file ? key_file : AGENT_KEY_FILE, MIN_AGENT_KEY, MAX_AGENT_KEY - 1);
        return 1;
    }
    agent_key_set(kr == KEY_OK ? key : NULL);
    agent_set_alert_limits(limits[0], limits[1]);

    /* Client ngắt đột ngột rồi server send() vào socket đó sẽ sinh SIGPIPE,
     * mặc định làm chết chương trình. Bỏ qua để send() chỉ trả lỗi. */
    signal(SIGPIPE, SIG_IGN);

    /* Ctrl+C: dùng sigaction không có SA_RESTART để select() bị ngắt
     * (trả -1, errno = EINTR) và vòng lặp kiểm tra lại biến running. */
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_sigint;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);

    /* Mở log trước, để cảnh báo khi đọc file tài khoản cũng được ghi vào server.log */
    log_open(LOG_FILE);

    /* Đọc tài khoản admin trước khi mở port: không có tài khoản nào
     * thì không admin nào đăng nhập được, nên dừng luôn và báo lỗi. */
    int n_accounts = accounts_load(accounts_file);
    if (n_accounts < 0) {
        fprintf(stderr, "[server] khong mo duoc file tai khoan: %s\n", accounts_file);
        return 1;
    }
    if (n_accounts == 0) {
        fprintf(stderr, "[server] file %s khong co tai khoan hop le nao\n", accounts_file);
        return 1;
    }

    int listen_fd = create_listen_socket((int)port);
    if (listen_fd < 0)
        return 1;

    write_log("[server] starting on port %ld...", port);
    write_log("[server] loaded %d admin account(s) from %s", n_accounts, accounts_file);
    write_log("[server] alert khi CPU >= %d%% hoac RAM >= %d%% (%d heartbeat lien tiep)",
              limits[0], limits[1], ALERT_SAMPLES);
    if (agent_key_required())
        write_log("[server] agent authentication ON (key from %s)",
                  key_file ? key_file : AGENT_KEY_FILE);
    else
        write_log("[server] WARNING: khong co %s -> agent KHONG can khoa (chi nen dung khi thu)",
                  AGENT_KEY_FILE);

    while (running) {
        /*
         * fd_set: một "tập hợp" các socket (file descriptor) cần theo dõi.
         *   FD_ZERO(&set)     : làm rỗng tập
         *   FD_SET(fd, &set)  : thêm fd vào tập
         *   FD_ISSET(fd, &set): sau select(), hỏi fd có sẵn sàng không
         *
         * select() SỬA TRỰC TIẾP tập truyền vào (chỉ giữ lại các fd sẵn sàng),
         * nên mỗi vòng lặp phải tạo lại tập từ đầu.
         */
        fd_set readfds;
        FD_ZERO(&readfds);

        FD_SET(listen_fd, &readfds);    /* Theo dõi kết nối mới */
        int max_fd = listen_fd;

        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (clients[i].active) {
                int fd = clients[i].conn.fd;
                FD_SET(fd, &readfds);   /* Theo dõi dữ liệu từ client */
                if (fd > max_fd)
                    max_fd = fd;        /* Ghi nhớ fd lớn nhất */
            }
        }

        /*
         * Tham số đầu của select() là (max_fd + 1): select chỉ kiểm tra các fd
         * từ 0 đến max_fd, nên phải biết fd lớn nhất đang theo dõi.
         * 3 tập: đọc / ghi / lỗi. Ở đây chỉ cần tập đọc.
         *
         * Timeout 1 giây: dù không có client nào gửi gì, select() vẫn trả về
         * (ready = 0) sau tối đa 1 giây để server kiểm tra agent quá hạn.
         * Phải gán lại tv mỗi vòng vì trên Linux select() sửa giá trị của tv.
         */
        struct timeval tv;
        tv.tv_sec = 1;
        tv.tv_usec = 0;

        int ready = select(max_fd + 1, &readfds, NULL, NULL, &tv);
        if (ready < 0) {
            if (errno == EINTR)     /* Bị tín hiệu ngắt (vd Ctrl+C) */
                continue;           /* Quay lại kiểm tra running */
            perror("select");
            break;
        }

        /* ready = 0: hết 1 giây mà không có sự kiện, bỏ qua phần xử lý fd */
        if (ready > 0) {
            /* Socket lắng nghe sẵn sàng = có client mới đang chờ accept */
            if (FD_ISSET(listen_fd, &readfds))
                accept_client(listen_fd);

            /* Kiểm tra từng client xem có dữ liệu không */
            for (int i = 0; i < MAX_CLIENTS; i++) {
                if (clients[i].active && FD_ISSET(clients[i].conn.fd, &readfds))
                    handle_client_data(&clients[i]);
            }
        }

        /* Kiểm tra timeout SAU khi xử lý xong readfds: nếu đóng socket trước,
         * accept() có thể cấp lại đúng số fd đó cho client mới, và FD_ISSET
         * cũ sẽ làm server đọc nhầm (recv bị chặn). */
        check_timeouts();
    }

    /* Dọn dẹp khi thoát */
    write_log("[server] shutting down");
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].active)
            close_client(&clients[i], "server shutdown");
    }
    close(listen_fd);
    log_close();
    return 0;
}
