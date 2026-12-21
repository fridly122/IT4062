/*
 * admin/main.c - Client dòng lệnh cho quản trị viên
 *
 * Cách dùng: ./bin/admin <server> <port>   (server: IP hoặc tên miền)
 *
 * Menu:
 *   1. Đăng nhập              -> LOGIN <username> <password>
 *   2. Xem danh sách máy      -> LIST_AGENTS
 *   3. Gửi thông báo          -> NOTIFY <hostname>|<h1,h2,...>|* <nội dung...>
 *   4. Xem tiến trình         -> PS <hostname>
 *   5. Tắt / khởi động lại    -> POWER <hostname> shutdown|reboot
 *   6. Chạy lệnh từ xa        -> EXEC <hostname> <câu lệnh...>
 *   7. Đăng xuất              -> LOGOUT
 *   8. Kết thúc tiến trình    -> KILL <hostname> <pid>
 *   9. Xem cảnh báo           -> ALERTS
 *  10. Gửi file xuống máy     -> PUT <hostname> <tên> <số_byte>, DATA <base64>..., EOF <crc32>
 *   0. Thoát                  -> QUIT
 *
 * Lệnh 3-6, 8 là "job": server chuyển xuống agent, chờ agent làm xong rồi mới trả
 * "130 RESULT <n>" + n dòng (tối đa JOB_TIMEOUT giây), xem docs/protocol.md mục 4.
 */

#include <arpa/inet.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/stat.h>

#include "codec.h"
#include "net.h"
#include "protocol.h"
#include "stream.h"

static void print_usage(const char *prog)
{
    fprintf(stderr, "Usage: %s <server> <port>   (server: IP hoac ten mien)\n", prog);
    fprintf(stderr, "Vi du: %s 127.0.0.1 %d\n", prog, DEFAULT_PORT);
}

/* In prompt rồi đọc 1 dòng từ bàn phím (bỏ '\n' cuối).
 * Trả 0 nếu ok, -1 nếu hết input (Ctrl+D). */
static int read_input(const char *prompt, char *buf, int size)
{
    printf("%s", prompt);
    fflush(stdout);                     /* In prompt ngay (chưa có '\n') */
    if (fgets(buf, size, stdin) == NULL)
        return -1;
    buf[strcspn(buf, "\r\n")] = '\0';   /* Cắt bỏ ký tự xuống dòng */
    return 0;
}

/* Gửi 1 lệnh và chờ 1 dòng phản hồi.
 * Mất kết nối thì in thông báo và thoát chương trình. Trả mã phản hồi. */
static int request(Conn *c, const char *cmd, char *resp, int size)
{
    if (send_line(c->fd, cmd) < 0 || recv_line(c, resp, size) < 0) {
        printf("[admin] mat ket noi toi server, thoat.\n");
        close(c->fd);
        exit(1);
    }
    return atoi(resp);      /* "110 LOGIN_OK admin" -> 110 */
}

/* Chuỗi chỉ gồm ký tự in được, không có dấu cách (để làm 1 tham số) */
static int valid_word(const char *s)
{
    if (s[0] == '\0')
        return 0;
    for (; *s; s++)
        if (*s <= ' ' || *s > '~')
            return 0;
    return 1;
}

/* 1. Đăng nhập */
static void do_login(Conn *c)
{
    char user[MAX_LINE], pass[MAX_LINE];
    if (read_input("Username: ", user, sizeof(user)) < 0 ||
        read_input("Password: ", pass, sizeof(pass)) < 0)
        return;

    if (!valid_word(user) || !valid_word(pass) ||
        strlen(user) >= MAX_USERNAME || strlen(pass) >= MAX_PASSWORD) {
        printf("=> Username/password phai 1-%d ky tu, khong co dau cach.\n", MAX_USERNAME - 1);
        return;
    }

    char cmd[MAX_LINE], resp[MAX_LINE];
    /* Độ dài đã kiểm tra ở trên; "%.*s" giới hạn thêm để compiler biết
     * chuỗi ghép chắc chắn vừa cmd (tránh cảnh báo -Wformat-truncation) */
    snprintf(cmd, sizeof(cmd), "%s %.*s %.*s", CMD_LOGIN,
             MAX_USERNAME - 1, user, MAX_PASSWORD - 1, pass);
    int code = request(c, cmd, resp, sizeof(resp));

    if (code == RES_LOGIN_OK)
        printf("=> Dang nhap thanh cong.\n");
    else if (code == RES_WRONG_PASS)
        printf("=> Sai username hoac password.\n");
    else if (code == RES_ALREADY_LOGGED_IN)
        printf("=> Ban da dang nhap roi.\n");
    else
        printf("=> Loi: %s\n", resp);
}

