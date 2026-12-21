/*
 * web/upstream.h - Kết nối từ giao diện web tới server giám sát
 *
 * Giao diện web là 1 "admin" của server: kết nối TCP tới server, LOGIN rồi gửi đúng
 * các lệnh trong docs/protocol.md (LIST_AGENTS, NOTIFY, PS, POWER, EXEC).
 */

#ifndef UPSTREAM_H
#define UPSTREAM_H

#include "stream.h"

#define UP_UNREACHABLE  -1      /* Không kết nối được / mất kết nối / hết giờ */
#define UP_WRONG_PASS   -2      /* Server trả lỗi khi LOGIN (sai tài khoản) */

typedef struct {
    Conn conn;
    int  open;                  /* 1 = đang kết nối và đã đăng nhập */
} Upstream;

/* Kết nối tới host:port rồi LOGIN. Mỗi lần chờ phản hồi tối đa timeout_sec giây.
 * Trả 0 nếu ok, UP_UNREACHABLE hoặc UP_WRONG_PASS. */
int up_open(Upstream *u, const char *host, int port, const char *user, const char *pass,
            int timeout_sec);

/* Hàm nhận từng dòng dữ liệu của phản hồi nhiều dòng (120 LIST, 130 RESULT) */
typedef void (*up_line_cb)(const char *line, void *ctx);

/* Gửi 1 lệnh, đọc dòng phản hồi đầu vào head. Nếu là phản hồi nhiều dòng
 * "<mã> <TÊN> <n>" thì đọc tiếp n dòng, gọi cb cho từng dòng.
 * Trả mã phản hồi (vd 120, 307), hoặc UP_UNREACHABLE (khi đó kết nối bị đóng). */
int up_request(Upstream *u, const char *cmd, char *head, int hsize, up_line_cb cb, void *ctx);

/* Gửi QUIT (không chờ lâu) rồi đóng kết nối. Gọi được nhiều lần. */
void up_close(Upstream *u);

#endif /* UPSTREAM_H */
