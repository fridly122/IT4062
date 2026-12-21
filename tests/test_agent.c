/*
 * tests/test_agent.c - Unit test cho agent: jobs.c (thực hiện JOB) và sysinfo.c (CPU/RAM)
 *
 * - #include thẳng file .c để test được cả các hàm static (run_command, trim_utf8_tail...).
 * - EXEC_TIMEOUT được đổi thành 1 giây để test "lệnh chạy quá lâu" không phải chờ 5 giây,
 *   KILL_WAIT_MS thành 0,5 giây.
 * - POWER thật và PS lỗi được test bằng chương trình GIẢ (shutdown, ps, head) trong 1 thư
 *   mục tạm, đặt PATH chỉ gồm thư mục đó -> không bao giờ chạy lệnh shutdown thật.
 *
 * Chạy: make test
 */

#include "protocol.h"
#undef EXEC_TIMEOUT
#define EXEC_TIMEOUT 1
#undef KILL_WAIT_MS
#define KILL_WAIT_MS 500

#include "../agent/jobs.c"
#include "../agent/sysinfo.c"

#include <sys/stat.h>

#include "test_util.h"

static char out[64 * 1024];
static char fake_ok[64], fake_fail[64];     /* Thư mục chứa chương trình giả */

/* Chạy handle_job, trả những gì agent gửi cho server */
static const char *job(const char *line, const AgentOptions *opt, int *ret)
{
    int sv[2];
    socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    int r = handle_job(sv[0], line, opt);
    if (ret)
        *ret = r;
    close(sv[0]);
    read_avail(sv[1], out, sizeof(out), 100);
    close(sv[1]);
    return out;
}

/* Chạy handle_transfer (dòng DATA/EOF), trả những gì agent gửi cho server */
static const char *xf(const char *line)
{
    int sv[2];
    socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    handle_transfer(sv[0], line);
    close(sv[0]);
    read_avail(sv[1], out, sizeof(out), 100);
    close(sv[1]);
    return out;
}

static int is(const char *s, const char *expect)
{
    if (strcmp(s, expect) != 0) {
        fprintf(stderr, "       nhan: \"%s\"\n       mong doi: \"%s\"\n", s, expect);
        return 0;
    }
    return 1;
}

static void write_file(const char *path, const char *content, int exec)
{
    FILE *f = fopen(path, "w");
    fputs(content, f);
    fclose(f);
    if (exec)
        chmod(path, 0755);
}

/* Tạo 2 thư mục chương trình giả: fake_ok (mọi lệnh thành công, không in gì)
 * và fake_fail (mọi lệnh trả mã lỗi 1) */
static void make_fakes(void)
{
    char path[128];
    snprintf(fake_ok, sizeof(fake_ok), "/tmp/it4062_ok_%d", (int)getpid());
    snprintf(fake_fail, sizeof(fake_fail), "/tmp/it4062_fail_%d", (int)getpid());
    mkdir(fake_ok, 0755);
    mkdir(fake_fail, 0755);
    const char *names[] = { "shutdown", "ps", "head" };
    for (int i = 0; i < 3; i++) {
        snprintf(path, sizeof(path), "%s/%s", fake_ok, names[i]);
        write_file(path, "#!/bin/sh\nexit 0\n", 1);
        snprintf(path, sizeof(path), "%s/%s", fake_fail, names[i]);
        write_file(path, "#!/bin/sh\nexit 1\n", 1);
    }
}

static void remove_fakes(void)
{
    char cmd[256];
    snprintf(cmd, sizeof(cmd), "rm -rf %s %s", fake_ok, fake_fail);
    if (system(cmd) != 0)
        perror("rm");
}

/* ==================== sysinfo.c ==================== */

