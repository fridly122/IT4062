/*
 * server/accounts.h - Xác thực: tài khoản admin + khoá chung của agent
 *
 * Tài khoản admin đọc từ file khi server khởi động.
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

/* ---- Khoá agent (xem common/keyfile.h) ---- */

/* Đặt khoá agent mà server yêu cầu. NULL hoặc "" = tắt xác thực agent
 * (HELLO không cần khoá; chỉ nên dùng khi thử trên 1 máy). */
void agent_key_set(const char *key);

/* 1 nếu server đang yêu cầu khoá agent */
int agent_key_required(void);

/* Kiểm tra khoá agent gửi trong HELLO (NULL = không gửi khoá).
 * Trả 1 nếu được phép đăng ký: khoá đúng, hoặc server không yêu cầu khoá. */
int agent_key_check(const char *key);

#endif /* ACCOUNTS_H */
