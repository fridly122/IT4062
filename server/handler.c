/*
 * server/handler.c - Xử lý lệnh của client (xem docs/protocol.md)
 *
 * Thứ tự kiểm tra mỗi lệnh (protocol.md mục 2):
 *   lệnh có tồn tại? (200) -> admin đang chờ job? (308) -> đúng cú pháp? (201)
 *   -> đúng quyền/trạng thái? (3xx) -> thực hiện
 */

#include <arpa/inet.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "accounts.h"
#include "agents.h"
#include "codec.h"
#include "handler.h"
#include "jobs.h"
#include "log.h"
#include "protocol.h"

#define MAX_TOKENS  8       /* Số từ tối đa trong 1 lệnh (đủ cho mọi lệnh hiện có) */

void send_response(Client *cl, int code, const char *name)
{
    char line[MAX_LINE];
    snprintf(line, sizeof(line), "%d %s", code, name);
    /* Gửi lỗi (client vừa ngắt) thì bỏ qua: select() sẽ phát hiện ở vòng sau */
    send_line(cl->conn.fd, line);
}

/* ==================== Hàm kiểm tra tham số ==================== */

/* Hostname: 1..63 ký tự, chỉ gồm chữ, số, '-', '_', '.' */
static int valid_hostname(const char *s)
{
    int n = (int)strlen(s);
    if (n < 1 || n >= MAX_HOSTNAME)
        return 0;
    for (int i = 0; i < n; i++) {
        char ch = s[i];
        if (!isalnum((unsigned char)ch) && ch != '-' && ch != '_' && ch != '.')
            return 0;
    }
    return 1;
}

/* IPv4 dạng chấm: inet_pton trả 1 nếu chuyển đổi được */
static int valid_ip(const char *s)
{
    struct in_addr addr;
    return inet_pton(AF_INET, s, &addr) == 1;
}

/* Đọc "<prefix><số 0..100>", vd "cpu=23". Trả 0 nếu ok, -1 nếu sai. */
static int parse_percent(const char *s, const char *prefix, int *value)
{
    size_t plen = strlen(prefix);
    if (strncmp(s, prefix, plen) != 0)      /* Phải bắt đầu bằng prefix */
        return -1;

    const char *num = s + plen;
    if (*num == '\0')
        return -1;
    for (const char *p = num; *p; p++)      /* Chỉ được chứa chữ số */
        if (!isdigit((unsigned char)*p))
            return -1;

    int v = atoi(num);
    if (strlen(num) > 3 || v > 100)
        return -1;
    *value = v;
    return 0;
}

/* Tách line thành các từ, cách nhau bởi ĐÚNG 1 dấu cách.
 * buf: bản sao của line (sẽ bị sửa: dấu cách được thay bằng '\0').
 * max: số từ tối đa.
 * rest: 1 nếu từ thứ max là "phần còn lại của dòng" (được chứa dấu cách),
 *       dùng cho NOTIFY, EXEC, OUT (protocol.md mục 1.1).
 * Trả số từ; trả -1 nếu có từ rỗng (2 dấu cách liền nhau, cách ở đầu/cuối)
 * hoặc nhiều hơn max từ. */
static int split_tokens(char *buf, char *argv[], int max, int rest)
{
    int argc = 0;
    char *p = buf;
    for (;;) {
        if (argc == max)
            return -1;
        argv[argc++] = p;
        if (rest && argc == max)    /* Từ cuối: giữ nguyên phần còn lại */
            break;
        char *space = strchr(p, ' ');
        if (space == NULL)
            break;
        *space = '\0';      /* Cắt chuỗi tại dấu cách */
        p = space + 1;
    }
    for (int i = 0; i < argc; i++)
        if (argv[i][0] == '\0')
            return -1;
    return argc;
}

/* Nội dung NOTIFY/EXEC: không rỗng, không có ký tự điều khiển (mã < 32 hoặc 127).
 * Byte >= 128 (UTF-8, vd tiếng Việt) được phép. */
static int valid_text(const char *s)
{
    if (s[0] == '\0')
        return 0;
    for (; *s; s++) {
        unsigned char ch = (unsigned char)*s;
        if (ch < 32 || ch == 127)
            return 0;
    }
    return 1;
}

