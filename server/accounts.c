/*
 * server/accounts.c - Cài đặt danh sách tài khoản admin (xem accounts.h)
 */

#include <stdio.h>
#include <string.h>

#include "accounts.h"
#include "keyfile.h"
#include "log.h"
#include "protocol.h"

typedef struct {
    char username[MAX_USERNAME];
    char password[MAX_PASSWORD];
} Account;

static Account accounts[MAX_ACCOUNTS];
static int num_accounts = 0;
static char agent_key[MAX_AGENT_KEY];   /* "" = không yêu cầu khoá agent */

/* Chuỗi gồm 1..max-1 ký tự in được, không có dấu cách */
static int valid_field(const char *s, int max)
{
    int n = (int)strlen(s);
    if (n < 1 || n >= max)
        return 0;
    for (; *s; s++)
        if (*s <= ' ' || *s > '~')
            return 0;
    return 1;
}

int accounts_load(const char *filename)
{
    FILE *f = fopen(filename, "r");
    if (f == NULL)
        return -1;

    num_accounts = 0;
    char line[MAX_LINE];
    int lineno = 0;

    while (fgets(line, sizeof(line), f) != NULL) {
        lineno++;
        line[strcspn(line, "\r\n")] = '\0';     /* Bỏ ký tự xuống dòng (cả file Windows) */

        if (line[0] == '\0' || line[0] == '#')  /* Dòng trống / chú thích */
            continue;

        /* Tách đúng 2 từ, cách nhau bởi 1 dấu cách */
        char *space = strchr(line, ' ');
        if (space == NULL) {
            write_log("accounts: %s:%d sai dinh dang, bo qua", filename, lineno);
            continue;
        }
        *space = '\0';
        const char *user = line;
        const char *pass = space + 1;

        if (!valid_field(user, MAX_USERNAME) || !valid_field(pass, MAX_PASSWORD)) {
            write_log("accounts: %s:%d username/password khong hop le, bo qua",
                      filename, lineno);
            continue;
        }
        if (num_accounts == MAX_ACCOUNTS) {
            write_log("accounts: qua %d tai khoan, bo qua phan con lai", MAX_ACCOUNTS);
            break;
        }

        Account *a = &accounts[num_accounts++];
        /* Độ dài đã kiểm tra bằng valid_field; "%.*s" để compiler biết chắc vừa */
        snprintf(a->username, sizeof(a->username), "%.*s", MAX_USERNAME - 1, user);
        snprintf(a->password, sizeof(a->password), "%.*s", MAX_PASSWORD - 1, pass);
    }

    fclose(f);
    return num_accounts;
}

int accounts_check(const char *username, const char *password)
{
    for (int i = 0; i < num_accounts; i++) {
        if (strcmp(accounts[i].username, username) == 0)
            return strcmp(accounts[i].password, password) == 0;
    }
    return 0;
}

void agent_key_set(const char *key)
{
    snprintf(agent_key, sizeof(agent_key), "%s", key ? key : "");
}

int agent_key_required(void)
{
    return agent_key[0] != '\0';
}

int agent_key_check(const char *key)
{
    if (!agent_key_required())
        return 1;
    return key != NULL && key_valid(key) && key_equal(key, agent_key);
}
