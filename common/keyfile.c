/*
 * common/keyfile.c - Cài đặt đọc khoá agent (xem keyfile.h)
 */

#include <stdio.h>
#include <string.h>

#include "keyfile.h"
#include "protocol.h"

int key_valid(const char *key)
{
    int n = (int)strlen(key);
    if (n < MIN_AGENT_KEY || n >= MAX_AGENT_KEY)
        return 0;
    for (; *key; key++)
        if (*key <= ' ' || *key > '~')      /* Chỉ ký tự in được, không dấu cách */
            return 0;
    return 1;
}

int key_load(const char *path, char *out, int size)
{
    FILE *f = fopen(path, "r");
    if (f == NULL)
        return KEY_NO_FILE;

    char line[MAX_LINE];
    int ok = fgets(line, sizeof(line), f) != NULL;
    fclose(f);
    if (!ok)
        return KEY_INVALID;                 /* File rỗng */

    line[strcspn(line, "\r\n")] = '\0';     /* Bỏ xuống dòng (cả file Windows) */
    if (!key_valid(line) || (int)strlen(line) >= size)
        return KEY_INVALID;
    snprintf(out, size, "%s", line);
    return KEY_OK;
}

int key_equal(const char *a, const char *b)
{
    size_t la = strlen(a), lb = strlen(b);
    unsigned char diff = la != lb;          /* Khác độ dài -> chắc chắn khác */
    /* Luôn duyệt đủ MAX_AGENT_KEY ký tự, không dừng sớm khi gặp ký tự khác */
    for (size_t i = 0; i < MAX_AGENT_KEY; i++) {
        unsigned char ca = i < la ? (unsigned char)a[i] : 0;
        unsigned char cb = i < lb ? (unsigned char)b[i] : 0;
        diff |= ca ^ cb;
    }
    return diff == 0;
}
