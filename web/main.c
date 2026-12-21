/*
 * web/main.c - Giao diện web cho admin (dashboard trên trình duyệt)
 *
 * Cách dùng: ./bin/web <server> <port> [http_port]
 *   server, port: server giám sát (IP hoặc tên miền), giống bin/admin
 *   http_port   : port của giao diện web, mặc định 8080
 * Mở trình duyệt: http://localhost:8080
 *
 * Mô hình:
 *   trình duyệt --HTTP--> bin/web --giao thức của nhóm (TCP)--> bin/server --> agent
 *   bin/web vừa là HTTP server (tự cài trên socket, web/http.c) cho trình duyệt,
 *   vừa là 1 admin của server giám sát (web/upstream.c).
 *
 * API (JSON) cho trang web/index.html:
 *   GET  /api/session                      -> đã đăng nhập chưa
 *   POST /api/login   user=..&pass=..      -> LOGIN tới server, tạo phiên (cookie "sid")
 *   POST /api/logout
 *   GET  /api/agents                       -> LIST_AGENTS
 *   GET  /api/alerts                       -> ALERTS (lịch sử cảnh báo vượt ngưỡng)
 *   POST /api/job     type=..&host=..&arg=.. -> NOTIFY / PS / POWER / EXEC / KILL
 *
 * Mỗi kết nối HTTP được xử lý trong 1 thread riêng (pthread): 1 lệnh EXEC chờ tới 10 giây
 * không làm treo việc cập nhật bảng máy. Chỉ nghe trên 127.0.0.1 (máy chạy bin/web) vì
 * giao diện không mã hoá.
 */

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/time.h>

#include "http.h"
#include "protocol.h"
#include "upstream.h"

#define DEFAULT_HTTP_PORT 8080
#define MAX_SESSIONS      16
#define LIST_TIMEOUT      5                 /* Giây chờ server trả LIST */
#define JOB_WAIT          (JOB_TIMEOUT + 5) /* Server tự trả 502 sau JOB_TIMEOUT giây */
#define PAGE_FILE         "web/index.html"

static volatile sig_atomic_t running = 1;

static const char *server_host;
static int server_port;
static char *page;                          /* Nội dung index.html */
static size_t page_len;

/* Phiên đăng nhập của trình duyệt: cookie sid -> tài khoản dùng để LOGIN tới server */
typedef struct {
    int    used;
    char   sid[33];
    char   user[MAX_USERNAME];
    char   pass[MAX_PASSWORD];
    time_t last_used;
} Session;

static Session sessions[MAX_SESSIONS];
static pthread_mutex_t sessions_mu = PTHREAD_MUTEX_INITIALIZER;

/* 1 kết nối dùng chung để lấy danh sách máy (trình duyệt hỏi 2 giây/lần,
 * giữ kết nối để server không phải LOGIN lại mỗi lần) */
static Upstream list_conn;
static pthread_mutex_t list_mu = PTHREAD_MUTEX_INITIALIZER;

static void on_sigint(int sig)
{
    (void)sig;
    running = 0;
}

/* ==================== Phiên đăng nhập ==================== */

static void new_sid(char out[33])
{
    unsigned char rnd[16];
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0 || read(fd, rnd, sizeof(rnd)) != (ssize_t)sizeof(rnd)) {
        for (size_t i = 0; i < sizeof(rnd); i++)    /* Dự phòng (gần như không xảy ra) */
            rnd[i] = (unsigned char)rand();
    }
    if (fd >= 0)
        close(fd);
    for (int i = 0; i < 16; i++)
        snprintf(out + 2 * i, 3, "%02x", rnd[i]);
}

