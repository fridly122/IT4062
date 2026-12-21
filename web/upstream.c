/*
 * web/upstream.c - Kết nối tới server giám sát (xem upstream.h)
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/time.h>

#include "net.h"
#include "protocol.h"
#include "upstream.h"

/* Đặt thời gian chờ tối đa cho recv(): quá giờ thì recv trả lỗi thay vì chờ mãi */
static void set_timeout(int fd, int sec)
{
    struct timeval tv = { sec, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
}

int up_open(Upstream *u, const char *host, int port, const char *user, const char *pass,
            int timeout_sec)
{
    u->open = 0;
    int fd = tcp_connect(host, port);
    if (fd < 0)
        return UP_UNREACHABLE;
    set_timeout(fd, timeout_sec);
    conn_init(&u->conn, fd);
    u->open = 1;

    char cmd[MAX_LINE], head[MAX_LINE];
    snprintf(cmd, sizeof(cmd), "%s %s %s", CMD_LOGIN, user, pass);
    int code = up_request(u, cmd, head, sizeof(head), NULL, NULL);
    if (code == RES_LOGIN_OK)
        return 0;
    if (code == UP_UNREACHABLE)
        return UP_UNREACHABLE;
    up_close(u);                        /* Sai tài khoản (301) hoặc sai cú pháp (201) */
    return UP_WRONG_PASS;
}

int up_request(Upstream *u, const char *cmd, char *head, int hsize, up_line_cb cb, void *ctx)
{
    if (!u->open)
        return UP_UNREACHABLE;
    if (send_line(u->conn.fd, cmd) < 0 || recv_line(&u->conn, head, hsize) < 0)
        goto lost;

    int code = atoi(head);
    if (code == RES_LIST || code == RES_RESULT) {
        /* "<mã> <TÊN> <n>": đọc đủ n dòng để không lệch các phản hồi sau */
        int c, n;
        char name[32];
        if (sscanf(head, "%d %31s %d", &c, name, &n) != 3 || n < 0)
            goto lost;
        char line[MAX_LINE];
        for (int i = 0; i < n; i++) {
            if (recv_line(&u->conn, line, sizeof(line)) < 0)
                goto lost;
            if (cb != NULL)
                cb(line, ctx);
        }
    }
    return code;

lost:
    close(u->conn.fd);
    u->open = 0;
    return UP_UNREACHABLE;
}

void up_close(Upstream *u)
{
    if (!u->open)
        return;
    send_line(u->conn.fd, CMD_QUIT);    /* Chào server; không cần chờ 101 BYE */
    close(u->conn.fd);
    u->open = 0;
}