/* Danh sách hostname của lần xem gần nhất: để chọn máy bằng STT */
#define MAX_LIST 256
static char last_hosts[MAX_LIST][MAX_HOSTNAME];
static int last_count = 0;

/* Đọc thêm 1 dòng dữ liệu của phản hồi nhiều dòng; mất kết nối thì thoát */
static void recv_data_line(Conn *c, char *buf, int size)
{
    if (recv_line(c, buf, size) < 0) {
        printf("[admin] mat ket noi toi server, thoat.\n");
        close(c->fd);
        exit(1);
    }
}

/* Lấy <n> từ dòng đầu của phản hồi nhiều dòng "<mã> <TÊN> <n>" */
static int parse_count(const char *resp)
{
    int code, n;
    char name[32];
    if (sscanf(resp, "%d %31s %d", &code, name, &n) != 3 || n < 0)
        return 0;
    return n;
}

/* 2. Xem danh sách máy */
static void do_list(Conn *c)
{
    char resp[MAX_LINE];
    int code = request(c, CMD_LIST_AGENTS, resp, sizeof(resp));

    if (code == RES_NOT_LOGGED_IN) {
        printf("=> Ban can dang nhap truoc.\n");
        return;
    }
    if (code != RES_LIST) {
        printf("=> Loi: %s\n", resp);
        return;
    }

    /* "120 LIST <n>" rồi đúng n dòng: "<host> <status> <cpu> <ram> <ip> <last_seen>".
     * Phải đọc đủ n dòng (kể cả dòng lỗi định dạng) để không lệch các phản hồi sau. */
    int n = parse_count(resp);
    last_count = 0;

    if (n == 0) {
        printf("=> Chua co may nao ket noi.\n");
        return;
    }

    printf("\n%-4s | %-20s | %-10s | %-5s | %-5s | %-13s | %-15s | %-10s | %s\n",
           "STT", "Hostname", "Trang thai", "CPU", "RAM", "RAM dung/tong", "IP", "Lan cuoi",
           "Canh bao");
    printf("-----+----------------------+------------+-------+-------+---------------+"
           "-----------------+------------+---------\n");
    char warn[MAX_LINE] = "";           /* Các máy đang cảnh báo, in cuối bảng */

    for (int i = 0; i < n; i++) {
        char line[MAX_LINE];
        recv_data_line(c, line, sizeof(line));

        char host[MAX_HOSTNAME], status[16], cpu[8], ram[8], ip[48];
        char used[24] = "-", total[24] = "-", alert[16] = "-";
        long seen;
        /* %63s: đọc tối đa 63 ký tự, vừa mảng host[64].
         * 3 cột cuối (RAM đã dùng / tổng MB, cảnh báo) có thể là "-" hoặc không có (server cũ) */
        if (sscanf(line, "%63s %15s %7s %7s %47s %ld %23s %23s %15s",
                   host, status, cpu, ram, ip, &seen, used, total, alert) < 6)
            continue;                   /* Dòng sai định dạng: bỏ qua */
        long used_mb = atol(used), total_mb = atol(total);     /* "-" -> 0 */

        /* RAM đã dùng / tổng, đổi MB -> GB, vd "11.0/16.0 GB" */
        char mem_s[32] = "-";
        if (total_mb > 0)
            snprintf(mem_s, sizeof(mem_s), "%.1f/%.1f GB", used_mb / 1024.0, total_mb / 1024.0);

        /* Thêm dấu % cho số liệu (giữ nguyên "-") */
        char cpu_s[12], ram_s[12];
        snprintf(cpu_s, sizeof(cpu_s), strcmp(cpu, "-") == 0 ? "%s" : "%s%%", cpu);
        snprintf(ram_s, sizeof(ram_s), strcmp(ram, "-") == 0 ? "%s" : "%s%%", ram);

        if (last_count < MAX_LIST)
            snprintf(last_hosts[last_count++], MAX_HOSTNAME, "%s", host);
        /* Cảnh báo: "cpu" -> "CPU cao", "cpu,ram" -> "CPU+RAM cao" */
        char alert_s[24] = "";
        if (strcmp(alert, "-") != 0) {
            snprintf(alert_s, sizeof(alert_s), "%s%s%s cao", strstr(alert, "cpu") ? "CPU" : "",
                     strstr(alert, "cpu") && strstr(alert, "ram") ? "+" : "",
                     strstr(alert, "ram") ? "RAM" : "");
            size_t wl = strlen(warn);
            snprintf(warn + wl, sizeof(warn) - wl, "%s%s (%s)", wl ? ", " : "", host, alert_s);
        }
        char seen_s[24];
        snprintf(seen_s, sizeof(seen_s), "%lds truoc", seen);
        printf("%-4d | %-20s | %-10s | %-5s | %-5s | %-13s | %-15s | %-10s | %s\n",
               last_count, host, status, cpu_s, ram_s, mem_s, ip, seen_s, alert_s);
    }

    printf("\nTong: %d may\n", n);
    if (warn[0])
        printf("!!! CANH BAO: %s. Xem lich su: muc 9.\n", warn);
}

