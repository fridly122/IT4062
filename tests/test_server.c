/*
 * tests/test_server.c - Unit test cho server: handler.c, jobs.c, agents.c, accounts.c
 *
 * Không chạy main.c (vòng lặp select): test tự tạo "client" trong mảng clients[]
 * bằng socketpair(), gọi thẳng handle_line() rồi đọc xem server gửi gì về.
 *
 * Chạy: make test
 */

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/socket.h>

#include "accounts.h"
#include "agents.h"
#include "client.h"
#include "handler.h"
#include "jobs.h"
#include "log.h"
#include "protocol.h"
#include "test_util.h"

/* Mảng client: bình thường định nghĩa trong server/main.c */
Client clients[MAX_CLIENTS];

static int peer[MAX_CLIENTS];   /* Đầu socket "phía client" của từng ô */
static char out[64 * 1024];     /* Dữ liệu server gửi cho client gần nhất */
static int last_ret;            /* Giá trị handle_line trả về gần nhất */

/* Tạo client mới ở ô trống đầu tiên. Trả slot. */
static int new_client(void)
{
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].active)
            continue;
        int sv[2];
        if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0) {
            perror("socketpair");
            exit(1);
        }
        memset(&clients[i], 0, sizeof(clients[i]));
        clients[i].active = 1;
        conn_init(&clients[i].conn, sv[0]);
        snprintf(clients[i].ip, sizeof(clients[i].ip), "127.0.0.1");
        clients[i].port = 40000 + i;
        clients[i].agent_idx = -1;
        peer[i] = sv[1];
        return i;
    }
    fprintf(stderr, "het slot\n");
    exit(1);
}

/* Giống close_client() trong main.c */
static void close_client(int slot)
{
    Client *cl = &clients[slot];
    if (cl->type == CLIENT_AGENT) {
        agent_set_offline(cl->agent_idx, "test close");
        jobs_on_agent_closed(slot);
    } else if (cl->type == CLIENT_ADMIN)
        jobs_on_admin_closed(slot);
    close(cl->conn.fd);
    close(peer[slot]);
    cl->active = 0;
}

/* Gửi 1 dòng tới server (gọi handle_line), trả những gì server gửi lại cho client đó */
static const char *req(int slot, const char *line)
{
    last_ret = handle_line(&clients[slot], line);
    read_avail(peer[slot], out, sizeof(out), 0);
    return out;
}

/* Đọc những gì server đã gửi cho client ở slot (vd agent nhận JOB, admin nhận kết quả) */
static const char *got(int slot)
{
    read_avail(peer[slot], out, sizeof(out), 0);
    return out;
}

static int is(const char *s, const char *expect)
{
    if (strcmp(s, expect) != 0) {
        fprintf(stderr, "       nhan: \"%s\"  mong doi: \"%s\"\n", s, expect);
        return 0;
    }
    return 1;
}

/* Tạo agent đã HELLO */
static int new_agent(const char *host)
{
    int s = new_client();
    char line[128];
    snprintf(line, sizeof(line), "HELLO AGENT %s 10.0.0.1", host);
    req(s, line);
    return s;
}

/* Tạo admin đã LOGIN */
static int new_admin(void)
{
    int s = new_client();
    req(s, "LOGIN admin 123456");
    return s;
}

/* ==================== accounts.c ==================== */

static void test_accounts(void)
{
    char path[] = "/tmp/it4062_acc_XXXXXX";
    int fd = mkstemp(path);
    FILE *f = fdopen(fd, "w");
    fprintf(f, "# chu thich\n\nadmin 123456\r\n");
    fprintf(f, "khongcodaucach\n");                     /* sai: thiếu password */
    fprintf(f, "a b c\n");                              /* sai: password có dấu cách */
    fprintf(f, "%s x\n", "u23456789012345678901234567890123");  /* username quá dài */
    fprintf(f, "gv01 matkhau\n");
    for (int i = 0; i < MAX_ACCOUNTS; i++)              /* Quá MAX_ACCOUNTS */
        fprintf(f, "user%d pass%d\n", i, i);
    fclose(f);

    int n = accounts_load(path);
    CHECK("accounts: doc dung so tai khoan, bo dong sai, dung o MAX_ACCOUNTS", n == MAX_ACCOUNTS);
    CHECK("accounts: dung user/pass (file co CRLF)", accounts_check("admin", "123456"));
    CHECK("accounts: tai khoan thu 2", accounts_check("gv01", "matkhau"));
    CHECK("accounts: sai password", !accounts_check("admin", "sai"));
    CHECK("accounts: user khong ton tai", !accounts_check("nobody", "123456"));
    CHECK("accounts: tai khoan vuot MAX_ACCOUNTS bi bo", !accounts_check("user30", "pass30"));
    CHECK("accounts: file khong ton tai -> -1", accounts_load("/tmp/khong/ton/tai.txt") == -1);
    unlink(path);

    /* Nạp lại file chuẩn cho các test sau */
    char path2[] = "/tmp/it4062_acc_XXXXXX";
    fd = mkstemp(path2);
    f = fdopen(fd, "w");
    fprintf(f, "admin 123456\ngv01 matkhau\n");
    fclose(f);
    CHECK("accounts: nap lai thay the danh sach cu", accounts_load(path2) == 2 &&
          !accounts_check("user0", "pass0"));
    unlink(path2);
}

