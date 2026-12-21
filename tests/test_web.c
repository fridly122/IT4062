/*
 * tests/test_web.c - Unit test cho web/http.c (HTTP tối giản) và web/upstream.c
 *
 * Chạy: make test
 */

#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/wait.h>

#include "coverage.h"
#include "http.h"
#include "protocol.h"
#include "upstream.h"
#include "test_util.h"

static char out[64 * 1024];

/* Gửi raw vào 1 đầu socketpair (rồi đóng nếu close_after), đọc request ở đầu kia */
static int parse_raw(const char *raw, size_t len, HttpRequest *req, int close_after)
{
    int sv[2];
    socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    int size = 256 * 1024;      /* Buffer gửi đủ lớn để gửi hết trước khi đọc (cùng 1 luồng) */
    setsockopt(sv[0], SOL_SOCKET, SO_SNDBUF, &size, sizeof(size));
    send_all(sv[0], raw, (int)len);
    if (close_after)
        shutdown(sv[0], SHUT_WR);
    int r = http_read_request(sv[1], req);
    close(sv[0]);
    close(sv[1]);
    return r;
}

static void test_request(void)
{
    static HttpRequest req;
    const char *get = "GET /api/agents?x=1 HTTP/1.1\r\nHost: a\r\n"
                      "Cookie: theme=dark; sid=abc123; z=9\r\n\r\n";
    CHECK("GET: method, path (bo query), cookie sid",
          parse_raw(get, strlen(get), &req, 0) == 0 && strcmp(req.method, "GET") == 0 &&
          strcmp(req.path, "/api/agents") == 0 && strcmp(req.sid, "abc123") == 0 && req.body_len == 0);

    const char *post = "POST /api/login HTTP/1.1\r\ncontent-length: 22\r\n\r\nuser=admin&pass=123456";
    CHECK("POST: header khong phan biet hoa thuong, doc du body",
          parse_raw(post, strlen(post), &req, 0) == 0 && strcmp(req.body, "user=admin&pass=123456") == 0
          && req.sid[0] == '\0');

    /* Body đến sau (gửi 2 lần) */
    int sv[2];
    socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    const char *head = "POST /x HTTP/1.0\r\nContent-Length: 10\r\n\r\nabc";
    send_all(sv[0], head, (int)strlen(head));
    send_all(sv[0], "defghij", 7);
    CHECK("POST: body chia nhieu lan recv", http_read_request(sv[1], &req) == 0 &&
          strcmp(req.body, "abcdefghij") == 0);
    close(sv[0]);
    close(sv[1]);

    const char *bad[] = {
        "GARBAGE\r\n\r\n", "GET nopath HTTP/1.1\r\n\r\n", "GET / FTP/1.0\r\n\r\n",
        "VERYLONGMETHOD / HTTP/1.1\r\n\r\n", "POST / HTTP/1.1\r\nContent-Length: abc\r\n\r\n",
        "POST / HTTP/1.1\r\nContent-Length: 99999\r\n\r\n",
    };
    int all = 1;
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
        all = all && parse_raw(bad[i], strlen(bad[i]), &req, 1) == -2;
    CHECK("request sai dinh dang (6 truong hop) -> -2", all);

    char longpath[400] = "GET /";
    memset(longpath + 5, 'a', 300);
    strcpy(longpath + 305, " HTTP/1.1\r\n\r\n");
    CHECK("duong dan qua dai -> -2", parse_raw(longpath, strlen(longpath), &req, 1) == -2);

    static char huge[HTTP_MAX_HEADER + 100];
    memset(huge, 'h', sizeof(huge));
    CHECK("phan dau qua HTTP_MAX_HEADER -> -2", parse_raw(huge, sizeof(huge), &req, 1) == -2);

    CHECK("dong ket noi truoc khi het phan dau -> -1",
          parse_raw("GET / HTTP/1.1\r\n", 16, &req, 1) == -1);
    const char *cut = "POST / HTTP/1.1\r\nContent-Length: 50\r\n\r\nabc";
    CHECK("dong ket noi khi body chua du -> -1", parse_raw(cut, strlen(cut), &req, 1) == -1);
}