/* ==================== Lệnh điều khiển (3-6) ==================== */

/* Đổi 1 lựa chọn (STT của lần xem danh sách gần nhất, hoặc hostname) thành hostname.
 * Trả 0 nếu hợp lệ, -1 nếu không (đã in lý do). */
static int resolve_agent(const char *input, char *host, int size)
{
    /* Toàn chữ số -> STT */
    if (input[0] != '\0' && strspn(input, "0123456789") == strlen(input)) {
        int stt = atoi(input);
        if (last_count == 0) {
            printf("=> Hay xem danh sach may (muc 2) truoc khi chon theo STT.\n");
            return -1;
        }
        if (stt < 1 || stt > last_count) {
            printf("=> STT phai tu 1 den %d.\n", last_count);
            return -1;
        }
        snprintf(host, size, "%s", last_hosts[stt - 1]);
        return 0;
    }

    if (!valid_word(input) || strlen(input) >= MAX_HOSTNAME || strchr(input, ',') != NULL) {
        printf("=> Hostname khong hop le.\n");
        return -1;
    }
    snprintf(host, size, "%.*s", MAX_HOSTNAME - 1, input);
    return 0;
}

/* Chọn 1 máy. Trả 0 và ghi hostname vào host nếu hợp lệ, -1 nếu không. */
static int choose_agent(char *host, int size)
{
    char input[MAX_LINE];
    if (read_input("Chon may (STT trong danh sach, hoac hostname): ", input, sizeof(input)) < 0)
        return -1;
    return resolve_agent(input, host, size);
}

/* Chọn 1 hoặc nhiều máy cho NOTIFY: "*" = mọi máy online, hoặc nhiều lựa chọn cách nhau
 * bởi dấu phẩy, vd "1,3,lab1-pc05". Ghi vào out dạng server hiểu: "*" hoặc "h1,h2,...". */