/* Số nguyên dương 1..9 chữ số (job_id). Trả giá trị, hoặc -1 nếu sai. */
static int parse_job_id(const char *s)
{
    int n = (int)strlen(s);
    if (n < 1 || n > 9)
        return -1;
    for (int i = 0; i < n; i++)
        if (!isdigit((unsigned char)s[i]))
            return -1;
    int v = atoi(s);
    return v > 0 ? v : -1;
}

/* Vị trí trong clients[] của kết nối agent đang giữ máy agent_idx, hoặc -1 */
static int find_agent_slot(int agent_idx)
{
    for (int i = 0; i < MAX_CLIENTS; i++)
        if (clients[i].active && clients[i].type == CLIENT_AGENT &&
            clients[i].agent_idx == agent_idx)
            return i;
    return -1;
}

/* ==================== Xử lý từng lệnh ==================== */

/* HELLO AGENT <hostname> <ip> [<khoá>] */
static void cmd_hello(Client *cl, int argc, char *argv[])
{
    if ((argc != 4 && argc != 5) || strcmp(argv[1], ROLE_AGENT) != 0 ||
        !valid_hostname(argv[2]) || !valid_ip(argv[3])) {
        send_response(cl, RES_BAD_SYNTAX, "BAD_SYNTAX");
        return;
    }
    if (cl->type != CLIENT_UNKNOWN) {           /* Đã HELLO hoặc LOGIN rồi */
        send_response(cl, RES_ALREADY_LOGGED_IN, "ALREADY_LOGGED_IN");
        return;
    }

    /* Xác thực agent: khoá phải khớp agent.key của server (nếu server có đặt khoá).
     * Không ghi khoá vào log. */
    if (!agent_key_check(argc == 5 ? argv[4] : NULL)) {
        write_log("agent %s from %s:%d rejected: %s agent key", argv[2], cl->ip, cl->port,
                  argc == 5 ? "wrong" : "missing");
        send_response(cl, RES_WRONG_PASS, "WRONG_PASS");
        return;
    }

    /* Hostname đang được 1 agent khác (đang online) dùng -> từ chối */
    int idx = agent_find(argv[2]);
    if (idx >= 0 && agent_get(idx)->online) {
        send_response(cl, RES_HOSTNAME_IN_USE, "HOSTNAME_IN_USE");
        return;
    }

    idx = agent_register(argv[2], argv[3]);
    cl->type = CLIENT_AGENT;
    cl->agent_idx = idx;
    snprintf(cl->hostname, sizeof(cl->hostname), "%s", argv[2]);

    write_log("agent %s (%s) online, from %s:%d", argv[2], argv[3], cl->ip, cl->port);
    send_response(cl, RES_OK, "OK");
}

/* Đọc 1 số nguyên dương gồm 1..9 chữ số (tối đa ~953 TB khi tính bằng MB).
 * Trả con trỏ ngay sau số, hoặc NULL nếu sai. */
static const char *parse_mb(const char *s, long *value)
{
    const char *p = s;
    while (isdigit((unsigned char)*p))
        p++;
    if (p == s || p - s > 9)
        return NULL;
    *value = atol(s);
    return p;
}

/* Đọc trường tuỳ chọn "mem=<đã dùng MB>/<tổng MB>", vd "mem=11200/16384".
 * Yêu cầu tổng >= 1 và đã dùng <= tổng. Trả 0 nếu ok, -1 nếu sai. */
static int parse_mem(const char *s, long *used, long *total)
{
    if (strncmp(s, "mem=", 4) != 0)
        return -1;
    const char *p = parse_mb(s + 4, used);
    if (p == NULL || *p != '/')
        return -1;
    p = parse_mb(p + 1, total);
    if (p == NULL || *p != '\0' || *total < 1 || *used > *total)
        return -1;
    return 0;
}

/* HEARTBEAT <hostname> cpu=<n> ram=<n> [mem=<used>/<total>]
 * — thành công thì KHÔNG phản hồi */
