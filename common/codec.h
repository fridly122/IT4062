/*
 * common/codec.h - Base64 và CRC-32, dùng cho truyền file (lệnh PUT)
 *
 * Giao thức là dạng text theo dòng, nên dữ liệu nhị phân của file được mã hoá Base64
 * (mỗi 3 byte -> 4 ký tự A-Z a-z 0-9 + /, thêm '=' cho đủ bội 4), không bao giờ chứa
 * "\r\n" hay dấu cách. CRC-32 (giống zip, PNG) để bên nhận kiểm tra file nhận đủ và đúng.
 */

#ifndef CODEC_H
#define CODEC_H

#include <stddef.h>
#include <stdint.h>

/* Số ký tự Base64 (không tính '\0') khi mã hoá n byte */
#define B64_LEN(n) ((((n) + 2) / 3) * 4)

/* Mã hoá n byte của in thành chuỗi Base64 vào out (cần B64_LEN(n) + 1 byte).
 * Trả độ dài chuỗi. */
int b64_encode(const unsigned char *in, int n, char *out);

/* Số byte sẽ nhận được khi giải mã chuỗi Base64 s, hoặc -1 nếu s không hợp lệ
 * (rỗng, độ dài không chia hết cho 4, ký tự lạ, '=' sai vị trí). */
int b64_decoded_len(const char *s);

/* Giải mã chuỗi Base64 s vào out (cần b64_decoded_len(s) byte).
 * Trả số byte, hoặc -1 nếu s không hợp lệ. */
int b64_decode(const char *s, unsigned char *out);

/* Tên file của PUT: 1..MAX_FILENAME-1 ký tự, chỉ gồm chữ, số, '.', '-', '_', không bắt
 * đầu bằng '.' -> không có '/' nên không thể ghi ra ngoài thư mục nhận (vd "../../etc/x").
 * Trả 1 nếu hợp lệ. */
int valid_filename(const char *s);

/* Cập nhật CRC-32 với n byte tiếp theo. Bắt đầu với crc = 0. */
uint32_t crc32_update(uint32_t crc, const unsigned char *buf, size_t n);

#endif /* CODEC_H */