static void test_sysinfo(void)
{
    const char *p = "/tmp/it4062_stat.txt";
    CpuSample prev = { 0, 0 };

    write_file(p, "cpu  100 0 100 700 100 0 0 0 0 0\ncpu0 1 2 3 4\n", 0);
    CHECK("cpu: lan dau = trung binh tu luc bat may (20%)", sysinfo_cpu_percent(p, &prev) == 20);
    write_file(p, "cpu  400 0 400 1000 200 0 0 0 0 0\n", 0);
    /* Δtổng = 2000-1000 = 1000, Δrảnh = 1200-800 = 400 -> 60% */
    CHECK("cpu: lan sau tinh theo hieu so (60%)", sysinfo_cpu_percent(p, &prev) == 60);
    CHECK("cpu: khong doi (Δtong = 0) -> 0", sysinfo_cpu_percent(p, &prev) == 0);
    write_file(p, "cpu  1 2 3 4 5 6 7\n", 0);         /* Kernel cũ: không có cột steal */
    prev.total = prev.idle = 0;
    CHECK("cpu: 7 cot (khong co steal) van doc duoc", sysinfo_cpu_percent(p, &prev) >= 0);
    write_file(p, "intr 1 2 3\n", 0);
    CHECK("cpu: sai dinh dang -> -1", sysinfo_cpu_percent(p, &prev) == -1);
    CHECK("cpu: khong co file (macOS) -> -1", sysinfo_cpu_percent("/khong/co/stat", &prev) == -1);

    write_file(p, "MemTotal:       1000 kB\nMemFree:  100 kB\nMemAvailable:    250 kB\n", 0);
    CHECK("ram: (MemTotal - MemAvailable) / MemTotal = 75%", sysinfo_ram_percent(p) == 75);
    write_file(p, "MemTotal:       1000 kB\nMemFree:  100 kB\n", 0);
    CHECK("ram: thieu MemAvailable -> -1", sysinfo_ram_percent(p) == -1);
    CHECK("ram: khong co file -> -1", sysinfo_ram_percent("/khong/co/meminfo") == -1);
    /* 16 GB, còn dùng được 4 GB -> đã dùng 12 GB = 12288 MB */
    write_file(p, "MemTotal:       16777216 kB\nMemAvailable:    4194304 kB\n", 0);
    MemInfo mf = { 0, 0 };
    CHECK("mem: /proc/meminfo -> 75%, 12288 / 16384 MB",
          sysinfo_mem_file(p, &mf) == 75 && mf.used_mb == 12288 && mf.total_mb == 16384);

    /* Phần tính toán dùng chung cho Linux và macOS */
    CpuSample t = { 0, 0 };
    CHECK("cpu_from_ticks: lan dau 1000 tick, 250 ranh -> 75%", cpu_from_ticks(1000, 250, &t) == 75);
    CHECK("cpu_from_ticks: them 200 tick, 150 ranh -> 25%", cpu_from_ticks(1200, 400, &t) == 25);
    MemInfo mb = { 0, 0 }, mz = { 7, 7 };
    CHECK("mem_from_bytes: 6 GB / 8 GB -> 6144 / 8192 MB; used am -> 0; vuot -> = total; total 0 -> khong ghi",
          mem_from_bytes(6LL << 30, 8LL << 30, &mb) == 75 && mb.used_mb == 6144 && mb.total_mb == 8192 &&
          mem_from_bytes(-5, 8LL << 30, &mb) == 0 && mb.used_mb == 0 &&
          mem_from_bytes(9LL << 30, 8LL << 30, &mb) == 100 && mb.used_mb == 8192 &&
          mem_from_bytes(1, 0, &mz) == -1 && mz.used_mb == 7 && mem_from_bytes(1, 2, NULL) == 50);
    CHECK("ram_from_bytes: 6 GB / 8 GB -> 75%, total 0 -> -1, vuot -> 100",
          ram_from_bytes(6LL << 30, 8LL << 30) == 75 && ram_from_bytes(1, 0) == -1 &&
          ram_from_bytes(9, 8) == 100);

    /* Đọc số thật của máy đang chạy test (Linux: /proc, macOS: API Mach) */
    CpuSample real = { 0, 0 };
    int c1 = sysinfo_cpu(&real);
    usleep(200 * 1000);
    int c2 = sysinfo_cpu(&real);
    int r = sysinfo_ram();
    CHECK("sysinfo_cpu: so that cua may, 0..100 (2 lan doc)", c1 >= 0 && c1 <= 100 && c2 >= 0 && c2 <= 100);
    CHECK("sysinfo_ram: so that cua may, 1..100", r >= 1 && r <= 100);
    MemInfo real_mem = { 0, 0 };
    int rp = sysinfo_mem(&real_mem);
    CHECK("sysinfo_mem: tong RAM that > 0, da dung <= tong, khop %",
          rp >= 1 && real_mem.total_mb > 0 && real_mem.used_mb <= real_mem.total_mb &&
          abs((int)(real_mem.used_mb * 100 / real_mem.total_mb) - rp) <= 2);
    unlink(p);

    CHECK("clamp_percent: am -> 0, qua 100 -> 100", clamp_percent(-5) == 0 &&
          clamp_percent(150) == 100 && clamp_percent(42) == 42);
}