static void cmd_heartbeat(Client *cl, int argc, char *argv[])
{
    int cpu, ram;
    long mem_used = 0, mem_total = 0;       /* 0 = agent không gửi mem= */
    if ((argc != 4 && argc != 5) || parse_percent(argv[2], "cpu=", &cpu) < 0 ||
        parse_percent(argv[3], "ram=", &ram) < 0 ||
        (argc == 5 && parse_mem(argv[4], &mem_used, &mem_total) < 0)) {
        send_response(cl, RES_BAD_SYNTAX, "BAD_SYNTAX");
        return;
    }
    /* Chỉ nhận từ agent đã HELLO, và hostname phải đúng hostname đã đăng ký */
    if (cl->type != CLIENT_AGENT || strcmp(argv[1], cl->hostname) != 0) {
        send_response(cl, RES_NOT_REGISTERED, "NOT_REGISTERED");
        return;
    }
    agent_heartbeat(cl->agent_idx, cpu, ram, mem_used, mem_total);
}

/* LOGIN <username> <password> */
static void cmd_login(Client *cl, int argc, char *argv[])
{
    if (argc != 3 || strlen(argv[1]) >= MAX_USERNAME ||
        strlen(argv[2]) >= MAX_PASSWORD) {
        send_response(cl, RES_BAD_SYNTAX, "BAD_SYNTAX");
        return;
    }
    if (cl->type == CLIENT_AGENT || cl->logged_in) {
        send_response(cl, RES_ALREADY_LOGGED_IN, "ALREADY_LOGGED_IN");
        return;
    }
    if (!accounts_check(argv[1], argv[2])) {
        write_log("login failed: user '%s' from %s:%d", argv[1], cl->ip, cl->port);
        send_response(cl, RES_WRONG_PASS, "WRONG_PASS");
        return;
    }

    cl->type = CLIENT_ADMIN;
    cl->logged_in = 1;
    snprintf(cl->username, sizeof(cl->username), "%s", argv[1]);
    write_log("admin '%s' logged in from %s:%d", cl->username, cl->ip, cl->port);

    char line[MAX_LINE];
    snprintf(line, sizeof(line), "%d LOGIN_OK %s", RES_LOGIN_OK, cl->username);
    send_line(cl->conn.fd, line);
}

/* LOGOUT */
static void cmd_logout(Client *cl, int argc)
{
    if (argc != 1) {
        send_response(cl, RES_BAD_SYNTAX, "BAD_SYNTAX");
        return;
    }
    if (!cl->logged_in) {
        send_response(cl, RES_NOT_LOGGED_IN, "NOT_LOGGED_IN");
        return;
    }
    cl->logged_in = 0;
    write_log("admin '%s' logged out", cl->username);
    send_response(cl, RES_OK, "OK");
}

/* LIST_AGENTS */
static void cmd_list_agents(Client *cl, int argc)
{
    if (argc != 1) {
        send_response(cl, RES_BAD_SYNTAX, "BAD_SYNTAX");
        return;
    }
    if (!cl->logged_in) {
        send_response(cl, RES_NOT_LOGGED_IN, "NOT_LOGGED_IN");
        return;
    }
    agent_send_list(cl->conn.fd);
}

/* ALERTS: lịch sử cảnh báo vượt ngưỡng */
static void cmd_alerts(Client *cl, int argc)
{
    if (argc != 1) {
        send_response(cl, RES_BAD_SYNTAX, "BAD_SYNTAX");
        return;
    }
    if (!cl->logged_in) {
        send_response(cl, RES_NOT_LOGGED_IN, "NOT_LOGGED_IN");
        return;
    }
    agent_send_alerts(cl->conn.fd);
}

/* PID của KILL: 1..9 chữ số, >= 2 (không cho kết thúc tiến trình 1 - init/launchd) */
static int valid_pid(const char *s)
{
    int n = (int)strlen(s);
    if (n < 1 || n > 9)
        return 0;
    for (int i = 0; i < n; i++)
        if (!isdigit((unsigned char)s[i]))
            return 0;
    return atoi(s) >= 2;
}

/* Đích của NOTIFY nhiều máy: "*" (mọi máy online) hoặc "pc01,pc02,..." (có dấu phẩy) */
static int is_multi_target(const char *t)
{
    return strcmp(t, "*") == 0 || strchr(t, ',') != NULL;
}

/* Tách "pc01,pc02,..." vào hosts[], bỏ hostname trùng. Trả số máy, hoặc -1 nếu sai
 * (phần rỗng, hostname sai định dạng, quá MAX_TARGETS máy). "*" trả 0 (chưa biết máy nào). */