static void test_form(void)
{
    char v[64];
    const char *body = "type=NOTIFY&host=pc01&arg=Xin+ch%C3%A0o%2C+l%C6%B0u+b%C3%A0i&empty=&flag";
    CHECK("form_get: lay dung gia tri", form_get(body, "host", v, sizeof(v)) == 0 && strcmp(v, "pc01") == 0);
    CHECK("form_get: giai ma + va %XX (UTF-8)", form_get(body, "arg", v, sizeof(v)) == 0 &&
          strcmp(v, "Xin chào, lưu bài") == 0);
    CHECK("form_get: gia tri rong / key khong co '='",
          form_get(body, "empty", v, sizeof(v)) == 0 && v[0] == '\0' &&
          form_get(body, "flag", v, sizeof(v)) == 0 && v[0] == '\0');
    CHECK("form_get: key khong ton tai, key la tien to cua key khac -> -1",
          form_get(body, "nope", v, sizeof(v)) == -1 && form_get(body, "ty", v, sizeof(v)) == -1);
    CHECK("form_get: gia tri qua dai -> -1", form_get("a=0123456789", "a", v, 5) == -1);
    CHECK("form_get: %% sai giu nguyen", form_get("a=50%25+%zz%4", "a", v, sizeof(v)) == 0 &&
          strcmp(v, "50% %zz%4") == 0);
}

#define JSON_EXPECT "{\"a\\\"b\\\\c\\u000a\\u0009\\u0001 tiếng Việt\",42,xxx"

static void test_buf(void)
{
    Buf b;
    buf_init(&b);
    buf_append(&b, "{");
    buf_json_str(&b, "a\"b\\c\n\t\x01 tiếng Việt");
    buf_printf(&b, ",%d", 42);
    char big[2000];
    memset(big, 'x', sizeof(big) - 1);
    big[sizeof(big) - 1] = '\0';
    buf_printf(&b, ",%s}", big);               /* Dài hơn bộ đệm tạm 512 byte */
    CHECK("buf_json_str: escape \" \\ va ky tu dieu khien, giu UTF-8",
          strncmp(b.data, JSON_EXPECT, strlen(JSON_EXPECT)) == 0);
    CHECK("buf_printf: chuoi dai, buffer tu tang", b.len == strlen(b.data) && b.data[b.len - 1] == '}' &&
          b.len > 2000);
    buf_free(&b);
    CHECK("buf_free: dat ve rong", b.data == NULL && b.len == 0);
}

static void test_send(void)
{
    int sv[2];
    socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    http_send(sv[0], 404, "application/json", "Set-Cookie: a=1\r\n", "{}", 2);
    read_avail(sv[1], out, sizeof(out), 50);
    CHECK("http_send: dong trang thai, header, body",
          strncmp(out, "HTTP/1.1 404 Not Found\r\n", 24) == 0 && strstr(out, "Content-Length: 2\r\n") &&
          strstr(out, "Set-Cookie: a=1\r\n\r\n{}") && strstr(out, "Connection: close"));
    int codes[] = { 200, 400, 401, 405, 502, 503 };
    const char *texts[] = { "OK", "Bad Request", "Unauthorized", "Method Not Allowed", "Bad Gateway",
                            "Internal Server Error" };
    int all = 1;
    for (int i = 0; i < 6; i++) {
        http_send(sv[0], codes[i], "text/plain", NULL, "", 0);
        read_avail(sv[1], out, sizeof(out), 50);
        char expect[64];
        snprintf(expect, sizeof(expect), "HTTP/1.1 %d %s\r\n", codes[i], texts[i]);
        all = all && strncmp(out, expect, strlen(expect)) == 0;
    }
    CHECK("http_send: ten cac ma trang thai", all);
    close(sv[1]);
    http_send(sv[0], 200, "text/plain", NULL, "x", 1);   /* Bên kia đã đóng: không crash */
    CHECK("http_send vao socket da dong: khong crash", 1);
    close(sv[0]);
}