/* Tạo phiên mới (bảng đầy thì thay phiên lâu không dùng nhất), ghi sid vào out */
static void session_create(const char *user, const char *pass, char out[33])
{
    pthread_mutex_lock(&sessions_mu);
    int idx = 0;
    for (int i = 0; i < MAX_SESSIONS; i++) {
        if (!sessions[i].used) {
            idx = i;
            break;
        }
        if (sessions[i].last_used < sessions[idx].last_used)
            idx = i;
    }
    Session *s = &sessions[idx];
    memset(s, 0, sizeof(*s));
    s->used = 1;
    new_sid(s->sid);
    snprintf(s->user, sizeof(s->user), "%s", user);
    snprintf(s->pass, sizeof(s->pass), "%s", pass);
    s->last_used = time(NULL);
    memcpy(out, s->sid, 33);
    pthread_mutex_unlock(&sessions_mu);
}

/* Tìm phiên theo sid, copy tài khoản ra user/pass. Trả 1 nếu có. */
static int session_get(const char *sid, char *user, char *pass)
{
    int found = 0;
    pthread_mutex_lock(&sessions_mu);
    for (int i = 0; i < MAX_SESSIONS && sid[0]; i++) {
        if (sessions[i].used && strcmp(sessions[i].sid, sid) == 0) {
            sessions[i].last_used = time(NULL);
            if (user)
                strcpy(user, sessions[i].user);
            if (pass)
                strcpy(pass, sessions[i].pass);
            found = 1;
            break;
        }
    }
    pthread_mutex_unlock(&sessions_mu);
    return found;
}

static void session_delete(const char *sid)
{
    pthread_mutex_lock(&sessions_mu);
    for (int i = 0; i < MAX_SESSIONS && sid[0]; i++)
        if (sessions[i].used && strcmp(sessions[i].sid, sid) == 0)
            memset(&sessions[i], 0, sizeof(sessions[i]));
    pthread_mutex_unlock(&sessions_mu);
}

/* ==================== Kiểm tra dữ liệu nhập ==================== */

/* 1 từ: ký tự in được, không có dấu cách, độ dài 1..max-1 */
static int valid_word(const char *s, size_t max)
{
    size_t n = strlen(s);
    if (n == 0 || n >= max)
        return 0;
    for (; *s; s++)
        if (*s <= ' ' || *s > '~')
            return 0;
    return 1;
}

/* Nội dung tự do (thông báo, câu lệnh): ký tự điều khiển -> dấu cách. Trả 0 nếu rỗng. */
static int clean_text(char *s)
{
    int has = 0;
    for (; *s; s++) {
        if ((unsigned char)*s < 32 || *s == 127)
            *s = ' ';
        if (*s != ' ')
            has = 1;
    }
    return has;
}

/* ==================== Trả JSON ==================== */

static void send_json(int fd, int status, Buf *b, const char *extra_headers)
{
    http_send(fd, status, "application/json; charset=utf-8", extra_headers, b->data, b->len);
}

static void send_error(int fd, int status, const char *msg)
{
    Buf b;
    buf_init(&b);
    buf_append(&b, "{\"ok\":false,\"error\":");
    buf_json_str(&b, msg);
    buf_append(&b, "}");
    send_json(fd, status, &b, NULL);
    buf_free(&b);
}

/* ==================== Các API ==================== */

static int api_session(int fd, const HttpRequest *req)
{
    char user[MAX_USERNAME];
    Buf b;
    buf_init(&b);
    buf_printf(&b, "{\"server\":\"%s:%d\",\"logged_in\":", server_host, server_port);
    if (session_get(req->sid, user, NULL)) {
        buf_append(&b, "true,\"user\":");
        buf_json_str(&b, user);
    } else
        buf_append(&b, "false");
    buf_append(&b, "}");
    send_json(fd, 200, &b, NULL);
    buf_free(&b);
    return 200;
}