static int parse_targets(const char *t, char hosts[][MAX_HOSTNAME])
{
    if (strcmp(t, "*") == 0)
        return 0;
    int n = 0;
    const char *p = t;
    for (;;) {
        size_t len = strcspn(p, ",");
        char host[MAX_LINE];
        memcpy(host, p, len);
        host[len] = '\0';
        if (!valid_hostname(host))
            return -1;
        int dup = 0;
        for (int i = 0; i < n; i++)
            dup = dup || strcmp(hosts[i], host) == 0;
        if (!dup) {
            if (n == MAX_TARGETS)
                return -1;
            snprintf(hosts[n++], MAX_HOSTNAME, "%s", host);
        }
        if (p[len] == '\0')
            return n;
        p += len + 1;
    }
}

/* NOTIFY tới nhiều máy: mỗi máy 1 job trong cùng 1 nhóm (jobs.h). Admin nhận 1 kết quả
 * tổng hợp "130 RESULT <n>" + mỗi máy 1 dòng "<hostname> <mã> <TÊN_MÃ>". */
static void notify_multi(Client *cl, const char *targets, const char *text)
{
    static char hosts[MAX_TARGETS][MAX_HOSTNAME];
    int n = parse_targets(targets, hosts);

    if (n == 0) {                               /* "*": mọi máy đang online */
        for (int i = 0; i < MAX_AGENTS && n < MAX_TARGETS; i++) {
            AgentInfo *a = agent_get(i);
            if (a->used && a->online && find_agent_slot(i) >= 0)
                snprintf(hosts[n++], MAX_HOSTNAME, "%s", a->hostname);
        }
        if (n == 0) {
            send_response(cl, RES_AGENT_OFFLINE, "AGENT_OFFLINE");
            return;
        }
    }

    int gid = group_begin((int)(cl - clients), n);
    if (gid < 0) {
        send_response(cl, RES_SERVER_ERR, "SERVER_ERR");
        return;
    }
    write_log("admin '%s' -> %s (%d may): NOTIFY %s", cl->username, targets, n, text);

    for (int i = 0; i < n; i++) {
        int idx = agent_find(hosts[i]);
        int agent_slot = idx >= 0 ? find_agent_slot(idx) : -1;
        if (idx < 0) {
            group_set(gid, i, hosts[i], RES_AGENT_NOT_FOUND, "AGENT_NOT_FOUND");
            continue;
        }
        if (!agent_get(idx)->online || agent_slot < 0) {
            group_set(gid, i, hosts[i], RES_AGENT_OFFLINE, "AGENT_OFFLINE");
            continue;
        }
        Job *job = job_create((int)(cl - clients), agent_slot, CMD_NOTIFY, hosts[i]);
        if (job == NULL) {
            group_set(gid, i, hosts[i], RES_SERVER_ERR, "SERVER_ERR");
            continue;
        }
        job_set_group(job, gid, i);
        char line[MAX_LINE];
        snprintf(line, sizeof(line), "%s %d %s %s", CMD_JOB, job->id, CMD_NOTIFY, text);
        if (send_line(clients[agent_slot].conn.fd, line) < 0)
            job_finish(job, RES_AGENT_OFFLINE, "AGENT_OFFLINE");
    }
    group_end(gid);     /* Mọi máy đều lỗi ngay -> admin nhận kết quả luôn */
}

/* NOTIFY <host> <nội dung...> | PS <host> | POWER <host> shutdown|reboot |
 * EXEC <host> <câu lệnh...> | KILL <host> <pid>
 * Tạo job, gửi "JOB <id> <loại> [tham số]" xuống agent. Admin CHƯA nhận phản hồi:
 * kết quả được gửi khi agent trả END (xem jobs.c). */
