/*
 * web/http.h - HTTP/1.1 tối giản, tự cài bằng socket (không dùng thư viện ngoài)
 *
 * Chỉ hỗ trợ đúng những gì giao diện web cần:
 *   - Request: GET / POST, header Content-Length và Cookie, body dạng form
 *     "a=1&b=xin+ch%C3%A0o" (application/x-www-form-urlencoded).
 *   - Response: luôn "Connection: close" (mỗi kết nối 1 request).
 */

#ifndef HTTP_H
#define HTTP_H

#include <stddef.h>

#define HTTP_MAX_HEADER 8192    /* Phần đầu (dòng request + header) tối đa */
#define HTTP_MAX_BODY   8192    /* Body tối đa */

typedef struct {
    char   method[8];           /* "GET", "POST" */
    char   path[256];           /* "/api/agents" (bỏ phần "?..." nếu có) */
    char   sid[64];             /* Giá trị cookie "sid", "" nếu không có */
    char   body[HTTP_MAX_BODY + 1];
    size_t body_len;
} HttpRequest;

/* Đọc 1 request từ socket fd.
 * Trả 0 nếu ok; -1 nếu kết nối đóng/lỗi/hết giờ; -2 nếu request sai định dạng hoặc quá lớn. */
int http_read_request(int fd, HttpRequest *req);

/* Tách request từ buffer đã có đủ phần đầu (dùng trong http_read_request và unit test).
 * head: phần trước "\r\n\r\n" (đã thêm '\0'). Ghi method, path, sid vào req.
 * *content_length nhận giá trị header Content-Length (0 nếu không có).
 * Trả 0 nếu ok, -2 nếu sai định dạng. */
int http_parse_head(char *head, HttpRequest *req, size_t *content_length);

/* Gửi response. extra_headers: các dòng header thêm (mỗi dòng kết thúc "\r\n"), hoặc NULL. */
void http_send(int fd, int status, const char *content_type, const char *extra_headers,
               const char *body, size_t len);

/* Lấy giá trị của key trong body dạng form, đã giải mã (%XX, '+').
 * Trả 0 nếu có key, -1 nếu không có hoặc giá trị dài quá size - 1. */
int form_get(const char *body, const char *key, char *out, size_t size);

/* ---- Chuỗi động, dùng để ghép JSON ---- */
typedef struct {
    char  *data;
    size_t len, cap;
} Buf;

void buf_init(Buf *b);
void buf_free(Buf *b);
void buf_append(Buf *b, const char *s);
void buf_printf(Buf *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
/* Thêm chuỗi s dạng chuỗi JSON (có dấu "" và escape " \ ký tự điều khiển) */
void buf_json_str(Buf *b, const char *s);

#endif /* HTTP_H */