static int api_login(int fd, const HttpRequest *req)
{
    char user[64], pass[64];
    if (form_get(req->body, "user", user, sizeof(user)) < 0 ||
        form_get(req->body, "pass", pass, sizeof(pass)) < 0 ||
        !valid_word(user, MAX_USERNAME) || !valid_word(pass, MAX_PASSWORD)) {
        send_error(fd, 400, "Username/password phải 1-31 ký tự, không có dấu cách.");
        return 400;
    }

    /* Thử LOGIN tới server giám sát bằng tài khoản này */
    Upstream u;
    int r = up_open(&u, server_host, server_port, user, pass, LIST_TIMEOUT);
    if (r == UP_UNREACHABLE) {
        send_error(fd, 502, "Không kết nối được tới server giám sát.");
        return 502;
    }
    if (r == UP_WRONG_PASS) {
        send_error(fd, 401, "Sai username hoặc password.");
        return 401;
    }
    up_close(&u);

    char sid[33], cookie[128];
    session_create(user, pass, sid);
    /* HttpOnly: JavaScript không đọc được cookie; SameSite=Strict: trang khác không gửi kèm */
    snprintf(cookie, sizeof(cookie),
             "Set-Cookie: sid=%s; Path=/; HttpOnly; SameSite=Strict\r\n", sid);
    Buf b;
    buf_init(&b);
    buf_append(&b, "{\"ok\":true,\"user\":");
    buf_json_str(&b, user);
    buf_append(&b, "}");
    send_json(fd, 200, &b, cookie);
    buf_free(&b);
    return 200;
}

static int api_logout(int fd, const HttpRequest *req)
{
    session_delete(req->sid);
    Buf b;
    buf_init(&b);
    buf_append(&b, "{\"ok\":true}");
    send_json(fd, 200, &b, "Set-Cookie: sid=; Path=/; Max-Age=0\r\n");
    buf_free(&b);
    return 200;
}

/* Mỗi dòng LIST "<host> <status> <cpu> <ram> <ip> <last_seen> [<mem_used> <mem_total> <alert>]"
 * -> 1 object JSON. mem_used/mem_total (MB) = null nếu là "-" hoặc không có;
 * alert: mảng ["cpu"], ["ram"], ["cpu","ram"] hoặc [] */
static void list_line_to_json(const char *line, void *ctx)
{
    Buf *b = ctx;
    char host[MAX_HOSTNAME], status[16], cpu[8], ram[8], ip[48];
    char used_s[24] = "-", total_s[24] = "-", alert[16] = "-";
    long seen;
    if (sscanf(line, "%63s %15s %7s %7s %47s %ld %23s %23s %15s", host, status, cpu, ram, ip,
               &seen, used_s, total_s, alert) < 6)
        return;
    long used = atol(used_s), total = atol(total_s);        /* "-" -> 0 */
    if (b->data[b->len - 1] == '}')
        buf_append(b, ",");
    buf_append(b, "{\"host\":");
    buf_json_str(b, host);
    buf_append(b, ",\"status\":");
    buf_json_str(b, status);
    buf_printf(b, ",\"cpu\":%s,\"ram\":%s,\"ip\":",
               strcmp(cpu, "-") == 0 ? "null" : cpu, strcmp(ram, "-") == 0 ? "null" : ram);
    buf_json_str(b, ip);
    buf_printf(b, ",\"seen\":%ld,", seen);
    if (total > 0)
        buf_printf(b, "\"mem_used\":%ld,\"mem_total\":%ld,", used, total);
    else
        buf_append(b, "\"mem_used\":null,\"mem_total\":null,");
    buf_printf(b, "\"alert\":[%s%s%s]}", strstr(alert, "cpu") ? "\"cpu\"" : "",
               strstr(alert, "cpu") && strstr(alert, "ram") ? "," : "",
               strstr(alert, "ram") ? "\"ram\"" : "");
}

/* Mỗi dòng ALERTS "<giây_trước> <host> cpu|ram on|off <giá_trị> <ngưỡng>" -> 1 object JSON */
static void alert_line_to_json(const char *line, void *ctx)
{
    Buf *b = ctx;
    long ago;
    char host[MAX_HOSTNAME], metric[8], state[8];
    int value, limit;
    if (sscanf(line, "%ld %63s %7s %7s %d %d", &ago, host, metric, state, &value, &limit) != 6)
        return;
    if (b->data[b->len - 1] == '}')
        buf_append(b, ",");
    buf_printf(b, "{\"ago\":%ld,\"host\":", ago);
    buf_json_str(b, host);
    buf_printf(b, ",\"metric\":\"%s\",\"on\":%s,\"value\":%d,\"limit\":%d}",
               strcmp(metric, "cpu") == 0 ? "cpu" : "ram", strcmp(state, "on") == 0 ? "true" : "false",
               value, limit);
}