static void cmd_control(Client *cl, int argc, char *argv[])
{
    const char *type = argv[0];
    const char *arg = argc == 3 ? argv[2] : NULL;   /* Tham số gửi kèm cho agent */

    /* Cú pháp riêng từng lệnh */
    int ok;
    if (strcmp(type, CMD_NOTIFY) == 0 || strcmp(type, CMD_EXEC) == 0)
        ok = argc == 3 && valid_text(arg);
    else if (strcmp(type, CMD_PS) == 0)
        ok = argc == 2;
    else if (strcmp(type, CMD_KILL) == 0)
        ok = argc == 3 && valid_pid(arg);
    else    /* POWER */
        ok = argc == 3 && (strcmp(arg, POWER_SHUTDOWN) == 0 ||
                           strcmp(arg, POWER_REBOOT) == 0);

    /* NOTIFY được gửi tới nhiều máy: "*" hoặc danh sách cách nhau bởi dấu phẩy */
    static char tmp_hosts[MAX_TARGETS][MAX_HOSTNAME];
    int multi = strcmp(type, CMD_NOTIFY) == 0 && is_multi_target(argv[1]);
    int target_ok = multi ? parse_targets(argv[1], tmp_hosts) >= 0 : valid_hostname(argv[1]);

    /* Dòng "JOB <id> <loại> <tham số>" phải vừa MAX_LINE (id tối đa 9 chữ số) */
    size_t job_len = strlen("JOB 123456789 ") + strlen(type) +
                     (arg ? 1 + strlen(arg) : 0) + 2;
    if (!ok || !target_ok || job_len > MAX_LINE) {
        send_response(cl, RES_BAD_SYNTAX, "BAD_SYNTAX");
        return;
    }
    if (!cl->logged_in) {
        send_response(cl, RES_NOT_LOGGED_IN, "NOT_LOGGED_IN");
        return;
    }
    if (multi) {
        notify_multi(cl, argv[1], arg);
        return;
    }

    int idx = agent_find(argv[1]);
    if (idx < 0) {
        send_response(cl, RES_AGENT_NOT_FOUND, "AGENT_NOT_FOUND");
        return;
    }
    int agent_slot = find_agent_slot(idx);
    if (!agent_get(idx)->online || agent_slot < 0) {
        send_response(cl, RES_AGENT_OFFLINE, "AGENT_OFFLINE");
        return;
    }

    Job *job = job_create((int)(cl - clients), agent_slot, type, argv[1]);
    if (job == NULL) {
        send_response(cl, RES_SERVER_ERR, "SERVER_ERR");
        return;
    }

    char line[MAX_LINE];
    if (arg != NULL)
        snprintf(line, sizeof(line), "%s %d %s %s", CMD_JOB, job->id, type, arg);
    else
        snprintf(line, sizeof(line), "%s %d %s", CMD_JOB, job->id, type);

    /* Ghi log mọi lệnh điều khiển (EXEC ghi đầy đủ câu lệnh) */
    write_log("admin '%s' -> %s: %s%s%s (job #%d)", cl->username, argv[1], type,
              arg ? " " : "", arg ? arg : "", job->id);

    if (send_line(clients[agent_slot].conn.fd, line) < 0)
        job_finish(job, RES_AGENT_OFFLINE, "AGENT_OFFLINE");
}

/* ==================== Truyền file: PUT / DATA / EOF ====================
 *   admin: PUT <host> <tên> <số_byte>   -> server tạo job, gửi "JOB <id> PUT <tên> <số_byte>"
 *   server -> admin: 140 READY
 *   admin: DATA <base64> (nhiều lần)    -> server chuyển "DATA <id> <base64>" xuống agent
 *   admin: EOF <crc32>                  -> server chuyển "EOF <id> <crc32>"
 *   agent kiểm tra số byte + CRC, lưu file, trả OUT/END như mọi job -> admin nhận 130 RESULT.
 * DATA/EOF không bao giờ có phản hồi riêng: nếu job đã kết thúc (vd agent báo lỗi, quá hạn)
 * thì bị bỏ qua, admin sẽ đọc được lỗi đó sau khi gửi EOF. */

/* Số byte của PUT: 1..9 chữ số, 0..MAX_FILE_SIZE. Trả giá trị, hoặc -1 nếu sai. */
static long parse_size(const char *s)
{
    int n = (int)strlen(s);
    if (n < 1 || n > 9 || strspn(s, "0123456789") != (size_t)n)
        return -1;
    long v = atol(s);
    return v <= MAX_FILE_SIZE ? v : -1;
}