/* ==================== handler.c: lệnh cơ bản ==================== */

static void test_basic(void)
{
    int c = new_client();
    CHECK("dong rong: khong phan hoi", is(req(c, ""), "") && last_ret == HANDLE_KEEP);
    CHECK("lenh la -> 200", is(req(c, "abc xyz"), "200 UNKNOWN_CMD\r\n"));
    CHECK("chu thuong -> 200", is(req(c, "quit"), "200 UNKNOWN_CMD\r\n"));
    CHECK("2 dau cach lien nhau -> 201", is(req(c, "LOGIN  admin 123456"), "201 BAD_SYNTAX\r\n"));
    CHECK("dau cach cuoi dong -> 201", is(req(c, "LIST_AGENTS "), "201 BAD_SYNTAX\r\n"));
    CHECK("qua nhieu tu -> 201", is(req(c, "LOGIN a b c d e f g h i"), "201 BAD_SYNTAX\r\n"));
    CHECK("QUIT co tham so -> 201", is(req(c, "QUIT now"), "201 BAD_SYNTAX\r\n"));
    CHECK("QUIT -> 101 BYE + dong ket noi", is(req(c, "QUIT"), "101 BYE\r\n") &&
          last_ret == HANDLE_CLOSE);
    close_client(c);
}

static void test_hello_heartbeat(void)
{
    int c = new_client();
    CHECK("HELLO thieu tham so -> 201", is(req(c, "HELLO AGENT pc01"), "201 BAD_SYNTAX\r\n"));
    CHECK("HELLO sai role -> 201", is(req(c, "HELLO ADMIN pc01 10.0.0.1"), "201 BAD_SYNTAX\r\n"));
    CHECK("HELLO hostname co ky tu la -> 201", is(req(c, "HELLO AGENT pc/01 10.0.0.1"),
          "201 BAD_SYNTAX\r\n"));
    CHECK("HELLO hostname 64 ky tu -> 201", is(req(c,
          "HELLO AGENT aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa 10.0.0.1"),
          "201 BAD_SYNTAX\r\n"));
    CHECK("HELLO IP sai -> 201", is(req(c, "HELLO AGENT pc01 10.0.0.999"), "201 BAD_SYNTAX\r\n"));
    CHECK("HEARTBEAT truoc HELLO -> 303", is(req(c, "HEARTBEAT pc01 cpu=1 ram=2"),
          "303 NOT_REGISTERED\r\n"));
    CHECK("HELLO dung -> 100", is(req(c, "HELLO AGENT pc01 10.0.0.1"), "100 OK\r\n"));
    CHECK("HELLO lan 2 -> 302", is(req(c, "HELLO AGENT pc01 10.0.0.1"), "302 ALREADY_LOGGED_IN\r\n"));
    CHECK("agent LOGIN -> 302", is(req(c, "LOGIN admin 123456"), "302 ALREADY_LOGGED_IN\r\n"));

    int c2 = new_client();
    CHECK("HELLO trung hostname dang online -> 304", is(req(c2, "HELLO AGENT pc01 10.0.0.2"),
          "304 HOSTNAME_IN_USE\r\n"));

    CHECK("HEARTBEAT dung -> khong phan hoi", is(req(c, "HEARTBEAT pc01 cpu=23 ram=100"), ""));
    AgentInfo *a = agent_get(agent_find("pc01"));
    CHECK("HEARTBEAT luu cpu/ram", a->cpu == 23 && a->ram == 100 && a->has_data &&
          a->mem_total == 0);
    CHECK("HEARTBEAT co mem=<da dung>/<tong> -> luu MB", is(req(c, "HEARTBEAT pc01 cpu=1 ram=69 mem=11264/16384"),
          "") && a->mem_used == 11264 && a->mem_total == 16384);
    CHECK("HEARTBEAT mem=0/1 (bien) hop le", is(req(c, "HEARTBEAT pc01 cpu=1 ram=0 mem=0/1"), "") &&
          a->mem_used == 0 && a->mem_total == 1);
    req(c, "HEARTBEAT pc01 cpu=23 ram=100");    /* Không gửi mem= -> xoá số MB cũ */
    CHECK("HEARTBEAT khong co mem -> mem_total ve 0", a->mem_total == 0);
    CHECK("HEARTBEAT sai hostname -> 303", is(req(c, "HEARTBEAT pc02 cpu=1 ram=1"),
          "303 NOT_REGISTERED\r\n"));
    const char *bad[] = {
        "HEARTBEAT pc01 cpu=101 ram=1", "HEARTBEAT pc01 cpu= ram=1", "HEARTBEAT pc01 cpu=1a ram=1",
        "HEARTBEAT pc01 cpu=0100 ram=1", "HEARTBEAT pc01 mem=1 ram=1", "HEARTBEAT pc01 cpu=1",
        "HEARTBEAT pc01 cpu=1 ram=-1",
        /* Trường mem= sai: thiếu '/', không phải số, đã dùng > tổng, tổng = 0, quá 9 chữ số,
         * sai tiền tố, thừa ký tự, thừa tham số */
        "HEARTBEAT pc01 cpu=1 ram=1 mem=100", "HEARTBEAT pc01 cpu=1 ram=1 mem=a/2",
        "HEARTBEAT pc01 cpu=1 ram=1 mem=3/2", "HEARTBEAT pc01 cpu=1 ram=1 mem=0/0",
        "HEARTBEAT pc01 cpu=1 ram=1 mem=1/1234567890", "HEARTBEAT pc01 cpu=1 ram=1 ram=1/2",
        "HEARTBEAT pc01 cpu=1 ram=1 mem=1/2x", "HEARTBEAT pc01 cpu=1 ram=1 mem=/2",
        "HEARTBEAT pc01 cpu=1 ram=1 mem=1/2 x",
    };
    int all = 1;
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
        all = all && is(req(c, bad[i]), "201 BAD_SYNTAX\r\n");
    CHECK("HEARTBEAT sai dinh dang (7 truong hop) -> 201", all);

    /* Xác thực agent bằng khoá chung (agent.key) */
    agent_key_set("khoa-bi-mat-01");
    int k = new_client();
    CHECK("co khoa agent: HELLO khong gui khoa -> 301",
          is(req(k, "HELLO AGENT pck 10.0.0.7"), "301 WRONG_PASS\r\n") && clients[k].type == CLIENT_UNKNOWN);
    CHECK("co khoa agent: HELLO sai khoa -> 301",
          is(req(k, "HELLO AGENT pck 10.0.0.7 khoa-bi-mat-02"), "301 WRONG_PASS\r\n"));
    CHECK("co khoa agent: khoa qua ngan -> 301", is(req(k, "HELLO AGENT pck 10.0.0.7 ngan"),
          "301 WRONG_PASS\r\n"));
    CHECK("co khoa agent: HELLO thua tham so -> 201",
          is(req(k, "HELLO AGENT pck 10.0.0.7 khoa-bi-mat-01 x"), "201 BAD_SYNTAX\r\n"));
    CHECK("co khoa agent: dung khoa -> 100", is(req(k, "HELLO AGENT pck 10.0.0.7 khoa-bi-mat-01"),
          "100 OK\r\n") && clients[k].type == CLIENT_AGENT && agent_key_required());
    close_client(k);
    agent_key_set(NULL);
    int k2 = new_client();
    CHECK("tat khoa agent: HELLO co khoa bat ky van -> 100",
          is(req(k2, "HELLO AGENT pck 10.0.0.7 gi-cung-duoc"), "100 OK\r\n") && !agent_key_required());
    close_client(k2);

    /* Agent ngắt kết nối -> offline, hostname dùng lại được */
    close_client(c);
    CHECK("agent dong ket noi -> offline", !agent_get(agent_find("pc01"))->online);
    agent_set_offline(agent_find("pc01"), "lan 2");    /* Đã offline: không làm gì */
    CHECK("may offline: HELLO lai cung hostname -> 100", is(req(c2, "HELLO AGENT pc01 10.0.0.2"),
          "100 OK\r\n"));
    close_client(c2);
}