/* ==================== jobs.c ==================== */

static void test_parse(void)
{
    AgentOptions opt = { 0, 0, 0, NULL };
    int all = is(job("JOB", &opt, NULL), "") && is(job("JOB abc PS", &opt, NULL), "") &&
              is(job("JOB 1234567890 PS", &opt, NULL), "") && is(job("JOB 5", &opt, NULL), "") &&
              is(job("JOB 5x PS", &opt, NULL), "");
    CHECK("JOB sai dinh dang (khong doc duoc id) -> bo qua, khong gui gi", all);
    CHECK("loai job la -> END 201", is(job("JOB 1 FOO", &opt, NULL), "END 1 201 BAD_SYNTAX\r\n"));
    CHECK("loai job qua dai -> END 201",
          is(job("JOB 1 ABCDEFGHIJKLMNOPQRSTUVWXYZ", &opt, NULL), "END 1 201 BAD_SYNTAX\r\n"));
}

static void test_notify(void)
{
    AgentOptions opt = { 0, 0, 0, NULL };
    CHECK("NOTIFY -> OUT xac nhan + END 100",
          is(job("JOB 3 NOTIFY Het gio thuc hanh", &opt, NULL),
             "OUT 3 da hien thong bao\r\nEND 3 100 OK\r\n"));
    CHECK("NOTIFY khong noi dung -> 201", is(job("JOB 3 NOTIFY", &opt, NULL),
          "END 3 201 BAD_SYNTAX\r\n"));

    /* Có popup: PATH trống -> không tìm thấy osascript/notify-send, bỏ qua lặng lẽ */
    char *old = strdup(getenv("PATH"));
    setenv("PATH", fake_ok, 1);
    opt.popup = 1;
    CHECK("NOTIFY popup (khong co chuong trinh popup) van tra OK",
          is(job("JOB 4 NOTIFY co \"ngoac kep\" va \\ gach", &opt, NULL),
             "OUT 4 da hien thong bao\r\nEND 4 100 OK\r\n"));
    setenv("PATH", old, 1);
    free(old);
}

static void test_ps(void)
{
    AgentOptions opt = { 0, 0, 0, NULL };
    const char *r = job("JOB 5 PS", &opt, NULL);
    int lines = count_lines(r);
    CHECK("PS: dong dau la tieu de PID, ket thuc END 100",
          strncmp(r, "OUT 5 ", 6) == 0 && strstr(r, "PID") != NULL &&
          strstr(r, "END 5 100 OK\r\n") != NULL);
    CHECK("PS: toi da 50 tien trinh + tieu de", lines >= 3 && lines <= PS_MAX_LINES + 1);
    CHECK("PS co tham so -> 201", is(job("JOB 5 PS x", &opt, NULL), "END 5 201 BAD_SYNTAX\r\n"));

    char *old = strdup(getenv("PATH"));
    setenv("PATH", fake_ok, 1);                     /* ps/head giả: không in gì */
    CHECK("PS khong co output -> END 500", is(job("JOB 6 PS", &opt, NULL),
          "END 6 500 SERVER_ERR\r\n"));
    setenv("PATH", old, 1);
    free(old);
}