/* PUT <hostname> <tên_file> <số_byte> */
static void cmd_put(Client *cl, int argc, char *argv[])
{
    long size = argc == 4 ? parse_size(argv[3]) : -1;
    if (argc != 4 || !valid_hostname(argv[1]) || !valid_filename(argv[2]) || size < 0) {
        send_response(cl, RES_BAD_SYNTAX, "BAD_SYNTAX");
        return;
    }
    if (!cl->logged_in) {
        send_response(cl, RES_NOT_LOGGED_IN, "NOT_LOGGED_IN");
        return;
    }
    int idx = agent_find(argv[1]);
    if (idx < 0) {
        send_response(cl, RES_AGENT_NOT_FOUND, "AGENT_NOT_FOUND");
        return;
    }
    int agent_slot = find_agent_slot(idx);
    if (!agent_get(idx)->online || agent_slot < 0) {
        send_response(cl, RES_AGENT_OFFLINE, "AGENT_OFFLINE");
        return;
    }
    Job *job = job_create((int)(cl - clients), agent_slot, CMD_PUT, argv[1]);
    if (job == NULL) {
        send_response(cl, RES_SERVER_ERR, "SERVER_ERR");
        return;
    }
    job->file_size = size;

    write_log("admin '%s' -> %s: PUT %s (%ld bytes) (job #%d)", cl->username, argv[1], argv[2],
              size, job->id);
    char line[MAX_LINE];
    snprintf(line, sizeof(line), "%s %d %s %s %ld", CMD_JOB, job->id, CMD_PUT, argv[2], size);
    if (send_line(clients[agent_slot].conn.fd, line) < 0) {
        job_finish(job, RES_AGENT_OFFLINE, "AGENT_OFFLINE");
        return;
    }
    send_response(cl, RES_READY, "READY");
}

/* Job PUT đang nhận dữ liệu của admin này (chưa EOF), hoặc NULL */
static Job *put_job_of(Client *cl)
{
    Job *job = cl->type == CLIENT_ADMIN ? job_of_admin((int)(cl - clients)) : NULL;
    return job && strcmp(job->type, CMD_PUT) == 0 && !job->file_eof ? job : NULL;
}

/* DATA <base64> — chuyển xuống agent, không phản hồi */
static void cmd_data(Client *cl, int argc, char *argv[])
{
    Job *job = put_job_of(cl);
    if (job == NULL)
        return;                         /* Job đã kết thúc / không có: bỏ qua */
    int n = argc == 2 ? b64_decoded_len(argv[1]) : -1;
    if (n < 0 || job->file_received + n > job->file_size) {
        job_finish(job, RES_BAD_SYNTAX, "BAD_SYNTAX");
        return;
    }
    char line[MAX_LINE];
    snprintf(line, sizeof(line), "%s %d %s", CMD_DATA, job->id, argv[1]);
    if (send_line(clients[job->agent_slot].conn.fd, line) < 0) {
        job_finish(job, RES_AGENT_OFFLINE, "AGENT_OFFLINE");
        return;
    }
    job->file_received += n;
    job->deadline = time(NULL) + JOB_TIMEOUT;   /* Còn dữ liệu đến -> gia hạn */
}

/* EOF <crc32> — đủ số byte thì chuyển xuống agent, chờ agent trả END */
static void cmd_eof(Client *cl, int argc, char *argv[])
{
    Job *job = put_job_of(cl);
    if (job == NULL)
        return;
    int crc_ok = argc == 2 && strlen(argv[1]) == 8 &&
                 strspn(argv[1], "0123456789abcdefABCDEF") == 8;
    if (!crc_ok || job->file_received != job->file_size) {
        job_finish(job, RES_BAD_SYNTAX, "BAD_SYNTAX");
        return;
    }
    char line[MAX_LINE];
    snprintf(line, sizeof(line), "%s %d %s", CMD_EOF, job->id, argv[1]);
    if (send_line(clients[job->agent_slot].conn.fd, line) < 0) {
        job_finish(job, RES_AGENT_OFFLINE, "AGENT_OFFLINE");
        return;
    }
    job->file_eof = 1;
    job->deadline = time(NULL) + JOB_TIMEOUT;
}