static void test_login_list(void)
{
    int c = new_client();
    CHECK("LIST truoc LOGIN -> 300", is(req(c, "LIST_AGENTS"), "300 NOT_LOGGED_IN\r\n"));
    CHECK("LOGOUT truoc LOGIN -> 300", is(req(c, "LOGOUT"), "300 NOT_LOGGED_IN\r\n"));
    CHECK("LOGIN thieu password -> 201", is(req(c, "LOGIN admin"), "201 BAD_SYNTAX\r\n"));
    CHECK("LOGIN username qua dai -> 201",
          is(req(c, "LOGIN u2345678901234567890123456789012 x"), "201 BAD_SYNTAX\r\n"));
    CHECK("LOGIN password qua dai -> 201",
          is(req(c, "LOGIN admin p2345678901234567890123456789012"), "201 BAD_SYNTAX\r\n"));
    CHECK("LOGIN sai password -> 301", is(req(c, "LOGIN admin sai"), "301 WRONG_PASS\r\n"));
    CHECK("LOGIN dung -> 110", is(req(c, "LOGIN admin 123456"), "110 LOGIN_OK admin\r\n"));
    CHECK("LOGIN lan 2 -> 302", is(req(c, "LOGIN gv01 matkhau"), "302 ALREADY_LOGGED_IN\r\n"));
    CHECK("LIST co tham so -> 201", is(req(c, "LIST_AGENTS x"), "201 BAD_SYNTAX\r\n"));
    CHECK("admin HELLO -> 302", is(req(c, "HELLO AGENT pcX 10.0.0.1"), "302 ALREADY_LOGGED_IN\r\n"));
    CHECK("admin gui OUT -> 303", is(req(c, "OUT 1 abc"), "303 NOT_REGISTERED\r\n"));
    CHECK("admin gui END -> 303", is(req(c, "END 1 100 OK"), "303 NOT_REGISTERED\r\n"));

    int ag = new_agent("pc02");                 /* Online, chưa có heartbeat */
    const char *r = req(c, "LIST_AGENTS");
    CHECK("LIST: dong dau 120 LIST <n>, dung n dong", strncmp(r, "120 LIST ", 9) == 0 &&
          count_lines(r) == atoi(r + 9) + 1);
    CHECK("LIST: may offline co cpu/ram '-'", strstr(r, "pc01 offline - - 10.0.0.2 ") != NULL);
    CHECK("LIST: may online chua co heartbeat cung '-'", strstr(r, "pc02 online - - 10.0.0.1 ") != NULL);
    req(ag, "HEARTBEAT pc02 cpu=5 ram=6");
    r = req(c, "LIST_AGENTS");
    CHECK("LIST: may online co so lieu, khong gui mem -> 2 cot cuoi '-'",
          strstr(r, "pc02 online 5 6 10.0.0.1 ") != NULL && strstr(r, " - -\r\n") != NULL);
    req(ag, "HEARTBEAT pc02 cpu=5 ram=69 mem=11264/16384");
    r = req(c, "LIST_AGENTS");
    CHECK("LIST: 2 cot cuoi la RAM da dung / tong (MB)",
          strstr(r, "pc02 online 5 69 10.0.0.1 ") != NULL && strstr(r, " 11264 16384\r\n") != NULL);
    CHECK("LIST: may offline -> 2 cot mem '-'", strstr(r, "pc01 offline - - 10.0.0.2 ") != NULL &&
          strstr(strstr(r, "pc01 offline"), " - -\r\n") != NULL);

    CHECK("LOGOUT co tham so -> 201", is(req(c, "LOGOUT x"), "201 BAD_SYNTAX\r\n"));
    CHECK("LOGOUT -> 100", is(req(c, "LOGOUT"), "100 OK\r\n"));
    CHECK("sau LOGOUT: LIST -> 300", is(req(c, "LIST_AGENTS"), "300 NOT_LOGGED_IN\r\n"));
    CHECK("dang nhap lai bang tai khoan khac -> 110", is(req(c, "LOGIN gv01 matkhau"),
          "110 LOGIN_OK gv01\r\n"));
    close_client(c);
    close_client(ag);
}