/* Gửi 1 lệnh trả nhiều dòng (LIST_AGENTS, ALERTS) qua kết nối dùng chung list_conn,
 * ghép kết quả vào JSON {"ok":true,"<key>":[...]} và trả cho trình duyệt. */
static int list_api(int fd, const HttpRequest *req, const char *cmd, const char *key,
                    up_line_cb to_json)
{
    char user[MAX_USERNAME], pass[MAX_PASSWORD];
    if (!session_get(req->sid, user, pass)) {
        send_error(fd, 401, "Chưa đăng nhập.");
        return 401;
    }

    Buf b;
    buf_init(&b);
    buf_printf(&b, "{\"ok\":true,\"%s\":[", key);
    size_t start = b.len;
    char head[MAX_LINE];
    int code = UP_UNREACHABLE;

    pthread_mutex_lock(&list_mu);
    /* Thử tối đa 2 lần: kết nối cũ có thể đã bị server đóng (vd server khởi động lại) */
    for (int attempt = 0; attempt < 2 && code == UP_UNREACHABLE; attempt++) {
        if (!list_conn.open &&
            up_open(&list_conn, server_host, server_port, user, pass, LIST_TIMEOUT) != 0)
            break;
        code = up_request(&list_conn, cmd, head, sizeof(head), to_json, &b);
        if (code == UP_UNREACHABLE)     /* Bỏ phần đã ghép dở, thử lại */
            b.data[b.len = start] = '\0';
    }
    pthread_mutex_unlock(&list_mu);

    int status = 200;
    if (code == RES_LIST) {
        buf_append(&b, "]}");
        send_json(fd, 200, &b, NULL);
    } else {
        status = 502;
        send_error(fd, 502, "Mất kết nối tới server giám sát.");
    }
    buf_free(&b);
    return status;
}

static int api_agents(int fd, const HttpRequest *req)
{
    return list_api(fd, req, CMD_LIST_AGENTS, "agents", list_line_to_json);
}

static int api_alerts(int fd, const HttpRequest *req)
{
    return list_api(fd, req, CMD_ALERTS, "alerts", alert_line_to_json);
}

/* Gom các dòng output của job thành mảng JSON */
static void job_line_to_json(const char *line, void *ctx)
{
    Buf *b = ctx;
    if (b->data[b->len - 1] != '[')
        buf_append(b, ",");
    buf_json_str(b, line);
}