/* OUT <job_id> [<1 dòng output...>] — thành công thì KHÔNG phản hồi */
static void cmd_out(Client *cl, int argc, char *argv[])
{
    int id = argc >= 2 ? parse_job_id(argv[1]) : -1;
    if (argc < 2 || id < 0) {
        send_response(cl, RES_BAD_SYNTAX, "BAD_SYNTAX");
        return;
    }
    if (cl->type != CLIENT_AGENT) {
        send_response(cl, RES_NOT_REGISTERED, "NOT_REGISTERED");
        return;
    }
    /* Job đã xong/quá hạn/bị huỷ, hoặc không phải của agent này: bỏ qua */
    Job *job = job_find(id);
    if (job == NULL || job->agent_slot != (int)(cl - clients))
        return;
    job_add_line(job, argc == 3 ? argv[2] : "");    /* "OUT <id>" = dòng trống */
}

/* END <job_id> <mã> <TÊN_MÃ> — thành công thì KHÔNG phản hồi */
static void cmd_end(Client *cl, int argc, char *argv[])
{
    int id = argc == 4 ? parse_job_id(argv[1]) : -1;
    int code_ok = argc == 4 && strlen(argv[2]) == 3 &&
                  isdigit((unsigned char)argv[2][0]) &&
                  isdigit((unsigned char)argv[2][1]) &&
                  isdigit((unsigned char)argv[2][2]);
    if (id < 0 || !code_ok) {
        send_response(cl, RES_BAD_SYNTAX, "BAD_SYNTAX");
        return;
    }
    if (cl->type != CLIENT_AGENT) {
        send_response(cl, RES_NOT_REGISTERED, "NOT_REGISTERED");
        return;
    }
    Job *job = job_find(id);
    if (job == NULL || job->agent_slot != (int)(cl - clients)) {
        write_log("%s:%d -> END for unknown job #%d, ignored", cl->ip, cl->port, id);
        return;
    }
    job_finish(job, atoi(argv[2]), argv[3]);
}

/* ==================== Hàm chính ==================== */

/* Độ dài phần "HELLO AGENT <hostname> <ip>" (bỏ khoá ở cuối, nếu có) để ghi log */
static int hello_prefix_len(const char *line)
{
    const char *p = line;
    for (int words = 0; *p; p++)
        if (*p == ' ' && ++words == 4)
            break;
    return (int)(p - line);
}