/* ==================== handler.c + jobs.c: lệnh điều khiển ==================== */

static void test_control_errors(void)
{
    int c = new_client();
    int ag = new_agent("pc03");
    CHECK("NOTIFY truoc LOGIN -> 300", is(req(c, "NOTIFY pc03 hi"), "300 NOT_LOGGED_IN\r\n"));
    req(c, "LOGIN admin 123456");

    const char *bad[] = {
        "NOTIFY pc03", "NOTIFY pc03 co\ttab", "PS", "PS pc03 x", "POWER pc03", "POWER pc03 off",
        "EXEC pc03", "PS pc/03", "NOTIFY  pc03 hi",
        "KILL pc03", "KILL pc03 1", "KILL pc03 0", "KILL pc03 12a", "KILL pc03 -5",
        "KILL pc03 1234567890", "KILL pc03 12 34",
    };
    int all = 1;
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
        all = all && is(req(c, bad[i]), "201 BAD_SYNTAX\r\n");
    CHECK("lenh dieu khien sai cu phap (16 truong hop, ca KILL) -> 201", all);

    /* Nội dung dài: vừa MAX_LINE khi gửi lên nhưng dòng JOB tạo ra sẽ quá dài */
    char line[MAX_LINE];
    memset(line, 0, sizeof(line));
    strcpy(line, "EXEC pc03 ");
    memset(line + strlen(line), 'x', MAX_LINE - 2 - strlen(line));
    CHECK("dong JOB tao ra qua MAX_LINE -> 201", is(req(c, line), "201 BAD_SYNTAX\r\n"));

    CHECK("may chua tung biet -> 305", is(req(c, "PS pc99"), "305 AGENT_NOT_FOUND\r\n"));
    CHECK("may offline -> 306", is(req(c, "PS pc01"), "306 AGENT_OFFLINE\r\n"));

    /* Có trong bảng, online, nhưng không có kết nối nào giữ máy đó */
    int idx = agent_register("ma", "10.0.0.9");
    CHECK("may online nhung khong co ket noi -> 306", is(req(c, "PS ma"), "306 AGENT_OFFLINE\r\n"));
    agent_set_offline(idx, "test");

    /* Agent vừa ngắt (gửi JOB lỗi) -> 306 ngay */
    close(peer[ag]);
    peer[ag] = -1;
    CHECK("gui JOB cho agent loi -> 306, khong treo job", is(req(c, "PS pc03"), "306 AGENT_OFFLINE\r\n")
          && job_of_admin(c) == NULL);
    clients[ag].active = 0;
    agent_set_offline(clients[ag].agent_idx, "test");
    close(clients[ag].conn.fd);
    close_client(c);
}

