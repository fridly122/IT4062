/*
 * common/codec.c - Cài đặt Base64 và CRC-32 (xem codec.h)
 */

#include <string.h>

#include "codec.h"
#include "protocol.h"

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

int b64_encode(const unsigned char *in, int n, char *out)
{
    int k = 0;
    for (int i = 0; i < n; i += 3) {
        /* Gom 3 byte (24 bit) rồi tách thành 4 nhóm 6 bit */
        unsigned v = (unsigned)in[i] << 16;
        if (i + 1 < n)
            v |= (unsigned)in[i + 1] << 8;
        if (i + 2 < n)
            v |= in[i + 2];
        out[k++] = B64[(v >> 18) & 63];
        out[k++] = B64[(v >> 12) & 63];
        out[k++] = i + 1 < n ? B64[(v >> 6) & 63] : '=';
        out[k++] = i + 2 < n ? B64[v & 63] : '=';
    }
    out[k] = '\0';
    return k;
}

/* Giá trị 0..63 của 1 ký tự Base64, -1 nếu không phải */
static int b64_value(char c)
{
    const char *p = c ? strchr(B64, c) : NULL;
    return p ? (int)(p - B64) : -1;
}

int b64_decoded_len(const char *s)
{
    int len = (int)strlen(s);
    if (len == 0 || len % 4 != 0)
        return -1;
    int pad = (s[len - 1] == '=') + (s[len - 2] == '=');
    for (int i = 0; i < len - pad; i++)
        if (b64_value(s[i]) < 0)            /* '=' chỉ được ở 1-2 vị trí cuối */
            return -1;
    if (pad == 1 && s[len - 2] == '=')
        return -1;
    return len / 4 * 3 - pad;
}

int b64_decode(const char *s, unsigned char *out)
{
    int n = b64_decoded_len(s);
    if (n < 0)
        return -1;
    int k = 0;
    for (int i = 0; s[i]; i += 4) {
        unsigned v = 0;
        for (int j = 0; j < 4; j++)         /* '=' tính là 0 */
            v = v << 6 | (unsigned)(s[i + j] == '=' ? 0 : b64_value(s[i + j]));
        if (k < n) out[k++] = (unsigned char)(v >> 16);
        if (k < n) out[k++] = (unsigned char)(v >> 8);
        if (k < n) out[k++] = (unsigned char)v;
    }
    return n;
}

uint32_t crc32_update(uint32_t crc, const unsigned char *buf, size_t n)
{
    /* Tính từng bit (không cần bảng tra): chậm hơn nhưng ngắn gọn, đủ nhanh cho file vài MB */
    crc = ~crc;
    for (size_t i = 0; i < n; i++) {
        crc ^= buf[i];
        for (int b = 0; b < 8; b++)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1)));
    }
    return ~crc;
}

int valid_filename(const char *s)
{
    int n = (int)strlen(s);
    if (n < 1 || n >= MAX_FILENAME || s[0] == '.')
        return 0;
    for (; *s; s++) {
        char ch = *s;
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
              ch == '.' || ch == '-' || ch == '_'))
            return 0;
    }
    return 1;
}