static void test_power(void)
{
    AgentOptions opt = { 0, 0, 0, NULL };
    CHECK("POWER mac dinh: chi gia lap", is(job("JOB 7 POWER reboot", &opt, NULL),
          "OUT 7 SIMULATED reboot\r\nEND 7 100 OK\r\n"));
    CHECK("POWER tham so sai -> 201", is(job("JOB 8 POWER off", &opt, NULL),
          "END 8 201 BAD_SYNTAX\r\n"));

    /* --allow-power với shutdown GIẢ */
    char *old = strdup(getenv("PATH"));
    opt.allow_power = 1;
    setenv("PATH", fake_ok, 1);
    CHECK("--allow-power: shutdown thanh cong -> 'dang shutdown may'",
          is(job("JOB 9 POWER shutdown", &opt, NULL), "OUT 9 dang shutdown may\r\nEND 9 100 OK\r\n"));
    CHECK("--allow-power: reboot", is(job("JOB 9 POWER reboot", &opt, NULL),
          "OUT 9 dang reboot may\r\nEND 9 100 OK\r\n"));
    setenv("PATH", fake_fail, 1);
    CHECK("--allow-power: shutdown loi (vd khong du quyen) -> 500",
          is(job("JOB 9 POWER shutdown", &opt, NULL), "END 9 500 SERVER_ERR\r\n"));
    setenv("PATH", old, 1);
    free(old);
}

static void test_exec(void)
{
    AgentOptions opt = { 0, 0, 0, NULL };
    CHECK("EXEC mac dinh -> 307", is(job("JOB 10 EXEC ls", &opt, NULL), "END 10 307 FORBIDDEN\r\n"));
    opt.allow_exec = 1;
    CHECK("EXEC khong co lenh -> 201", is(job("JOB 11 EXEC", &opt, NULL), "END 11 201 BAD_SYNTAX\r\n"));
    CHECK("EXEC: stdout + stderr + exit code", is(job("JOB 12 EXEC echo hi; echo loi >&2; exit 3",
          &opt, NULL), "OUT 12 hi\r\nOUT 12 loi\r\nOUT 12 [exit code 3]\r\nEND 12 100 OK\r\n"));
    CHECK("EXEC: dong trong, tab -> dau cach, dong cuoi khong co \\n",
          is(job("JOB 13 EXEC printf 'a\\tb\\n\\nc'", &opt, NULL),
             "OUT 13 a b\r\nOUT 13\r\nOUT 13 c\r\nOUT 13 [exit code 0]\r\nEND 13 100 OK\r\n"));
    CHECK("EXEC: lenh bi kill boi tin hieu -> exit code 128 + so hieu",
          strstr(job("JOB 14 EXEC kill -9 $$", &opt, NULL), "OUT 14 [exit code 137]\r\n") != NULL);
    CHECK("EXEC: lenh khong ton tai -> exit code 127",
          strstr(job("JOB 15 EXEC khong_co_lenh_nay_123", &opt, NULL), "[exit code 127]") != NULL);

    const char *r = job("JOB 16 EXEC seq 1 500", &opt, NULL);
    CHECK("EXEC: output dai -> tong 200 dong (198 + bao cat + exit code)",
          count_lines(r) == MAX_JOB_LINES + 1 && strstr(r, "OUT 16 198\r\n") != NULL &&
          strstr(r, "OUT 16 199\r\n") == NULL &&
          strstr(r, "OUT 16 ... (output bi cat)\r\nOUT 16 [exit code 0]\r\nEND 16 100 OK\r\n") != NULL);

    /* Dòng 3000 byte toàn chữ "ệ" (3 byte UTF-8): bị cắt cho vừa MAX_LINE, không cắt giữa ký tự */
    /* printf lặp định dạng cho mỗi tham số: in "ệ" 1000 lần (nhanh, vừa EXEC_TIMEOUT = 1s) */
    r = job("JOB 17 EXEC printf 'ệ%.0s' $(seq 1 1000)", &opt, NULL);
    const char *end = strstr(r, "\r\n");
    int len = end ? (int)(end - r) : 0;
    int text_len = len - (int)strlen("OUT 17 ");
    CHECK("EXEC: dong qua dai bi cat <= MAX_LINE, khong cat giua ky tu UTF-8",
          len + 2 <= MAX_LINE && len > MAX_LINE - 10 && text_len % 3 == 0);

    r = job("JOB 18 EXEC sleep 5", &opt, NULL);
    CHECK("EXEC: chay qua EXEC_TIMEOUT -> [killed after ...]",
          is(r, "OUT 18 [killed after 1s]\r\nEND 18 100 OK\r\n"));
}