static void test_jobs(void)
{
    int ad = new_admin();
    int ag = new_agent("pc04");
    int other = new_agent("pc05");

    /* NOTIFY: nội dung có dấu cách và UTF-8 được giữ nguyên */
    CHECK("NOTIFY: admin chua nhan phan hoi", is(req(ad, "NOTIFY pc04 Xin chào  2 cách"), ""));
    Job *job = job_of_admin(ad);
    char expect[128];
    snprintf(expect, sizeof(expect), "JOB %d NOTIFY Xin chào  2 cách\r\n", job ? job->id : -1);
    CHECK("NOTIFY: agent nhan JOB voi noi dung nguyen ven", job && is(got(ag), expect));
    int id = job ? job->id : 0;

    CHECK("dang cho job: lenh khac -> 308", is(req(ad, "LIST_AGENTS"), "308 BUSY\r\n"));
    CHECK("dang cho job: lenh la van -> 200", is(req(ad, "xyz"), "200 UNKNOWN_CMD\r\n"));

    char line[128];
    CHECK("OUT thieu id -> 201", is(req(ag, "OUT"), "201 BAD_SYNTAX\r\n"));
    CHECK("OUT id = 0 -> 201", is(req(ag, "OUT 0 x"), "201 BAD_SYNTAX\r\n"));
    CHECK("OUT id qua 9 chu so -> 201", is(req(ag, "OUT 1234567890 x"), "201 BAD_SYNTAX\r\n"));
    CHECK("OUT id khong phai so -> 201", is(req(ag, "OUT 1a x"), "201 BAD_SYNTAX\r\n"));
    CHECK("OUT job khong ton tai -> bo qua", is(req(ag, "OUT 999999 x"), ""));
    snprintf(line, sizeof(line), "OUT %d cua may khac", id);
    CHECK("OUT tu agent khac -> bo qua", is(req(other, line), ""));
    snprintf(line, sizeof(line), "OUT %d dong 1  co  dau cach", id);
    req(ag, line);
    snprintf(line, sizeof(line), "OUT %d", id);
    CHECK("OUT dong trong -> khong phan hoi", is(req(ag, line), ""));

    CHECK("END sai so tham so -> 201", is(req(ag, "END 1 100"), "201 BAD_SYNTAX\r\n"));
    snprintf(line, sizeof(line), "END %d 10 OK", id);
    CHECK("END ma 2 chu so -> 201", is(req(ag, line), "201 BAD_SYNTAX\r\n"));
    snprintf(line, sizeof(line), "END %d 1x0 OK", id);
    CHECK("END ma co chu -> 201", is(req(ag, line), "201 BAD_SYNTAX\r\n"));
    CHECK("END job khong ton tai -> bo qua", is(req(ag, "END 999999 100 OK"), ""));
    snprintf(line, sizeof(line), "END %d 100 OK", id);
    CHECK("END tu agent khac -> bo qua", is(req(other, line), "") && job_find(id) != NULL);
    CHECK("END dung -> agent khong nhan phan hoi", is(req(ag, line), ""));
    CHECK("admin nhan 130 RESULT 2 + 2 dong", is(got(ad), "130 RESULT 2\r\ndong 1  co  dau cach\r\n\r\n"));
    CHECK("job da xoa sau END", job_find(id) == NULL && job_of_admin(ad) == NULL);

    /* PS, POWER, EXEC tạo đúng dòng JOB; END mã lỗi -> admin nhận đúng mã */
    req(ad, "PS pc04");
    id = job_of_admin(ad)->id;
    snprintf(expect, sizeof(expect), "JOB %d PS\r\n", id);
    CHECK("PS: dong JOB khong co tham so", is(got(ag), expect));
    snprintf(line, sizeof(line), "END %d 500 SERVER_ERR", id);
    req(ag, line);
    CHECK("END ma loi -> admin nhan '500 SERVER_ERR', bo output", is(got(ad), "500 SERVER_ERR\r\n"));

    req(ad, "POWER pc04 shutdown");
    id = job_of_admin(ad)->id;
    snprintf(expect, sizeof(expect), "JOB %d POWER shutdown\r\n", id);
    CHECK("POWER: dong JOB", is(got(ag), expect));
    snprintf(line, sizeof(line), "END %d 100 OK", id);
    req(ag, line);
    CHECK("POWER: 130 RESULT 0", is(got(ad), "130 RESULT 0\r\n"));

    req(ad, "KILL pc04 4321");
    id = job_of_admin(ad)->id;
    snprintf(expect, sizeof(expect), "JOB %d KILL 4321\r\n", id);
    CHECK("KILL: dong JOB co pid", is(got(ag), expect));
    snprintf(line, sizeof(line), "END %d 309 NO_SUCH_PROCESS", id);
    req(ag, line);
    CHECK("KILL: agent tra 309 -> admin nhan 309", is(got(ad), "309 NO_SUCH_PROCESS\r\n"));

    req(ad, "EXEC pc04 ls -la /tmp");
    id = job_of_admin(ad)->id;
    for (int i = 0; i < MAX_JOB_LINES + 50; i++) {
        snprintf(line, sizeof(line), "OUT %d dong %d", id, i);
        req(ag, line);
    }
    snprintf(line, sizeof(line), "END %d 100 OK", id);
    req(ag, line);
    const char *r = got(ad);
    char head[32];
    snprintf(head, sizeof(head), "130 RESULT %d\r\n", MAX_JOB_LINES + 1);
    CHECK("output qua MAX_JOB_LINES: giu 200 dong + 1 dong bao cat",
          strncmp(r, head, strlen(head)) == 0 && count_lines(r) == MAX_JOB_LINES + 2 &&
          strstr(r, "dong 199\r\n... (output bi cat") != NULL && strstr(r, "dong 200") == NULL);

    /* Agent ngắt giữa job -> 306 */
    req(ad, "PS pc04");
    got(ag);
    close_client(ag);
    CHECK("agent ngat giua job -> admin nhan 306", is(got(ad), "306 AGENT_OFFLINE\r\n"));

    /* Admin thoát giữa job -> huỷ, END đến sau bị bỏ qua */
    req(ad, "PS pc05");
    id = job_of_admin(ad)->id;
    got(other);                                     /* Bỏ dòng JOB agent nhận */
    CHECK("dang cho job: QUIT van duoc -> 101", is(req(ad, "QUIT"), "101 BYE\r\n"));
    close_client(ad);
    CHECK("admin thoat -> job bi huy", job_find(id) == NULL);
    snprintf(line, sizeof(line), "END %d 100 OK", id);
    CHECK("END cho job da huy -> bo qua", is(req(other, line), ""));

    /* Timeout */
    int ad2 = new_admin();
    req(ad2, "PS pc05");
    job = job_of_admin(ad2);
    jobs_check_timeouts(job->deadline);             /* Chưa quá hạn */
    CHECK("chua qua JOB_TIMEOUT -> job van cho", job_of_admin(ad2) != NULL && is(got(ad2), ""));
    jobs_check_timeouts(job->deadline + 1);
    CHECK("qua JOB_TIMEOUT -> 502", is(got(ad2), "502 AGENT_TIMEOUT\r\n") && job_of_admin(ad2) == NULL);

    /* Kết quả tới lúc admin đã đóng (ô không còn active) -> chỉ ghi log, không gửi */
    req(ad2, "PS pc05");
    job = job_of_admin(ad2);
    clients[ad2].active = 0;
    job_finish(job, RES_OK, "OK");
    CHECK("job_finish khi admin da dong -> khong gui gi", is(got(ad2), ""));
    clients[ad2].active = 1;
    close_client(ad2);
    close_client(other);
}

