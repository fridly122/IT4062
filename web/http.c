/*
 * web/http.c - Cài đặt HTTP tối giản (xem http.h)
 *
 * Một request HTTP có dạng:
 *     POST /api/login HTTP/1.1\r\n          <- dòng request
 *     Host: localhost:8080\r\n              <- các header
 *     Content-Length: 22\r\n
 *     Cookie: sid=ab12...\r\n
 *     \r\n                                  <- dòng trống: hết phần đầu
 *     user=admin&pass=123456                <- body (đúng Content-Length byte)
 * Giống giao thức của nhóm, TCP có thể chia request thành nhiều lần recv,
 * nên phải đọc dồn vào buffer đến khi thấy "\r\n\r\n" rồi đủ Content-Length byte.
 */

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>

#include "http.h"
#include "stream.h"

/* ==================== Đọc request ==================== */

/* Tìm header name (không phân biệt hoa thường) trong phần đầu, trả con trỏ tới giá trị */
static const char *find_header(const char *head, const char *name)
{
    size_t n = strlen(name);
    for (const char *p = strstr(head, "\r\n"); p != NULL; p = strstr(p + 2, "\r\n")) {
        const char *line = p + 2;
        if (strncasecmp(line, name, n) == 0 && line[n] == ':') {
            line += n + 1;
            while (*line == ' ')
                line++;
            return line;
        }
    }
    return NULL;
}

int http_parse_head(char *head, HttpRequest *req, size_t *content_length)
{
    /* Dòng đầu: "<METHOD> <PATH> HTTP/1.x" */
    char method[16], path[512], version[16];
    if (sscanf(head, "%15s %511s %15s", method, path, version) != 3 ||
        strncmp(version, "HTTP/1.", 7) != 0 || path[0] != '/' ||
        strlen(method) >= sizeof(req->method))
        return -2;
    path[strcspn(path, "?")] = '\0';            /* Bỏ query string */
    if (strlen(path) >= sizeof(req->path))
        return -2;
    strcpy(req->method, method);
    strcpy(req->path, path);

    *content_length = 0;
    const char *cl = find_header(head, "Content-Length");
    if (cl != NULL) {
        char *end;
        long v = strtol(cl, &end, 10);
        if (end == cl || v < 0 || v > HTTP_MAX_BODY)
            return -2;
        *content_length = (size_t)v;
    }

    /* Cookie: "a=1; sid=abc; b=2" -> lấy giá trị sid */
    req->sid[0] = '\0';
    const char *ck = find_header(head, "Cookie");
    while (ck != NULL && *ck && *ck != '\r') {
        while (*ck == ' ' || *ck == ';')
            ck++;
        size_t len = strcspn(ck, ";\r");
        if (strncmp(ck, "sid=", 4) == 0 && len - 4 < sizeof(req->sid)) {
            memcpy(req->sid, ck + 4, len - 4);
            req->sid[len - 4] = '\0';
        }
        ck += len;
    }
    return 0;
}

int http_read_request(int fd, HttpRequest *req)
{
    char buf[HTTP_MAX_HEADER + HTTP_MAX_BODY + 1];
    size_t len = 0;
    char *end_head = NULL;

    /* Đọc đến khi có "\r\n\r\n" */
    while (end_head == NULL) {
        if (len >= HTTP_MAX_HEADER)
            return -2;                          /* Phần đầu quá lớn */
        ssize_t n = recv(fd, buf + len, HTTP_MAX_HEADER - len, 0);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return -1;                          /* Đóng kết nối / lỗi / hết giờ */
        len += (size_t)n;
        buf[len] = '\0';
        end_head = strstr(buf, "\r\n\r\n");
    }

    *end_head = '\0';
    size_t head_len = (size_t)(end_head - buf) + 4;
    size_t content_length;
    if (http_parse_head(buf, req, &content_length) < 0)
        return -2;

    /* Phần body đã nhận cùng phần đầu, rồi đọc tiếp cho đủ Content-Length */
    size_t have = len - head_len;
    if (have > content_length)
        have = content_length;
    memcpy(req->body, buf + head_len, have);
    while (have < content_length) {
        ssize_t n = recv(fd, req->body + have, content_length - have, 0);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return -1;
        have += (size_t)n;
    }
    req->body[have] = '\0';
    req->body_len = have;
    return 0;
}