/* Tạo tiến trình con chỉ nằm chờ; ignore_term = 1 thì bỏ qua SIGTERM */
static pid_t spawn_sleeper(int ignore_term)
{
    pid_t pid = fork();
    if (pid == 0) {
        signal(SIGTERM, ignore_term ? SIG_IGN : SIG_DFL);
        for (;;)
            pause();
    }
    usleep(100000);                     /* Chờ con kịp đặt signal handler */
    return pid;
}

static void test_kill(void)
{
    AgentOptions opt = { 0, 0, 0, NULL };
    char line[64], expect[160];

    /* Tiến trình thoát khi nhận SIGTERM. Nó là con của test nên thành zombie tới khi
     * waitpid: agent phải coi zombie là đã kết thúc. */
    pid_t p = spawn_sleeper(0);
    snprintf(line, sizeof(line), "JOB 30 KILL %d", (int)p);
    const char *r = job(line, &opt, NULL);
    snprintf(expect, sizeof(expect), "OUT 30 da ket thuc pid %d (", (int)p);
    CHECK("KILL: SIGTERM -> tien trinh thoat, bao ten tien trinh",
          strncmp(r, expect, strlen(expect)) == 0 && strstr(r, ") bang SIGTERM\r\nEND 30 100 OK\r\n"));
    int st = 0;
    waitpid(p, &st, 0);
    CHECK("KILL: tien trinh that su bi SIGTERM", WIFSIGNALED(st) && WTERMSIG(st) == SIGTERM);

    /* Tiến trình bỏ qua SIGTERM -> SIGKILL sau KILL_WAIT_MS */
    p = spawn_sleeper(1);
    snprintf(line, sizeof(line), "JOB 31 KILL %d", (int)p);
    r = job(line, &opt, NULL);
    waitpid(p, &st, 0);
    CHECK("KILL: bo qua SIGTERM -> SIGKILL",
          strstr(r, "khong thoat sau 500 ms -> da gui SIGKILL\r\nEND 31 100 OK\r\n") != NULL &&
          WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL);

    /* pid không tồn tại: con đã thoát và được thu dọn */
    p = fork();
    if (p == 0)
        _exit(0);
    waitpid(p, NULL, 0);
    snprintf(line, sizeof(line), "JOB 32 KILL %d", (int)p);
    snprintf(expect, sizeof(expect), "END 32 309 NO_SUCH_PROCESS\r\n");
    CHECK("KILL: pid khong ton tai -> 309", is(job(line, &opt, NULL), expect));

    snprintf(line, sizeof(line), "JOB 33 KILL %d", (int)getpid());
    CHECK("KILL: chinh agent -> 307", is(job(line, &opt, NULL), "END 33 307 FORBIDDEN\r\n"));
    CHECK("KILL: pid 1 -> 201", is(job("JOB 34 KILL 1", &opt, NULL), "END 34 201 BAD_SYNTAX\r\n"));
    CHECK("KILL: pid khong phai so -> 201", is(job("JOB 35 KILL 12a", &opt, NULL),
          "END 35 201 BAD_SYNTAX\r\n"));
    CHECK("KILL: thieu pid -> 201", is(job("JOB 36 KILL", &opt, NULL), "END 36 201 BAD_SYNTAX\r\n"));
    CHECK("KILL: pid qua 9 chu so -> 201", is(job("JOB 37 KILL 1234567890", &opt, NULL),
          "END 37 201 BAD_SYNTAX\r\n"));
}

static int file_is(const char *path, const char *content)
{
    char buf[256] = "";
    FILE *f = fopen(path, "rb");
    if (f == NULL)
        return 0;
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    return n == strlen(content) && memcmp(buf, content, n) == 0;
}