static void test_jobs_full(void)
{
    /* Bảng job đầy -> job_create trả NULL */
    Job *made[MAX_JOBS];
    int n = 0;
    while (n < MAX_JOBS && (made[n] = job_create(n, 0, "PS", "x")) != NULL)
        n++;
    CHECK("job_create: toi da MAX_JOBS job", n == MAX_JOBS && job_create(0, 0, "PS", "x") == NULL);
    for (int i = 0; i < n; i++)
        job_cancel(made[i]);
    CHECK("job_cancel giai phong o", job_create(0, 0, "PS", "x") != NULL);
    jobs_on_admin_closed(0);

    /* 2 job của cùng agent cùng kết thúc khi agent ngắt */
    Job *a = job_create(1, 7, "PS", "x");
    Job *b = job_create(2, 7, "PS", "x");
    int ida = a->id, idb = b->id;
    jobs_on_agent_closed(7);
    CHECK("jobs_on_agent_closed ket thuc moi job cua agent", !job_find(ida) && !job_find(idb));
}

/* ==================== agents.c ==================== */

static void test_agents_table(void)
{
    /* Lấp đầy bảng (các máy offline), máy cũ nhất bị thay khi thêm máy mới */
    char host[32];
    for (int i = 0; i < MAX_AGENTS; i++) {
        snprintf(host, sizeof(host), "fill%d", i);
        if (agent_find(host) < 0) {
            int idx = agent_register(host, "10.0.1.1");
            if (idx >= 0) {
                agent_get(idx)->last_heartbeat = 1000 + i;  /* fill0 cũ nhất */
                agent_set_offline(idx, "test");
            }
        }
    }
    int oldest = -1;
    for (int i = 0; i < MAX_AGENTS; i++)
        if (oldest < 0 || agent_get(i)->last_heartbeat < agent_get(oldest)->last_heartbeat)
            oldest = i;
    char old_name[MAX_HOSTNAME];
    snprintf(old_name, sizeof(old_name), "%s", agent_get(oldest)->hostname);
    int idx = agent_register("moi", "10.0.2.2");
    CHECK("bang may day -> thay may offline lau nhat", idx == oldest &&
          agent_find(old_name) < 0 && agent_get(idx)->online);

    /* Gửi danh sách vào socket đã đóng: không crash */
    int sv[2];
    socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    close(sv[1]);
    agent_send_list(sv[0]);
    CHECK("agent_send_list vao socket da dong: khong crash", 1);
    close(sv[0]);

}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    quiet_stdout();

    test_accounts();
    test_basic();
    test_hello_heartbeat();
    test_login_list();
    test_control_errors();
    test_jobs();
    test_jobs_full();
    test_agents_table();

    return test_summary("test_server");
}