/* ==================== Gửi response ==================== */

static const char *status_text(int status)
{
    switch (status) {
    case 200: return "OK";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 502: return "Bad Gateway";
    default:  return "Internal Server Error";
    }
}

void http_send(int fd, int status, const char *content_type, const char *extra_headers,
               const char *body, size_t len)
{
    char head[1024];
    int n = snprintf(head, sizeof(head),
                     "HTTP/1.1 %d %s\r\n"
                     "Content-Type: %s\r\n"
                     "Content-Length: %zu\r\n"
                     "Cache-Control: no-store\r\n"
                     "Connection: close\r\n"
                     "%s"
                     "\r\n",
                     status, status_text(status), content_type, len,
                     extra_headers ? extra_headers : "");
    /* Trình duyệt đóng sớm thì send lỗi: bỏ qua */
    if (send_all(fd, head, n) == 0 && len > 0)
        send_all(fd, body, (int)len);
}

/* ==================== Body dạng form ==================== */

static int hex_value(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int form_get(const char *body, const char *key, char *out, size_t size)
{
    size_t klen = strlen(key);
    const char *p = body;
    while (*p) {
        size_t len = strcspn(p, "&");
        if (len > klen && strncmp(p, key, klen) == 0 && p[klen] == '=') {
            /* Giải mã: '+' -> ' ', "%C3%A0" -> 2 byte 0xC3 0xA0 */
            size_t o = 0;
            for (size_t i = klen + 1; i < len; i++) {
                char c = p[i];
                if (c == '+')
                    c = ' ';
                else if (c == '%' && i + 2 < len && hex_value(p[i + 1]) >= 0 &&
                         hex_value(p[i + 2]) >= 0) {
                    c = (char)(hex_value(p[i + 1]) * 16 + hex_value(p[i + 2]));
                    i += 2;
                }
                if (o + 1 >= size)
                    return -1;              /* Quá dài */
                out[o++] = c;
            }
            out[o] = '\0';
            return 0;
        }
        if (len == strlen(key) && strncmp(p, key, klen) == 0) {  /* "key" không có "=" */
            out[0] = '\0';
            return 0;
        }
        p += len;
        if (*p == '&')
            p++;
    }
    return -1;
}

/* ==================== Chuỗi động ==================== */

void buf_init(Buf *b)
{
    b->cap = 256;
    b->len = 0;
    b->data = malloc(b->cap);
    if (b->data == NULL) {
        perror("malloc");
        exit(1);
    }
    b->data[0] = '\0';
}

void buf_free(Buf *b)
{
    free(b->data);
    b->data = NULL;
    b->len = b->cap = 0;
}

/* Bảo đảm còn chỗ cho thêm extra byte (+ '\0') */
static void buf_reserve(Buf *b, size_t extra)
{
    if (b->len + extra + 1 <= b->cap)
        return;
    while (b->len + extra + 1 > b->cap)
        b->cap *= 2;
    char *p = realloc(b->data, b->cap);
    if (p == NULL) {
        perror("realloc");
        exit(1);
    }
    b->data = p;
}

void buf_append(Buf *b, const char *s)
{
    size_t n = strlen(s);
    buf_reserve(b, n);
    memcpy(b->data + b->len, s, n + 1);
    b->len += n;
}

void buf_printf(Buf *b, const char *fmt, ...)
{
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < (int)sizeof(tmp)) {
        buf_append(b, tmp);
        return;
    }
    /* Dài hơn tmp: cấp đủ chỗ rồi in lại */
    buf_reserve(b, (size_t)n);
    va_start(ap, fmt);
    vsnprintf(b->data + b->len, (size_t)n + 1, fmt, ap);
    va_end(ap);
    b->len += (size_t)n;
}

void buf_json_str(Buf *b, const char *s)
{
    buf_append(b, "\"");
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        char esc[8];
        if (c == '"' || c == '\\') {
            esc[0] = '\\';
            esc[1] = (char)c;
            esc[2] = '\0';
        } else if (c < 0x20) {
            snprintf(esc, sizeof(esc), "\\u%04x", c);
        } else {
            esc[0] = (char)c;               /* UTF-8 (tiếng Việt) giữ nguyên */
            esc[1] = '\0';
        }
        buf_append(b, esc);
    }
    buf_append(b, "\"");
}
