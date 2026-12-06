/*
 * server/accounts.h - Danh sách tài khoản admin, đọc từ file khi server khởi động
 *
 * Định dạng file (mặc định accounts.txt), mỗi dòng 1 tài khoản:
 *     <username> <password>
 * Dòng trống và dòng bắt đầu bằng '#' được bỏ qua.
 * Username/password: 1..31 ký tự in được, không có dấu cách.
 */

#ifndef ACCOUNTS_H
#define ACCOUNTS_H

#define MAX_ACCOUNTS 32     /* Số tài khoản tối đa đọc từ file */

/* Đọc danh sách tài khoản từ file (thay thế danh sách cũ).
 * Dòng sai định dạng được ghi log và bỏ qua.
 * Trả số tài khoản đã đọc, hoặc -1 nếu không mở được file. */
int accounts_load(const char *filename);

/* Trả 1 nếu username/password khớp 1 tài khoản, ngược lại 0. */
int accounts_check(const char *username, const char *password);

#endif /* ACCOUNTS_H */
