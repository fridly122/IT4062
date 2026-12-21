/*
 * common/net.c - Kết nối TCP bằng getaddrinfo()
 *
 * getaddrinfo() đổi tên miền/IP thành danh sách địa chỉ có thể kết nối.
 * Thử lần lượt từng địa chỉ, cái nào connect() được thì dùng.
 * Chỉ lấy IPv4 (AF_INET) vì server và giao thức (IP trong HELLO) dùng IPv4.
 */

#include <fcntl.h>
#include <netdb.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>

#include "net.h"

int tcp_connect(const char *host, int port)
{
    struct addrinfo hints, *list, *ai;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;          /* Chỉ IPv4 */
    hints.ai_socktype = SOCK_STREAM;    /* TCP */

    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%d", port);

    int err = getaddrinfo(host, port_str, &hints, &list);
    if (err != 0) {
        fprintf(stderr, "Khong tim thay dia chi '%s': %s\n", host, gai_strerror(err));
        return -1;
    }

    int fd = -1;
    for (ai = list; ai != NULL; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0)
            continue;
        if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0)
            break;                      /* Kết nối được */
        close(fd);
        fd = -1;
    }
    freeaddrinfo(list);                 /* Giải phóng danh sách getaddrinfo cấp phát */

    if (fd < 0) {
        perror("connect");
        return -1;
    }
    fcntl(fd, F_SETFD, FD_CLOEXEC);     /* Không truyền socket sang chương trình con */
    return fd;
}