static void test_put(void)
{
    char dir[] = "/tmp/it4062_recv_XXXXXX";
    mkdtemp(dir);
    char sub[128], path[256], part[256];
    snprintf(sub, sizeof(sub), "%s/nhan", dir);         /* Chưa có: agent tự tạo */
    AgentOptions opt = { 0, 0, 0, sub };

    /* Thành công: "foobar", crc32 9ef61f95 */
    CHECK("PUT: chua gui END, cho DATA", is(job("JOB 40 PUT bai.txt 6", &opt, NULL), ""));
    snprintf(part, sizeof(part), "%s/.bai.txt.part", sub);
    snprintf(path, sizeof(path), "%s/bai.txt", sub);
    CHECK("PUT: tu tao thu muc nhan + file tam .part", access(part, F_OK) == 0);
    CHECK("DATA: khong gui gi", is(xf("DATA 40 Zm9v"), ""));
    CHECK("DATA job id khac -> bo qua", is(xf("DATA 41 Zm9v"), ""));
    xf("DATA 40 YmFy");
    char expect[512];
    snprintf(expect, sizeof(expect), "OUT 40 da luu %s (6 bytes, crc32 9ef61f95)\r\nEND 40 100 OK\r\n", path);
    CHECK("EOF dung crc (chu hoa cung duoc) -> luu file, OUT + END 100", is(xf("EOF 40 9EF61F95"), expect));
    CHECK("file nhan dung noi dung, xoa file tam", file_is(path, "foobar") && access(part, F_OK) != 0);
    CHECK("sau khi xong: DATA/EOF cu bi bo qua", is(xf("DATA 40 Zm9v"), "") && is(xf("EOF 40 00000000"), ""));

    /* File 0 byte */
    job("JOB 42 PUT rong.txt 0", &opt, NULL);
    CHECK("file 0 byte -> crc 00000000", strstr(xf("EOF 42 00000000"), "END 42 100 OK") != NULL);

    /* CRC sai / thiếu byte -> 201, xoá file tạm, không tạo file */
    job("JOB 43 PUT sai.txt 6", &opt, NULL);
    xf("DATA 43 Zm9vYmFy");
    snprintf(path, sizeof(path), "%s/sai.txt", sub);
    CHECK("EOF sai crc -> END 201, khong luu file", is(xf("EOF 43 12345678"), "END 43 201 BAD_SYNTAX\r\n") &&
          access(path, F_OK) != 0);
    job("JOB 44 PUT thieu.txt 6", &opt, NULL);
    xf("DATA 44 Zm9v");
    CHECK("EOF khi chua du byte -> END 201", is(xf("EOF 44 9ef61f95"), "END 44 201 BAD_SYNTAX\r\n"));
    job("JOB 45 PUT a.txt 2", &opt, NULL);
    CHECK("DATA vuot kich thuoc -> END 201", is(xf("DATA 45 Zm9v"), "END 45 201 BAD_SYNTAX\r\n"));
    job("JOB 46 PUT a.txt 2", &opt, NULL);
    CHECK("DATA Base64 sai -> END 201", is(xf("DATA 46 Zm9"), "END 46 201 BAD_SYNTAX\r\n"));

    /* PUT mới khi đang nhận dở -> bỏ file cũ */
    job("JOB 47 PUT cu.txt 6", &opt, NULL);
    job("JOB 48 PUT moi.txt 3", &opt, NULL);
    snprintf(part, sizeof(part), "%s/.cu.txt.part", sub);
    CHECK("PUT moi -> xoa file tam cua PUT cu, DATA cu bi bo qua",
          access(part, F_OK) != 0 && is(xf("DATA 47 Zm9v"), ""));

    /* Quá JOB_TIMEOUT không có dữ liệu -> bỏ */
    xfer.last_ms -= (JOB_TIMEOUT + 1) * 1000LL;
    transfer_check_timeout();
    snprintf(part, sizeof(part), "%s/.moi.txt.part", sub);
    CHECK("qua JOB_TIMEOUT khong co du lieu -> huy, xoa file tam", !xfer.active && access(part, F_OK) != 0);
    transfer_check_timeout();                           /* Không có gì đang nhận: không làm gì */

    /* Tham số sai, không tạo được thư mục / file */
    CHECK("PUT ten co '/' -> 201", is(job("JOB 50 PUT ../x 1", &opt, NULL), "END 50 201 BAD_SYNTAX\r\n"));
    CHECK("PUT thieu kich thuoc -> 201", is(job("JOB 51 PUT a.txt", &opt, NULL), "END 51 201 BAD_SYNTAX\r\n"));
    CHECK("PUT qua 10 MB -> 201", is(job("JOB 52 PUT a.txt 10485761", &opt, NULL), "END 52 201 BAD_SYNTAX\r\n"));
    CHECK("PUT thua tham so -> 201", is(job("JOB 53 PUT a.txt 1 x", &opt, NULL), "END 53 201 BAD_SYNTAX\r\n"));
    snprintf(path, sizeof(path), "%s/file", dir);
    write_file(path, "x", 0);
    snprintf(sub, sizeof(sub), "%s/file/con", dir);     /* Cha là file thường -> mkdir lỗi */
    opt.recv_dir = sub;
    CHECK("khong tao duoc thu muc nhan -> 500", is(job("JOB 54 PUT a.txt 1", &opt, NULL), "END 54 500 SERVER_ERR\r\n"));
    snprintf(sub, sizeof(sub), "%s/nhan/bai.txt", dir); /* Thư mục nhận là 1 file -> fopen lỗi */
    opt.recv_dir = path;
    CHECK("khong mo duoc file tam -> 500", is(job("JOB 55 PUT a.txt 1", &opt, NULL), "END 55 500 SERVER_ERR\r\n"));
    CHECK("dong DATA thieu truong -> bo qua", is(xf("DATA 55"), "") && is(xf("rac"), ""));

    char cmd[300];
    snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
    if (system(cmd) != 0)
        perror("rm");
}