int handle_line(Client *cl, const char *line)
{
    /* Dòng rỗng: bỏ qua, không phản hồi (protocol.md mục 1.1) */
    if (line[0] == '\0')
        return HANDLE_KEEP;

    /* Tên lệnh = phần trước dấu cách đầu tiên */
    char cmd[MAX_LINE];
    size_t cmd_len = strcspn(line, " ");
    memcpy(cmd, line, cmd_len);
    cmd[cmd_len] = '\0';

    /* Ghi log lệnh nhận được. Không log HEARTBEAT/OUT/END (quá nhiều; kết quả job
     * được ghi riêng trong jobs.c), và không bao giờ ghi mật khẩu của LOGIN / khoá của HELLO. */
    if (strcmp(cmd, CMD_LOGIN) == 0)
        write_log("%s:%d -> LOGIN ...", cl->ip, cl->port);
    else if (strcmp(cmd, CMD_DATA) == 0)        /* Dữ liệu file: hàng nghìn dòng, không ghi */
        ;
    else if (strcmp(cmd, CMD_HELLO) == 0)       /* Không ghi khoá agent: chỉ 4 từ đầu */
        write_log("%s:%d -> %.*s", cl->ip, cl->port, hello_prefix_len(line), line);
    else if (strcmp(cmd, CMD_HEARTBEAT) != 0 && strcmp(cmd, CMD_OUT) != 0 &&
             strcmp(cmd, CMD_END) != 0)
        write_log("%s:%d -> %s", cl->ip, cl->port, line);

    /* 1. Lệnh có tồn tại không */
    int is_control = strcmp(cmd, CMD_NOTIFY) == 0 || strcmp(cmd, CMD_PS) == 0 ||
                     strcmp(cmd, CMD_POWER) == 0 || strcmp(cmd, CMD_EXEC) == 0 ||
                     strcmp(cmd, CMD_KILL) == 0;
    int known = is_control ||
                strcmp(cmd, CMD_HELLO) == 0 || strcmp(cmd, CMD_HEARTBEAT) == 0 ||
                strcmp(cmd, CMD_OUT) == 0 || strcmp(cmd, CMD_END) == 0 ||
                strcmp(cmd, CMD_LOGIN) == 0 || strcmp(cmd, CMD_LOGOUT) == 0 ||
                strcmp(cmd, CMD_LIST_AGENTS) == 0 || strcmp(cmd, CMD_QUIT) == 0 ||
                strcmp(cmd, CMD_ALERTS) == 0 || strcmp(cmd, CMD_PUT) == 0 ||
                strcmp(cmd, CMD_DATA) == 0 || strcmp(cmd, CMD_EOF) == 0;
    if (!known) {
        send_response(cl, RES_UNKNOWN_CMD, "UNKNOWN_CMD");
        return HANDLE_KEEP;
    }

    /* 2. Admin đang chờ kết quả job thì chỉ được QUIT (và DATA/EOF của PUT) */
    if (cl->type == CLIENT_ADMIN && strcmp(cmd, CMD_QUIT) != 0 &&
        strcmp(cmd, CMD_DATA) != 0 && strcmp(cmd, CMD_EOF) != 0 &&
        job_of_admin((int)(cl - clients)) != NULL) {
        send_response(cl, RES_BUSY, "BUSY");
        return HANDLE_KEEP;
    }

    /* 3. Tách thành các từ: argv[0] là tên lệnh.
     * NOTIFY/EXEC/OUT: từ thứ 3 là phần còn lại của dòng (được chứa dấu cách). */
    char buf[MAX_LINE];
    char *argv[MAX_TOKENS];
    snprintf(buf, sizeof(buf), "%s", line);
    int rest = strcmp(cmd, CMD_NOTIFY) == 0 || strcmp(cmd, CMD_EXEC) == 0 ||
               strcmp(cmd, CMD_OUT) == 0;
    int argc = split_tokens(buf, argv, rest ? 3 : MAX_TOKENS, rest);
    if (argc < 0 && (strcmp(cmd, CMD_DATA) == 0 || strcmp(cmd, CMD_EOF) == 0)) {
        cmd_data(cl, 0, argv);          /* DATA/EOF sai: kết thúc job PUT (nếu có), không phản hồi */
        return HANDLE_KEEP;
    }
    if (argc < 0) {     /* Có từ rỗng hoặc quá nhiều từ */
        send_response(cl, RES_BAD_SYNTAX, "BAD_SYNTAX");
        return HANDLE_KEEP;
    }

    if (strcmp(cmd, CMD_HELLO) == 0)
        cmd_hello(cl, argc, argv);
    else if (strcmp(cmd, CMD_HEARTBEAT) == 0)
        cmd_heartbeat(cl, argc, argv);
    else if (strcmp(cmd, CMD_OUT) == 0)
        cmd_out(cl, argc, argv);
    else if (strcmp(cmd, CMD_END) == 0)
        cmd_end(cl, argc, argv);
    else if (strcmp(cmd, CMD_LOGIN) == 0)
        cmd_login(cl, argc, argv);
    else if (strcmp(cmd, CMD_LOGOUT) == 0)
        cmd_logout(cl, argc);
    else if (strcmp(cmd, CMD_LIST_AGENTS) == 0)
        cmd_list_agents(cl, argc);
    else if (strcmp(cmd, CMD_ALERTS) == 0)
        cmd_alerts(cl, argc);
    else if (strcmp(cmd, CMD_PUT) == 0)
        cmd_put(cl, argc, argv);
    else if (strcmp(cmd, CMD_DATA) == 0)
        cmd_data(cl, argc, argv);
    else if (strcmp(cmd, CMD_EOF) == 0)
        cmd_eof(cl, argc, argv);
    else if (is_control)
        cmd_control(cl, argc, argv);
    else if (strcmp(cmd, CMD_QUIT) == 0) {
        if (argc != 1) {
            send_response(cl, RES_BAD_SYNTAX, "BAD_SYNTAX");
            return HANDLE_KEEP;
        }
        send_response(cl, RES_BYE, "BYE");
        return HANDLE_CLOSE;
    }
    return HANDLE_KEEP;
}
