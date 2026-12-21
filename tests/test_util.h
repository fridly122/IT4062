/*
 * tests/test_util.h - Hàm hỗ trợ dùng chung cho các unit test
 *
 * Kết quả PASS/FAIL in ra stderr, vì stdout của chương trình test bị chuyển
 * vào /dev/null (write_log của server, printf của agent in rất nhiều ra stdout).
 */

#ifndef TEST_UTIL_H
#define TEST_UTIL_H

#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>

static int t_failed = 0;    /* Số test FAIL */
static int t_total = 0;     /* Tổng số test */

/* Kiểm tra 1 điều kiện, in PASS/FAIL kèm tên test */
#define CHECK(name, cond) do {                                          \
        int ok_ = (cond);                                               \
        t_total++;                                                      \
        if (!ok_)                                                       \
            t_failed++;                                                 \
        fprintf(stderr, "[%s] %s\n", ok_ ? "PASS" : "FAIL", (name));    \
    } while (0)

/* Bỏ output của chương trình (log, printf) để chỉ thấy kết quả test */
static inline void quiet_stdout(void)
{
    fflush(stdout);
    if (freopen("/dev/null", "w", stdout) == NULL)
        perror("freopen");
}

/* In tổng kết, trả mã thoát cho main (0 = tất cả PASS) */
static inline int test_summary(const char *suite)
{
    if (t_failed == 0)
        fprintf(stderr, "%s: tat ca %d test PASS\n", suite, t_total);
    else
        fprintf(stderr, "%s: %d/%d test FAIL\n", suite, t_failed, t_total);
    return t_failed == 0 ? 0 : 1;
}

/* Đọc hết dữ liệu đang có trên fd (chờ tối đa wait_ms cho mỗi lần đọc)
 * vào buf (thêm '\0'). Trả số byte đọc được. Dùng để xem chương trình
 * đã gửi gì, kể cả trường hợp "không gửi gì" (trả 0). */
static inline int read_avail(int fd, char *buf, int size, int wait_ms)
{
    int len = 0;
    for (;;) {
        struct pollfd p = { fd, POLLIN, 0 };
        if (len >= size - 1 || poll(&p, 1, wait_ms) <= 0)
            break;
        ssize_t n = read(fd, buf + len, size - 1 - len);
        if (n <= 0)
            break;
        len += (int)n;
    }
    buf[len] = '\0';
    return len;
}

/* Đếm số dòng "\r\n" trong chuỗi */
static inline int count_lines(const char *s)
{
    int n = 0;
    for (const char *p = strstr(s, "\r\n"); p; p = strstr(p + 2, "\r\n"))
        n++;
    return n;
}

#endif /* TEST_UTIL_H */