static int api_job(int fd, const HttpRequest *req)
{
    char user[MAX_USERNAME], pass[MAX_PASSWORD];
    if (!session_get(req->sid, user, pass)) {
        send_error(fd, 401, "Chưa đăng nhập.");
        return 401;
    }

    /* host: 1 máy, hoặc với NOTIFY: "*" / "pc01,pc02,..." (server kiểm tra từng tên) */
    char type[16], host[MAX_LINE], arg[MAX_LINE];
    if (form_get(req->body, "type", type, sizeof(type)) < 0 ||
        form_get(req->body, "host", host, sizeof(host)) < 0 ||
        !valid_word(host, strcmp(type, CMD_NOTIFY) == 0 ? sizeof(host) : MAX_HOSTNAME)) {
        send_error(fd, 400, "Thiếu hoặc sai loại lệnh / tên máy.");
        return 400;
    }
    if (form_get(req->body, "arg", arg, sizeof(arg)) < 0)
        arg[0] = '\0';

    char cmd[MAX_LINE * 3];
    if (strcmp(type, CMD_PS) == 0)
        snprintf(cmd, sizeof(cmd), "%s %s", CMD_PS, host);
    else if (strcmp(type, CMD_POWER) == 0 &&
             (strcmp(arg, POWER_SHUTDOWN) == 0 || strcmp(arg, POWER_REBOOT) == 0))
        snprintf(cmd, sizeof(cmd), "%s %s %s", CMD_POWER, host, arg);
    else if (strcmp(type, CMD_KILL) == 0 && arg[0] && strspn(arg, "0123456789") == strlen(arg) &&
             strlen(arg) <= 9)
        snprintf(cmd, sizeof(cmd), "%s %s %s", CMD_KILL, host, arg);
    else if ((strcmp(type, CMD_NOTIFY) == 0 || strcmp(type, CMD_EXEC) == 0) && clean_text(arg))
        snprintf(cmd, sizeof(cmd), "%s %s %s", type, host, arg);
    else {
        send_error(fd, 400, "Lệnh không hợp lệ hoặc nội dung trống.");
        return 400;
    }
    if (strlen(cmd) + 2 > MAX_LINE - 16) {      /* Chừa chỗ cho "JOB <id> " phía server */
        send_error(fd, 400, "Nội dung quá dài.");
        return 400;
    }

    /* Mỗi job 1 kết nối riêng: nhiều job chạy song song được (vd gửi thông báo cho cả phòng) */
    Upstream u;
    int r = up_open(&u, server_host, server_port, user, pass, JOB_WAIT);
    if (r != 0) {
        send_error(fd, 502, "Không kết nối được tới server giám sát.");
        return 502;
    }
    Buf b;
    buf_init(&b);
    buf_append(&b, "{\"ok\":true,\"lines\":[");
    char head[MAX_LINE];
    int code = up_request(&u, cmd, head, sizeof(head), job_line_to_json, &b);
    up_close(&u);

    int status = 200;
    if (code == UP_UNREACHABLE) {
        status = 502;
        send_error(fd, 502, "Mất kết nối tới server giám sát.");
    } else {
        char name[32] = "";
        sscanf(head, "%*d %31s", name);
        buf_printf(&b, "],\"code\":%d,\"name\":", code);
        buf_json_str(&b, name);
        buf_append(&b, "}");
        send_json(fd, 200, &b, NULL);
    }
    buf_free(&b);
    return status;
}

/* ==================== Xử lý 1 kết nối HTTP ==================== */

/* Bảng đường dẫn API -> method -> hàm xử lý */
typedef struct {
    const char *path;
    const char *method;
    int (*fn)(int fd, const HttpRequest *req);
} Route;

static const Route routes[] = {
    { "/api/session", "GET",  api_session },
    { "/api/login",   "POST", api_login },
    { "/api/logout",  "POST", api_logout },
    { "/api/agents",  "GET",  api_agents },
    { "/api/alerts",  "GET",  api_alerts },
    { "/api/job",     "POST", api_job },
};

/* Trả mã HTTP đã gửi (để ghi log) */
static int route(int fd, const HttpRequest *req)
{
    if (strcmp(req->path, "/") == 0 || strcmp(req->path, "/index.html") == 0) {
        if (strcmp(req->method, "GET") != 0) {
            send_error(fd, 405, "Method không hợp lệ.");
            return 405;
        }
        http_send(fd, 200, "text/html; charset=utf-8", NULL, page, page_len);
        return 200;
    }
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        if (strcmp(req->path, routes[i].path) != 0)
            continue;
        if (strcmp(req->method, routes[i].method) != 0) {
            send_error(fd, 405, "Method không hợp lệ.");
            return 405;
        }
        return routes[i].fn(fd, req);
    }
    send_error(fd, 404, "Không tìm thấy.");
    return 404;
}