static int choose_targets(char *out, int size)
{
    char input[MAX_LINE];
    if (read_input("Chon may (STT, hostname; nhieu may cach nhau dau phay; * = ca phong): ",
                   input, sizeof(input)) < 0)
        return -1;
    if (strcmp(input, "*") == 0) {
        snprintf(out, size, "*");
        return 0;
    }

    int len = 0;
    out[0] = '\0';
    char *save = NULL;
    for (char *tok = strtok_r(input, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
        char host[MAX_HOSTNAME];
        if (resolve_agent(tok, host, sizeof(host)) < 0)
            return -1;
        int n = snprintf(out + len, size - len, "%s%s", len ? "," : "", host);
        if (n >= size - len) {
            printf("=> Danh sach may qua dai.\n");
            return -1;
        }
        len += n;
    }
    if (len == 0) {
        printf("=> Hostname khong hop le.\n");
        return -1;
    }
    return 0;
}

/* Hỏi lại trước khi làm việc nguy hiểm. Trả 1 nếu người dùng gõ y. */
static int confirm(const char *question)
{
    char ans[MAX_LINE];
    printf("%s (y/n): ", question);
    fflush(stdout);
    if (fgets(ans, sizeof(ans), stdin) == NULL)
        return 0;
    return ans[0] == 'y' || ans[0] == 'Y';
}

/* Đọc nội dung tự do (thông báo, câu lệnh): bỏ ký tự điều khiển (vd tab -> dấu cách).
 * Trả 0 nếu có nội dung, -1 nếu rỗng hoặc hết input. */
static int read_text(const char *prompt, char *buf, int size)
{
    if (read_input(prompt, buf, size) < 0)
        return -1;
    for (char *p = buf; *p; p++)
        if ((unsigned char)*p < 32 || *p == 127)
            *p = ' ';
    if (buf[0] == '\0') {
        printf("=> Noi dung khong duoc de trong.\n");
        return -1;
    }
    return 0;
}

/* Giải thích mã lỗi của lệnh điều khiển cho dễ hiểu */
static void print_job_error(int code, const char *resp)
{
    switch (code) {
    case RES_BAD_SYNTAX:      printf("=> Sai cu phap (hostname hoac noi dung khong hop le).\n"); break;
    case RES_NOT_LOGGED_IN:   printf("=> Ban can dang nhap truoc.\n"); break;
    case RES_AGENT_NOT_FOUND: printf("=> Khong tim thay may nay (chua tung ket noi).\n"); break;
    case RES_AGENT_OFFLINE:   printf("=> May dang offline (hoac vua mat ket noi).\n"); break;
    case RES_FORBIDDEN:       printf("=> May tu choi lenh nay (agent chua bat quyen "
                                     "--allow-power / --allow-exec, hoac khong du quyen "
                                     "ket thuc tien trinh do).\n"); break;
    case RES_NO_SUCH_PROCESS: printf("=> Khong co tien trinh voi PID nay tren may do.\n"); break;
    case RES_BUSY:            printf("=> Dang cho ket qua cua lenh truoc.\n"); break;
    case RES_AGENT_TIMEOUT:   printf("=> May khong tra loi trong %d giay.\n", JOB_TIMEOUT); break;
    default:                  printf("=> Loi: %s\n", resp); break;
    }
}

static void print_result(Conn *c, int code, const char *resp, int multi);

/* Gửi 1 lệnh điều khiển, chờ kết quả và in ra.
 * Thành công: "130 RESULT <n>" rồi n dòng output.
 * multi = 1: kết quả của NOTIFY nhiều máy, mỗi dòng "<hostname> <mã> <TÊN_MÃ>". */
static void run_job_ex(Conn *c, const char *cmd, int multi)
{
    if (strlen(cmd) + 2 > MAX_LINE) {
        printf("=> Noi dung qua dai (toi da khoang %d ky tu).\n", MAX_LINE - 100);
        return;
    }

    printf("Dang cho may tra loi (toi da %d giay)...\n", JOB_TIMEOUT);
    char resp[MAX_LINE];
    int code = request(c, cmd, resp, sizeof(resp));
    print_result(c, code, resp, multi);
}

/* In kết quả 1 job từ dòng phản hồi đầu resp (mã code); RESULT thì đọc tiếp n dòng */
static void print_result(Conn *c, int code, const char *resp, int multi)
{
    if (code != RES_RESULT) {
        print_job_error(code, resp);
        return;
    }

    int n = parse_count(resp);
    printf("----- Ket qua (%d %s) -----\n", n, multi ? "may" : "dong");
    int ok = 0;
    for (int i = 0; i < n; i++) {       /* Phải đọc đủ n dòng */
        char line[MAX_LINE];
        recv_data_line(c, line, sizeof(line));
        if (multi) {
            char host[MAX_HOSTNAME], name[32];
            int code = 0;
            if (sscanf(line, "%63s %d %31s", host, &code, name) == 3) {
                printf("  %-20s %s\n", host, code == RES_OK ? "OK" : name);
                ok += code == RES_OK;
                continue;
            }
        }
        printf("%s\n", line);
    }
    printf("-----------------------------\n");
    if (multi)
        printf("=> Da gui toi %d/%d may.\n", ok, n);
}

static void run_job(Conn *c, const char *cmd)
{
    run_job_ex(c, cmd, 0);
}

/* 3. Gửi thông báo tới 1 máy, nhiều máy hoặc cả phòng */
static void do_notify(Conn *c)
{
    char targets[MAX_LINE], text[MAX_LINE];
    if (choose_targets(targets, sizeof(targets)) < 0 || read_text("Noi dung: ", text, sizeof(text)) < 0)
        return;
    /* cmd đủ lớn cho tên lệnh + máy + text; độ dài thật được kiểm tra trong run_job */
    char cmd[MAX_LINE * 2 + 16];
    snprintf(cmd, sizeof(cmd), "%s %s %s", CMD_NOTIFY, targets, text);
    run_job_ex(c, cmd, strcmp(targets, "*") == 0 || strchr(targets, ',') != NULL);
}

/* 4. Xem tiến trình */
static void do_ps(Conn *c)
{
    char host[MAX_HOSTNAME];
    if (choose_agent(host, sizeof(host)) < 0)
        return;
    char cmd[MAX_HOSTNAME + 16];
    snprintf(cmd, sizeof(cmd), "%s %s", CMD_PS, host);
    run_job(c, cmd);
    printf("(Muon ket thuc 1 tien trinh: chon muc 8 va nhap PID o cot dau.)\n");
}

/* 5. Tắt / khởi động lại máy */
static void do_power(Conn *c)
{
    char host[MAX_HOSTNAME], choice[MAX_LINE];
    if (choose_agent(host, sizeof(host)) < 0)
        return;
    if (read_input("1. Tat may (shutdown)  2. Khoi dong lai (reboot)  - Chon: ",
                   choice, sizeof(choice)) < 0)
        return;

    const char *action;
    if (strcmp(choice, "1") == 0)
        action = POWER_SHUTDOWN;
    else if (strcmp(choice, "2") == 0)
        action = POWER_REBOOT;
    else {
        printf("=> Lua chon khong hop le.\n");
        return;
    }

    char question[MAX_LINE];
    snprintf(question, sizeof(question), "Xac nhan %s may %s?", action, host);
    if (!confirm(question)) {
        printf("=> Da huy.\n");
        return;
    }
    char cmd[MAX_HOSTNAME + 32];
    snprintf(cmd, sizeof(cmd), "%s %s %s", CMD_POWER, host, action);
    run_job(c, cmd);
}

/* 6. Chạy lệnh từ xa */
static void do_exec(Conn *c)
{
    char host[MAX_HOSTNAME], command[MAX_LINE];
    if (choose_agent(host, sizeof(host)) < 0 || read_text("Cau lenh: ", command, sizeof(command)) < 0)
        return;

    char question[MAX_LINE + MAX_HOSTNAME + 32];
    snprintf(question, sizeof(question), "Chay \"%s\" tren may %s?", command, host);
    if (!confirm(question)) {
        printf("=> Da huy.\n");
        return;
    }
    char cmd[MAX_LINE + MAX_HOSTNAME + 16];
    snprintf(cmd, sizeof(cmd), "%s %s %s", CMD_EXEC, host, command);
    run_job(c, cmd);
}

/* 8. Kết thúc tiến trình (xem PID bằng mục 4) */
static void do_kill(Conn *c)
{
    char host[MAX_HOSTNAME], pid[MAX_LINE];
    if (choose_agent(host, sizeof(host)) < 0 || read_input("PID (xem o muc 4): ", pid, sizeof(pid)) < 0)
        return;
    if (pid[0] == '\0' || strspn(pid, "0123456789") != strlen(pid) || strlen(pid) > 9 ||
        atoi(pid) < 2) {
        printf("=> PID phai la so nguyen >= 2.\n");
        return;
    }
    char question[MAX_LINE];
    snprintf(question, sizeof(question), "Ket thuc tien trinh %s tren may %s?", pid, host);
    if (!confirm(question)) {
        printf("=> Da huy.\n");
        return;
    }
    char cmd[MAX_HOSTNAME + 32];
    snprintf(cmd, sizeof(cmd), "%s %s %s", CMD_KILL, host, pid);
    run_job(c, cmd);
}

/* 9. Lịch sử cảnh báo vượt ngưỡng (ALERTS) */
static void do_alerts(Conn *c)
{
    char resp[MAX_LINE];
    int code = request(c, CMD_ALERTS, resp, sizeof(resp));
    if (code == RES_NOT_LOGGED_IN) {
        printf("=> Ban can dang nhap truoc.\n");
        return;
    }
    if (code != RES_LIST) {
        printf("=> Loi: %s\n", resp);
        return;
    }
    int n = parse_count(resp);
    if (n == 0) {
        printf("=> Chua co canh bao nao.\n");
        return;
    }
    printf("\n%-12s | %-20s | %-4s | %-12s | %s\n", "Thoi gian", "May", "", "Trang thai", "Gia tri");
    printf("-------------+----------------------+------+--------------+---------\n");
    for (int i = 0; i < n; i++) {       /* Phải đọc đủ n dòng */
        char line[MAX_LINE];
        recv_data_line(c, line, sizeof(line));
        long ago;
        char host[MAX_HOSTNAME], metric[8], state[8];
        int value, limit;
        if (sscanf(line, "%ld %63s %7s %7s %d %d", &ago, host, metric, state, &value, &limit) != 6)
            continue;
        char ago_s[24], val_s[32];
        snprintf(ago_s, sizeof(ago_s), "%lds truoc", ago);
        snprintf(val_s, sizeof(val_s), "%d%% (nguong %d%%)", value, limit);
        printf("%-12s | %-20s | %-4s | %-12s | %s\n", ago_s, host, strcmp(metric, "cpu") == 0 ? "CPU" : "RAM",
               strcmp(state, "on") == 0 ? "VUOT NGUONG" : "binh thuong", val_s);
    }
}

/* Gửi 1 dòng; mất kết nối thì báo và thoát chương trình */
static void send_or_exit(Conn *c, const char *line)
{
    if (send_line(c->fd, line) < 0) {
        printf("[admin] mat ket noi toi server, thoat.\n");
        close(c->fd);
        exit(1);
    }
}

/* 10. Gửi 1 file trên máy admin xuống máy trạm (agent lưu vào thư mục received/) */
static void do_put(Conn *c)
{
    char host[MAX_HOSTNAME], path[MAX_LINE], name[MAX_LINE];
    if (choose_agent(host, sizeof(host)) < 0 ||
        read_input("Duong dan file tren may nay: ", path, sizeof(path)) < 0)
        return;

    FILE *f = fopen(path, "rb");
    struct stat st;
    if (f == NULL || fstat(fileno(f), &st) < 0 || !S_ISREG(st.st_mode)) {
        printf("=> Khong mo duoc file: %s\n", path);
        if (f)
            fclose(f);
        return;
    }
    if (st.st_size > MAX_FILE_SIZE) {
        printf("=> File qua lon (%lld bytes), toi da %d bytes.\n", (long long)st.st_size, MAX_FILE_SIZE);
        fclose(f);
        return;
    }

    /* Tên lưu trên máy trạm: mặc định là tên file (bỏ đường dẫn) */
    const char *base = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
    char prompt[MAX_LINE + 64];
    snprintf(prompt, sizeof(prompt), "Ten file luu tren may tram [%.900s]: ", base);
    if (read_input(prompt, name, sizeof(name)) < 0) {
        fclose(f);
        return;
    }
    if (name[0] == '\0')
        snprintf(name, sizeof(name), "%s", base);
    if (!valid_filename(name)) {
        printf("=> Ten file chi gom chu, so, '.', '-', '_' (1-%d ky tu, khong bat dau bang '.').\n",
               MAX_FILENAME - 1);
        fclose(f);
        return;
    }

    long size = (long)st.st_size;
    char line[MAX_LINE], resp[MAX_LINE];
    snprintf(line, sizeof(line), "%s %s %s %ld", CMD_PUT, host, name, size);
    int code = request(c, line, resp, sizeof(resp));
    if (code != RES_READY) {
        print_job_error(code, resp);
        fclose(f);
        return;
    }

    /* Gửi nội dung: mỗi dòng "DATA <base64>" chở FILE_CHUNK byte, tính CRC-32 trên đường đi */
    unsigned char buf[FILE_CHUNK];
    char data[sizeof(CMD_DATA) + B64_LEN(FILE_CHUNK) + 2];
    uint32_t crc = 0;
    long sent = 0;
    size_t n;
    int next_pct = 25;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
        int k = snprintf(data, sizeof(data), "%s ", CMD_DATA);
        b64_encode(buf, (int)n, data + k);
        send_or_exit(c, data);
        crc = crc32_update(crc, buf, n);
        sent += (long)n;
        if (size > 0 && sent * 100 / size >= next_pct && sent < size) {
            printf("  ... %ld%% (%ld/%ld bytes)\n", sent * 100 / size, sent, size);
            next_pct = (int)(sent * 100 / size) / 25 * 25 + 25;
        }
    }
    fclose(f);
    snprintf(line, sizeof(line), "%s %08x", CMD_EOF, (unsigned)crc);
    send_or_exit(c, line);
    printf("Da gui %ld bytes (crc32 %08x), cho may tram kiem tra...\n", sent, (unsigned)crc);

    if (recv_line(c, resp, sizeof(resp)) < 0) {
        printf("[admin] mat ket noi toi server, thoat.\n");
        close(c->fd);
        exit(1);
    }
    print_result(c, atoi(resp), resp, 0);
}

