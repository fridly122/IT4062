/*
 * common/keyfile.h - Đọc khoá bí mật của agent từ file (mặc định agent.key)
 *
 * Server và mọi agent dùng CHUNG 1 khoá. Agent gửi khoá trong lệnh
 * "HELLO AGENT <hostname> <ip> <khoá>"; server so khớp rồi mới cho đăng ký.
 * Nhờ vậy máy lạ biết địa chỉ server cũng không giả làm agent được.
 *
 * Định dạng file: dòng đầu tiên là khoá (các dòng sau bỏ qua).
 * Khoá: MIN_AGENT_KEY..MAX_AGENT_KEY-1 ký tự in được, không có dấu cách.
 * Tạo khoá ngẫu nhiên:  openssl rand -hex 16 > agent.key
 */

#ifndef KEYFILE_H
#define KEYFILE_H

#define KEY_OK       0      /* Đọc được khoá hợp lệ */
#define KEY_NO_FILE -1      /* Không mở được file */
#define KEY_INVALID -2      /* File rỗng hoặc khoá sai định dạng */

/* Khoá hợp lệ: độ dài MIN_AGENT_KEY..MAX_AGENT_KEY-1, ký tự in được, không dấu cách.
 * Trả 1 nếu hợp lệ. */
int key_valid(const char *key);

/* Đọc khoá từ file path vào out (kích thước size, nên là MAX_AGENT_KEY).
 * Trả KEY_OK, KEY_NO_FILE hoặc KEY_INVALID. */
int key_load(const char *path, char *out, int size);

/* So sánh 2 khoá trong thời gian không phụ thuộc vị trí ký tự sai đầu tiên
 * (tránh đoán khoá dần dần bằng cách đo thời gian phản hồi). Trả 1 nếu bằng nhau. */
int key_equal(const char *a, const char *b);

#endif /* KEYFILE_H */