/* Thread xử lý 1 kết nối HTTP: đọc 1 request, trả lời, đóng */
static void *client_thread(void *arg)
{
    int fd = *(int *)arg;
    free(arg);

    /* Trình duyệt mở kết nối mà không gửi gì: tối đa 10 giây rồi bỏ */
    struct timeval tv = { 10, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    HttpRequest *req = malloc(sizeof(HttpRequest));     /* ~8 KB: không để trên stack thread */
    if (req != NULL) {
        int r = http_read_request(fd, req);
        if (r == 0) {
            int status = route(fd, req);
            /* Không log /api/agents (2 giây/lần) cho đỡ rối */
            if (strcmp(req->path, "/api/agents") != 0 || status != 200)
                printf("[web] %s %s -> %d\n", req->method, req->path, status);
        } else if (r == -2) {
            send_error(fd, 400, "Request không hợp lệ.");
            printf("[web] request khong hop le -> 400\n");
        }
        free(req);
    }
    close(fd);
    return NULL;
}

/* Đọc file giao diện vào bộ nhớ. Thử ở thư mục hiện tại, rồi cạnh file chạy (../web/) */
static int load_page(const char *argv0)
{
    char alt[1024];
    const char *slash = strrchr(argv0, '/');
    snprintf(alt, sizeof(alt), "%.*s/../%s", slash ? (int)(slash - argv0) : 1,
             slash ? argv0 : ".", PAGE_FILE);
    const char *paths[] = { PAGE_FILE, alt };

    for (int i = 0; i < 2; i++) {
        FILE *f = fopen(paths[i], "rb");
        if (f == NULL)
            continue;
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        page = malloc((size_t)n + 1);
        if (page == NULL || fread(page, 1, (size_t)n, f) != (size_t)n) {
            fclose(f);
            return -1;
        }
        fclose(f);
        page_len = (size_t)n;
        return 0;
    }
    return -1;
}

static void print_usage(const char *prog)
{
    fprintf(stderr, "Usage: %s <server> <port> [http_port]\n", prog);
    fprintf(stderr, "Vi du: %s 127.0.0.1 %d   -> mo http://localhost:%d\n",
            prog, DEFAULT_PORT, DEFAULT_HTTP_PORT);
}

/* Đọc số port 1..65535, trả -1 nếu sai */
static int parse_port(const char *s)
{
    char *end;
    long v = strtol(s, &end, 10);
    return (*end != '\0' || v <= 0 || v > 65535) ? -1 : (int)v;
}

int main(int argc, char *argv[])
{
    if (argc != 3 && argc != 4) {
        print_usage(argv[0]);
        return 1;
    }
    server_host = argv[1];
    server_port = parse_port(argv[2]);
    int http_port = argc == 4 ? parse_port(argv[3]) : DEFAULT_HTTP_PORT;
    if (server_port < 0 || http_port < 0) {
        fprintf(stderr, "[web] port khong hop le\n");
        return 1;
    }
    if (load_page(argv[0]) < 0) {
        fprintf(stderr, "[web] khong doc duoc %s (hay chay tu thu muc goc cua project)\n",
                PAGE_FILE);
        return 1;
    }

    signal(SIGPIPE, SIG_IGN);
    setvbuf(stdout, NULL, _IOLBF, 0);
    struct sigaction sa;                /* Ctrl+C ngắt được accept() để thoát gọn */
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_sigint;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    /* Socket lắng nghe HTTP, chỉ trên 127.0.0.1 */
    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    int opt = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons((unsigned short)http_port);
    if (bind(lfd, (struct sockaddr *)&addr, sizeof(addr)) < 0 || listen(lfd, 16) < 0) {
        perror("[web] bind/listen");
        close(lfd);
        return 1;
    }

    printf("[web] server giam sat: %s:%d\n", server_host, server_port);
    printf("[web] mo trinh duyet: http://localhost:%d  (Ctrl+C de thoat)\n", http_port);

    while (running) {
        int fd = accept(lfd, NULL, NULL);
        if (fd < 0) {
            if (errno == EINTR)
                continue;               /* Ctrl+C: kiểm tra lại running */
            perror("accept");
            continue;
        }
        int *arg = malloc(sizeof(int));
        pthread_t th;
        if (arg == NULL) {
            close(fd);
            continue;
        }
        *arg = fd;
        if (pthread_create(&th, NULL, client_thread, arg) != 0) {
            free(arg);
            close(fd);
            continue;
        }
        pthread_detach(th);             /* Thread tự giải phóng khi xong */
    }

    printf("\n[web] dang thoat...\n");
    close(lfd);
    pthread_mutex_lock(&list_mu);
    up_close(&list_conn);
    pthread_mutex_unlock(&list_mu);
    free(page);
    return 0;
}