static void test_upstream(void)
{
    Upstream u = { .open = 0 };
    char head[MAX_LINE];
    CHECK("up_request khi chua ket noi -> UP_UNREACHABLE",
          up_request(&u, "LIST_AGENTS", head, sizeof(head), NULL, NULL) == UP_UNREACHABLE);
    up_close(&u);                               /* Chưa mở: không làm gì */
    CHECK("up_open toi port khong co server -> UP_UNREACHABLE",
          up_open(&u, "127.0.0.1", 1, "a", "b", 1) == UP_UNREACHABLE);

    /* Server giả trả phản hồi nhiều dòng sai định dạng -> coi như mất kết nối */
    int sv[2];
    socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    conn_init(&u.conn, sv[0]);
    u.open = 1;
    send_line(sv[1], "120 LIST abc");
    CHECK("phan hoi nhieu dong sai dinh dang -> UP_UNREACHABLE, dong ket noi",
          up_request(&u, "LIST_AGENTS", head, sizeof(head), NULL, NULL) == UP_UNREACHABLE && !u.open);
    close(sv[1]);

    socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    conn_init(&u.conn, sv[0]);
    u.open = 1;
    send_line(sv[1], "130 RESULT 2");
    send_line(sv[1], "dong 1");
    shutdown(sv[1], SHUT_WR);                   /* Thiếu dòng thứ 2 */
    CHECK("mat ket noi giua phan hoi nhieu dong -> UP_UNREACHABLE",
          up_request(&u, "PS pc01", head, sizeof(head), NULL, NULL) == UP_UNREACHABLE);
    close(sv[1]);
}

/* Callback gom các dòng nhận được, nối bằng '|' */
static void collect_line(const char *line, void *ctx)
{
    strcat(ctx, line);
    strcat(ctx, "|");
}

/* Server giả trên TCP thật (cho up_open): trả lời LOGIN theo script */
static int fake_listen(int *port)
{
    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    socklen_t len = sizeof(a);
    bind(lfd, (struct sockaddr *)&a, sizeof(a));
    listen(lfd, 4);
    getsockname(lfd, (struct sockaddr *)&a, &len);
    *port = ntohs(a.sin_port);
    return lfd;
}

static void test_upstream_ok(void)
{
    Upstream u;
    char head[MAX_LINE], got[512] = "";
    int sv[2];
    socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    conn_init(&u.conn, sv[0]);
    u.open = 1;
    send_line(sv[1], "120 LIST 2");
    send_line(sv[1], "pc01 online 5 6 1.2.3.4 1");
    send_line(sv[1], "pc02 offline - - 1.2.3.5 30");
    send_line(sv[1], "100 OK");
    CHECK("up_request: phan hoi nhieu dong, goi callback tung dong",
          up_request(&u, "LIST_AGENTS", head, sizeof(head), collect_line, got) == RES_LIST &&
          strcmp(got, "pc01 online 5 6 1.2.3.4 1|pc02 offline - - 1.2.3.5 30|") == 0);
    CHECK("up_request: phan hoi 1 dong tiep theo khong bi lech",
          up_request(&u, "HEARTBEAT", head, sizeof(head), NULL, NULL) == RES_OK &&
          strcmp(head, "100 OK") == 0);
    up_close(&u);
    CHECK("up_close: gui QUIT, dong ket noi", !u.open && read_avail(sv[1], out, sizeof(out), 0) > 0 &&
          strstr(out, "LIST_AGENTS\r\nHEARTBEAT\r\nQUIT\r\n") != NULL);
    close(sv[1]);

    /* up_open qua TCP: server giả trả 110 (đúng) rồi 301 (sai mật khẩu) */
    int port, lfd = fake_listen(&port);
    const char *replies[] = { "110 LOGIN_OK", "301 WRONG_PASS" };
    int expect[] = { 0, UP_WRONG_PASS };
    for (int i = 0; i < 2; i++) {
        /* Tiến trình con đóng vai server: accept, đọc LOGIN, trả phản hồi */
        Upstream v;
        pid_t pid = fork();
        if (pid == 0) {
            int peer = accept(lfd, NULL, NULL);
            char buf[256];
            recv(peer, buf, sizeof(buf), 0);     /* LOGIN ... */
            send_line(peer, replies[i]);
            recv(peer, buf, sizeof(buf), 0);     /* QUIT hoặc đóng */
            COV_FLUSH();
            _exit(0);
        }
        int r = up_open(&v, "127.0.0.1", port, "admin", "123456", 2);
        CHECK(i == 0 ? "up_open: 110 LOGIN_OK -> 0, ket noi mo" : "up_open: 301 -> UP_WRONG_PASS, dong",
              r == expect[i] && v.open == (i == 0));
        up_close(&v);
        waitpid(pid, NULL, 0);
    }
    close(lfd);
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    quiet_stdout();

    test_request();
    test_form();
    test_buf();
    test_send();
    test_upstream();
    test_upstream_ok();

    return test_summary("test_web");
}