static void test_run_command(void)
{
    JobCtx ctx = { -1, 1, 0, 0, 0, 0 };     /* max_lines = 0: không gửi gì */
    time_t t = time(NULL);
    CHECK("run_command: dong output roi chay tiep -> van bi kill dung han",
          run_command("exec >/dev/null 2>&1; sleep 5", 1, &ctx) == RUN_KILLED &&
          time(NULL) - t <= 3);
    CHECK("run_command: max_lines = 0 -> danh dau truncated",
          run_command("echo x", 1, &ctx) == 0 && ctx.truncated && ctx.sent == 0);

    char s[] = "ab\xe1\xbb";           /* "ab" + 2 byte đầu của "ệ" */
    trim_utf8_tail(s, 4);
    char s2[] = "\xe1\xbb\x87";        /* "ệ" đủ 3 byte: giữ nguyên */
    trim_utf8_tail(s2, 3);
    char s3[] = "\x87\x87";            /* Chỉ có byte tiếp theo: giữ nguyên */
    trim_utf8_tail(s3, 2);
    char s4[] = "a\xf0\x9f\x98";       /* Emoji 4 byte thiếu 1 */
    trim_utf8_tail(s4, 4);
    CHECK("trim_utf8_tail: bo ky tu bi cat do, giu ky tu du",
          strcmp(s, "ab") == 0 && strcmp(s2, "\xe1\xbb\x87") == 0 && strlen(s3) == 2 &&
          strcmp(s4, "a") == 0);
}

static void test_send_error(void)
{
    /* Server đã đóng kết nối: gửi OUT/END lỗi -> handle_job trả -1 */
    AgentOptions opt = { 1, 0, 0, NULL };
    int sv[2];
    socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    close(sv[1]);
    CHECK("gui OUT loi -> handle_job tra -1", handle_job(sv[0], "JOB 1 EXEC echo a; echo b", &opt) == -1);
    CHECK("gui END loi -> handle_job tra -1", handle_job(sv[0], "JOB 2 POWER reboot", &opt) == -1);
    opt.allow_exec = 0;
    CHECK("chi gui END (307) loi -> -1", handle_job(sv[0], "JOB 3 EXEC ls", &opt) == -1);
    close(sv[0]);
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    quiet_stdout();
    make_fakes();

    test_sysinfo();
    test_parse();
    test_notify();
    test_ps();
    test_power();
    test_exec();
    test_kill();
    test_put();
    test_run_command();
    test_send_error();

    remove_fakes();
    return test_summary("test_agent");
}
