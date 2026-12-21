/*
 * common/net.h - Kết nối TCP tới server (dùng cho agent và admin)
 */

#ifndef NET_H
#define NET_H

/* Kết nối TCP tới host:port. host là IP ("127.0.0.1") hoặc tên miền
 * (vd "ec2-3-1-2-3.ap-southeast-1.compute.amazonaws.com").
 * Socket trả về có cờ FD_CLOEXEC: tiến trình con do agent chạy (EXEC, PS)
 * không giữ kết nối này. Trả socket, hoặc -1 nếu lỗi (đã in lý do). */
int tcp_connect(const char *host, int port);

#endif /* NET_H */