/* 7. Đăng xuất */
static void do_logout(Conn *c)
{
    char resp[MAX_LINE];
    int code = request(c, CMD_LOGOUT, resp, sizeof(resp));
    if (code == RES_OK)
        printf("=> Da dang xuat.\n");
    else if (code == RES_NOT_LOGGED_IN)
        printf("=> Ban chua dang nhap.\n");
    else
        printf("=> Loi: %s\n", resp);
}

int main(int argc, char *argv[])
{
    if (argc != 3) {
        print_usage(argv[0]);
        return 1;
    }

    const char *server_host = argv[1];
    char *end;
    long port = strtol(argv[2], &end, 10);
    if (*end != '\0' || port <= 0 || port > 65535) {
        fprintf(stderr, "[admin] port khong hop le: %s\n", argv[2]);
        return 1;
    }

    signal(SIGPIPE, SIG_IGN);   /* Server tắt đột ngột: send() trả lỗi thay vì chết */

    printf("[admin] connecting to %s:%ld...\n", server_host, port);
    int fd = tcp_connect(server_host, (int)port);
    if (fd < 0)
        return 1;
    printf("[admin] da ket noi.\n");

    Conn conn;
    conn_init(&conn, fd);

    char choice[MAX_LINE];
    for (;;) {
        printf("\n===== QUAN LY PHONG MAY =====\n");
        printf("1. Dang nhap\n");
        printf("2. Xem danh sach may\n");
        printf("3. Gui thong bao\n");
        printf("4. Xem tien trinh\n");
        printf("5. Tat / khoi dong lai may\n");
        printf("6. Chay lenh tu xa\n");
        printf("7. Dang xuat\n");
        printf("8. Ket thuc tien trinh\n");
        printf("9. Xem canh bao (CPU/RAM vuot nguong)\n");
        printf("10. Gui file xuong may\n");
        printf("0. Thoat\n");
        if (read_input("Chon: ", choice, sizeof(choice)) < 0)
            break;                      /* Ctrl+D: coi như chọn Thoát */

        if (strcmp(choice, "1") == 0)
            do_login(&conn);
        else if (strcmp(choice, "2") == 0)
            do_list(&conn);
        else if (strcmp(choice, "3") == 0)
            do_notify(&conn);
        else if (strcmp(choice, "4") == 0)
            do_ps(&conn);
        else if (strcmp(choice, "5") == 0)
            do_power(&conn);
        else if (strcmp(choice, "6") == 0)
            do_exec(&conn);
        else if (strcmp(choice, "7") == 0)
            do_logout(&conn);
        else if (strcmp(choice, "8") == 0)
            do_kill(&conn);
        else if (strcmp(choice, "9") == 0)
            do_alerts(&conn);
        else if (strcmp(choice, "10") == 0)
            do_put(&conn);
        else if (strcmp(choice, "0") == 0)
            break;
        else
            printf("=> Lua chon khong hop le.\n");
    }

    /* Thoát: gửi QUIT, chờ "101 BYE" rồi đóng */
    char resp[MAX_LINE];
    request(&conn, CMD_QUIT, resp, sizeof(resp));
    printf("[admin] <- %s\n", resp);
    close(fd);
    return 0;
}
