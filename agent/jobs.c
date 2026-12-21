/*
 * agent/jobs.c - Thực hiện JOB: NOTIFY, PS, POWER, EXEC, KILL, PUT (nhận file)
 *
 * PS, EXEC (và POWER thật) đều chạy 1 câu lệnh shell qua run_command():
 *   - fork() tạo tiến trình con; con chạy "/bin/sh -c <lệnh>", stdout + stderr
 *     của con được nối vào 1 pipe.
 *   - Tiến trình cha (agent) đọc pipe, tách thành từng dòng rồi gửi "OUT".
 *   - Quá EXEC_TIMEOUT giây thì kill cả nhóm tiến trình của lệnh.
 */

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include "codec.h"
#include "coverage.h"
#include "jobs.h"
#include "protocol.h"
#include "stream.h"

#define RUN_ERROR   -1  /* run_command: không tạo được pipe/tiến trình con */
#define RUN_KILLED  -2  /* run_command: lệnh chạy quá thời gian, đã bị kill */

#define PS_MAX_LINES 51 /* PS: 1 dòng tiêu đề + 50 tiến trình */
#define JOB_PENDING  0  /* Job chưa xong (PUT đang chờ DATA/EOF): chưa gửi END */
#define DEFAULT_RECV_DIR "received"

/* Thông tin job đang chạy, dùng khi gửi OUT */
typedef struct {
    int fd;             /* Socket tới server */
    int id;             /* job_id */
    int sent;           /* Số dòng OUT đã gửi */
    int max_lines;      /* Gửi tối đa bao nhiêu dòng */
    int truncated;      /* 1 nếu có dòng bị bỏ vì vượt max_lines */
    int send_err;       /* 1 nếu gửi lỗi */
} JobCtx;

/* ---------------------------------------------------------------- */
/*  Gửi OUT / END                                                    */
/* ---------------------------------------------------------------- */

/* Bỏ ký tự UTF-8 bị cắt dở ở cuối chuỗi dài len byte (vd chữ tiếng Việt bị cắt
 * mất byte cuối khi output dài quá MAX_LINE). */
static void trim_utf8_tail(char *s, int len)
{
    int i = len;
    while (i > 0 && ((unsigned char)s[i - 1] & 0xC0) == 0x80)
        i--;                            /* Lùi qua các byte "tiếp theo" 10xxxxxx */
    if (i == 0)
        return;
    unsigned char lead = (unsigned char)s[i - 1];
    int need = (lead & 0xE0) == 0xC0 ? 2 : (lead & 0xF0) == 0xE0 ? 3 :
               (lead & 0xF8) == 0xF0 ? 4 : 1;
    if (len - (i - 1) < need)           /* Ký tự chưa đủ byte -> bỏ */
        s[i - 1] = '\0';
}

/* Gửi "OUT <id> <text>" ("OUT <id>" nếu text rỗng). Text dài quá thì cắt bớt
 * để cả dòng (tính "\r\n") không vượt MAX_LINE. Trả 0 nếu ok, -1 nếu lỗi. */
static int send_out(int fd, int id, const char *text)
{
    char buf[MAX_LINE - 1];             /* Tối đa MAX_LINE - 2 ký tự + '\0' */
    int n;
    if (text[0] == '\0')
        n = snprintf(buf, sizeof(buf), "%s %d", CMD_OUT, id);
    else
        n = snprintf(buf, sizeof(buf), "%s %d %s", CMD_OUT, id, text);
    if (n >= (int)sizeof(buf))          /* Bị cắt -> sửa đuôi UTF-8 */
        trim_utf8_tail(buf, (int)sizeof(buf) - 1);
    return send_line(fd, buf);
}

/* Gửi "END <id> <mã> <TÊN>" và in ra màn hình agent */
static int send_end(int fd, int id, int code, const char *name)
{
    char buf[64];
    snprintf(buf, sizeof(buf), "%s %d %d %s", CMD_END, id, code, name);
    printf("[agent] job #%d xong: %d %s\n", id, code, name);
    return send_line(fd, buf);
}

/* Gửi 1 dòng output của job, tôn trọng giới hạn max_lines */
static void job_output(JobCtx *ctx, const char *text)
{
    if (ctx->send_err)
        return;
    if (ctx->sent >= ctx->max_lines) {
        ctx->truncated = 1;             /* Bỏ dòng thừa, chỉ ghi nhận là bị cắt */
        return;
    }
    if (send_out(ctx->fd, ctx->id, text) < 0)
        ctx->send_err = 1;
    else
        ctx->sent++;
}

/* ---------------------------------------------------------------- */
/*  Chạy lệnh shell                                                  */
/* ---------------------------------------------------------------- */

/* Thời điểm hiện tại tính bằng mili-giây (đồng hồ monotonic: không bị ảnh hưởng khi
 * chỉnh giờ hệ thống). Dùng thay time() vì time() chỉ chính xác tới giây: lệnh bắt đầu
 * lúc x,999 giây với hạn "x + 1" sẽ chỉ còn 1 ms. */
static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/*
 * Chạy "/bin/sh -c cmd", gửi từng dòng output (stdout + stderr) qua job_output().
 * Ký tự điều khiển trong output (tab, '\r'...) đổi thành dấu cách; dòng quá dài
 * được send_out cắt bớt.
 * Trả về: exit code (>= 0) của lệnh; RUN_KILLED nếu quá timeout_sec giây;
 *         RUN_ERROR nếu không chạy được.
 */
static int run_command(const char *cmd, int timeout_sec, JobCtx *ctx)
{
    int pfd[2];                         /* pfd[0]: đầu đọc, pfd[1]: đầu ghi */
    if (pipe(pfd) < 0) {
        perror("pipe");
        return RUN_ERROR;
    }

    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        close(pfd[0]);
        close(pfd[1]);
        return RUN_ERROR;
    }

    if (pid == 0) {
        /* ---- Tiến trình con ---- */
        setpgid(0, 0);                  /* Nhóm tiến trình riêng: kill được cả lệnh con của nó */
        signal(SIGPIPE, SIG_DFL);       /* Agent bỏ qua SIGPIPE; lệnh con cần hành vi mặc định */
        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);    /* Lệnh không chờ nhập từ bàn phím */
            close(devnull);
        }
        dup2(pfd[1], STDOUT_FILENO);    /* stdout -> pipe */
        dup2(pfd[1], STDERR_FILENO);    /* stderr -> pipe */
        close(pfd[0]);
        close(pfd[1]);
        COV_FLUSH();
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);                     /* Chỉ tới đây nếu execl lỗi */
    }

    /* ---- Tiến trình cha (agent) ---- */
    setpgid(pid, pid);                  /* Gọi cả ở cha để chắc chắn trước khi kill */
    close(pfd[1]);                      /* Cha chỉ đọc */

    long long deadline = now_ms() + timeout_sec * 1000LL;
    char line[MAX_LINE];
    int len = 0;
    int killed = 0;
    char buf[1024];

    for (;;) {
        long long left = deadline - now_ms();      /* Số ms còn lại */
        if (left <= 0) {
            killed = 1;
            break;
        }
        struct timeval tv = { (time_t)(left / 1000), (suseconds_t)(left % 1000) * 1000 };
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(pfd[0], &rfds);
        int ready = select(pfd[0] + 1, &rfds, NULL, NULL, &tv);
        if (ready < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (ready == 0)                 /* Hết giờ */
            continue;                   /* Vòng sau sẽ thấy left <= 0 */

        ssize_t n = read(pfd[0], buf, sizeof(buf));
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)                     /* EOF: lệnh đã đóng output (thường là đã chạy xong) */
            break;

        for (ssize_t i = 0; i < n; i++) {
            char ch = buf[i];
            if (ch == '\n') {           /* Hết 1 dòng -> gửi */
                line[len] = '\0';
                job_output(ctx, line);
                len = 0;
                continue;
            }
            if ((unsigned char)ch < 32 || ch == 127)
                ch = ' ';               /* Tab, '\r'... -> dấu cách */
            if (len < (int)sizeof(line) - 1)
                line[len++] = ch;       /* Phần quá dài bị bỏ */
        }
    }
    close(pfd[0]);
    if (len > 0) {                      /* Dòng cuối không có '\n' */
        line[len] = '\0';
        job_output(ctx, line);
    }

    /* Chờ tiến trình con kết thúc, nhưng không quá deadline */
    int status = 0;
    while (!killed) {
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid)
            break;
        if (r < 0 && errno != EINTR) {
            killed = 1;                 /* Lỗi lạ: coi như phải dừng */
            break;
        }
        if (now_ms() >= deadline) {
            killed = 1;
            break;
        }
        usleep(20000);                  /* 20 ms */
    }
    if (killed) {
        kill(-pid, SIGKILL);            /* Dấu trừ: gửi cho cả nhóm tiến trình */
        kill(pid, SIGKILL);
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
            ;                           /* Thu dọn tiến trình con (tránh zombie) */
        return RUN_KILLED;
    }

    if (WIFEXITED(status))
        return WEXITSTATUS(status);
    return 128 + (WIFSIGNALED(status) ? WTERMSIG(status) : 0);  /* Giống quy ước của shell */
}

/* ---------------------------------------------------------------- */
/*  Từng loại job                                                    */
/* ---------------------------------------------------------------- */

/* Hiện popup thông báo mà không chờ (fork 2 lần: tiến trình cháu chạy popup,
 * tiến trình con thoát ngay nên agent không phải chờ và không để lại zombie). */
static void show_popup(const char *text)
{
    pid_t pid = fork();
    if (pid < 0)
        return;
    if (pid == 0) {
        if (fork() == 0) {
            int devnull = open("/dev/null", O_WRONLY);
            if (devnull >= 0) {
                dup2(devnull, STDOUT_FILENO);
                dup2(devnull, STDERR_FILENO);
                close(devnull);
            }
#ifdef __APPLE__
            /* AppleScript: chuỗi trong dấu "", phải escape \ và " */
            char script[MAX_LINE * 2 + 128];
            int k = snprintf(script, sizeof(script), "display notification \"");
            for (const char *p = text; *p && k < (int)sizeof(script) - 64; p++) {
                if (*p == '"' || *p == '\\')
                    script[k++] = '\\';
                script[k++] = *p;
            }
            snprintf(script + k, sizeof(script) - k, "\" with title \"Thong bao tu admin\"");
            COV_FLUSH();
            execlp("osascript", "osascript", "-e", script, (char *)NULL);
#else
            /* Truyền text như 1 tham số riêng (không qua shell) -> không bị chèn lệnh */
            COV_FLUSH();
            execlp("notify-send", "notify-send", "Thong bao tu admin", text, (char *)NULL);
#endif
            _exit(127);                 /* Không có chương trình popup: bỏ qua */
        }
        COV_FLUSH();
        _exit(0);
    }
    waitpid(pid, NULL, 0);              /* Con thoát ngay */
}

static int job_notify(JobCtx *ctx, const char *text, const AgentOptions *opt)
{
    printf("\n==================== THONG BAO TU ADMIN ====================\n");
    printf("%s\n", text);
    printf("=============================================================\n\n");
    if (opt->popup)
        show_popup(text);
    job_output(ctx, "da hien thong bao");
    return RES_OK;
}

static int job_ps(JobCtx *ctx)
{
    /* Sắp xếp theo %CPU giảm dần, lấy dòng tiêu đề + 50 tiến trình.
     * ps của macOS không có --sort, dùng -r (sort theo CPU), -c (chỉ tên, không đường dẫn). */
#ifdef __APPLE__
    const char *cmd = "ps -Aco pid,pcpu,pmem,comm -r | head -n 51";
#else
    const char *cmd = "ps -eo pid,pcpu,pmem,comm --sort=-pcpu | head -n 51";
#endif
    ctx->max_lines = PS_MAX_LINES;
    int r = run_command(cmd, EXEC_TIMEOUT, ctx);
    if (r == RUN_ERROR || r == RUN_KILLED || ctx->sent == 0)
        return RES_SERVER_ERR;
    return RES_OK;
}

static int job_power(JobCtx *ctx, const char *action, const AgentOptions *opt)
{
    char msg[64];
    if (!opt->allow_power) {
        /* Mặc định: chỉ giả lập, không tắt máy thật */
        snprintf(msg, sizeof(msg), "SIMULATED %s", action);
        printf("[agent] %s (chay agent voi --allow-power de thuc hien that)\n", msg);
        job_output(ctx, msg);
        return RES_OK;
    }

    /* Thật: cần quyền root (chạy agent bằng sudo) */
    const char *cmd = strcmp(action, POWER_REBOOT) == 0 ? "shutdown -r now" : "shutdown -h now";
    printf("[agent] thuc hien: %s\n", cmd);
    JobCtx quiet = *ctx;
    quiet.max_lines = 0;                /* Không gửi output của lệnh shutdown */
    int r = run_command(cmd, EXEC_TIMEOUT, &quiet);
    if (r != 0)
        return RES_SERVER_ERR;          /* Vd không đủ quyền */
    snprintf(msg, sizeof(msg), "dang %s may", action);
    job_output(ctx, msg);
    return RES_OK;
}

static int job_exec(JobCtx *ctx, const char *cmd, const AgentOptions *opt)
{
    if (!opt->allow_exec) {
        printf("[agent] tu choi EXEC (chay agent voi --allow-exec de cho phep): %s\n", cmd);
        return RES_FORBIDDEN;
    }
    printf("[agent] chay lenh: %s\n", cmd);

    /* Chừa 2 dòng: ghi chú bị cắt + dòng [exit code] -> tổng <= MAX_JOB_LINES */
    ctx->max_lines = MAX_JOB_LINES - 2;
    int r = run_command(cmd, EXEC_TIMEOUT, ctx);
    if (r == RUN_ERROR)
        return RES_SERVER_ERR;

    ctx->max_lines = MAX_JOB_LINES;     /* Cho phép gửi 2 dòng cuối */
    if (ctx->truncated)
        job_output(ctx, "... (output bi cat)");
    char last[64];
    if (r == RUN_KILLED)
        snprintf(last, sizeof(last), "[killed after %ds]", EXEC_TIMEOUT);
    else
        snprintf(last, sizeof(last), "[exit code %d]", r);
    job_output(ctx, last);
    return RES_OK;
}

/* Đọc 1 cột thông tin của tiến trình pid bằng lệnh ps, vd field "comm" (tên) hoặc
 * "state" (trạng thái, 'Z' = zombie). out = "" nếu không có tiến trình đó. */
static void ps_field(long pid, const char *field, char *out, int size)
{
    out[0] = '\0';
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "ps -p %ld -o %s= 2>/dev/null", pid, field);
    FILE *f = popen(cmd, "r");          /* popen: chạy lệnh, đọc stdout của nó như 1 file */
    if (f == NULL)
        return;
    char buf[256];
    if (fgets(buf, sizeof(buf), f) != NULL) {
        buf[strcspn(buf, "\r\n")] = '\0';
        const char *p = buf;
        while (*p == ' ')
            p++;
        const char *base = strrchr(p, '/');  /* macOS in cả đường dẫn: chỉ lấy tên */
        snprintf(out, size, "%s", base ? base + 1 : p);
    }
    pclose(f);
}

/* Tiến trình còn chạy không. Tiến trình đã chết nhưng tiến trình cha chưa thu dọn
 * (zombie) vẫn trả lời kill(pid, 0), nên phải xem thêm trạng thái. */
static int process_alive(long pid)
{
    if (kill((pid_t)pid, 0) < 0 && errno == ESRCH)
        return 0;
    char state[16];
    ps_field(pid, "state", state, sizeof(state));
    return state[0] != '\0' && state[0] != 'Z';
}

/* KILL <pid>: gửi SIGTERM (cho tiến trình cơ hội tự dọn dẹp), chờ tối đa KILL_WAIT_MS,
 * còn chạy thì SIGKILL (không chặn được). */
static int job_kill(JobCtx *ctx, const char *arg)
{
    char *end;
    long pid = strtol(arg, &end, 10);
    if (arg[0] < '0' || arg[0] > '9' || *end != '\0' || pid < 2 || strlen(arg) > 9)
        return RES_BAD_SYNTAX;
    if (pid == (long)getpid()) {
        printf("[agent] tu choi KILL chinh agent (pid %ld)\n", pid);
        return RES_FORBIDDEN;
    }

    char name[64];
    ps_field(pid, "comm", name, sizeof(name));
    if (kill((pid_t)pid, SIGTERM) < 0) {
        /* ESRCH: không có pid này; EPERM: tiến trình của user khác (agent không phải root) */
        printf("[agent] KILL %ld: %s\n", pid, strerror(errno));
        return errno == ESRCH ? RES_NO_SUCH_PROCESS : RES_FORBIDDEN;
    }
    printf("[agent] KILL %ld (%s): da gui SIGTERM\n", pid, name);

    char msg[128];
    long long deadline = now_ms() + KILL_WAIT_MS;
    while (now_ms() < deadline) {
        if (!process_alive(pid)) {
            snprintf(msg, sizeof(msg), "da ket thuc pid %ld (%s) bang SIGTERM", pid, name);
            job_output(ctx, msg);
            return RES_OK;
        }
        usleep(100000);                 /* 100 ms */
    }
    kill((pid_t)pid, SIGKILL);
    snprintf(msg, sizeof(msg), "pid %ld (%s) khong thoat sau %d ms -> da gui SIGKILL",
             pid, name, KILL_WAIT_MS);
    job_output(ctx, msg);
    return RES_OK;
}

/* ---------------------------------------------------------------- */
/*  PUT: nhận file                                                   */
/* ---------------------------------------------------------------- */

/* File đang nhận (mỗi lúc 1 file; PUT mới đến thì bỏ file cũ đang dở) */
static struct {
    int       active;
    int       id;                       /* job_id của PUT */
    FILE     *f;
    long      size, received;
    uint32_t  crc;
    char      part[1024];               /* File tạm ".<tên>.part" */
    char      path[1024];               /* File thật sau khi nhận đủ */
    long long last_ms;                  /* Lần cuối có dữ liệu (để tính timeout) */
} xfer;

/* Bỏ file đang nhận dở: đóng và xoá file tạm */
static void transfer_abort(const char *why)
{
    if (!xfer.active)
        return;
    printf("[agent] huy nhan file %s: %s\n", xfer.path, why);
    fclose(xfer.f);
    unlink(xfer.part);
    xfer.active = 0;
}

/* JOB <id> PUT <tên> <số_byte>: mở file tạm, chờ DATA. Trả JOB_PENDING hoặc mã lỗi. */
static int job_put(int id, const char *args, const AgentOptions *opt)
{
    char name[MAX_LINE];
    long size = -1;
    char extra;
    if (sscanf(args, "%1023s %ld %c", name, &size, &extra) != 2 || !valid_filename(name) ||
        size < 0 || size > MAX_FILE_SIZE)
        return RES_BAD_SYNTAX;

    transfer_abort("co lenh PUT moi");
    const char *dir = opt->recv_dir ? opt->recv_dir : DEFAULT_RECV_DIR;
    if (mkdir(dir, 0755) < 0 && errno != EEXIST) {
        printf("[agent] khong tao duoc thu muc %s: %s\n", dir, strerror(errno));
        return RES_SERVER_ERR;
    }
    snprintf(xfer.path, sizeof(xfer.path), "%s/%s", dir, name);
    snprintf(xfer.part, sizeof(xfer.part), "%s/.%s.part", dir, name);
    xfer.f = fopen(xfer.part, "wb");
    if (xfer.f == NULL) {
        printf("[agent] khong ghi duoc %s: %s\n", xfer.part, strerror(errno));
        return RES_SERVER_ERR;
    }
    xfer.active = 1;
    xfer.id = id;
    xfer.size = size;
    xfer.received = 0;
    xfer.crc = 0;
    xfer.last_ms = now_ms();
    printf("[agent] dang nhan file %s (%ld bytes)...\n", xfer.path, size);
    return JOB_PENDING;
}

int handle_transfer(int fd, const char *line)
{
    /* "DATA <id> <base64>" hoặc "EOF <id> <crc32>" */
    char cmd[8], arg[MAX_LINE];
    int id;
    char extra;
    if (sscanf(line, "%7s %d %1023s %c", cmd, &id, arg, &extra) != 3 || !xfer.active ||
        id != xfer.id)
        return 0;                       /* Không phải file đang nhận (vd đã huỷ): bỏ qua */
    xfer.last_ms = now_ms();

    if (strcmp(cmd, CMD_DATA) == 0) {
        unsigned char buf[MAX_LINE];
        int n = b64_decoded_len(arg);
        if (n < 0 || xfer.received + n > xfer.size) {
            transfer_abort("du lieu sai hoac qua kich thuoc");
            return send_end(fd, id, RES_BAD_SYNTAX, "BAD_SYNTAX");
        }
        b64_decode(arg, buf);
        if (fwrite(buf, 1, n, xfer.f) != (size_t)n) {
            transfer_abort("loi ghi dia");
            return send_end(fd, id, RES_SERVER_ERR, "SERVER_ERR");
        }
        xfer.crc = crc32_update(xfer.crc, buf, n);
        xfer.received += n;
        return 0;
    }

    /* EOF: đủ byte và đúng CRC thì đổi tên file tạm thành file thật */
    char crc_hex[16];
    snprintf(crc_hex, sizeof(crc_hex), "%08x", (unsigned)xfer.crc);
    if (fclose(xfer.f) != 0 || xfer.received != xfer.size || strcasecmp(arg, crc_hex) != 0) {
        printf("[agent] file %s loi: nhan %ld/%ld bytes, crc %s (mong doi %s)\n", xfer.path,
               xfer.received, xfer.size, crc_hex, arg);
        unlink(xfer.part);
        xfer.active = 0;
        return send_end(fd, id, RES_BAD_SYNTAX, "BAD_SYNTAX");
    }
    xfer.active = 0;
    if (rename(xfer.part, xfer.path) < 0) {
        unlink(xfer.part);
        return send_end(fd, id, RES_SERVER_ERR, "SERVER_ERR");
    }
    printf("[agent] da nhan file %s (%ld bytes, crc %s)\n", xfer.path, xfer.size, crc_hex);
    char msg[MAX_LINE];
    snprintf(msg, sizeof(msg), "da luu %.900s (%ld bytes, crc32 %s)", xfer.path, xfer.size, crc_hex);
    if (send_out(fd, id, msg) < 0)
        return -1;
    return send_end(fd, id, RES_OK, "OK");
}

void transfer_check_timeout(void)
{
    if (xfer.active && now_ms() - xfer.last_ms > JOB_TIMEOUT * 1000LL)
        transfer_abort("qua lau khong co du lieu");
}

/* Tên mã kết quả dùng trong END */
static const char *code_name(int code)
{
    switch (code) {
    case RES_OK:         return "OK";
    case RES_BAD_SYNTAX: return "BAD_SYNTAX";
    case RES_FORBIDDEN:  return "FORBIDDEN";
    case RES_NO_SUCH_PROCESS: return "NO_SUCH_PROCESS";
    default:             return "SERVER_ERR";
    }
}

/* ---------------------------------------------------------------- */
/*  Hàm chính                                                        */
/* ---------------------------------------------------------------- */

int handle_job(int fd, const char *line, const AgentOptions *opt)
{
    /* line dạng: "JOB <id> <loại>[ <tham số...>]" */
    const char *p = line + strlen(CMD_JOB);
    if (*p != ' ') {
        printf("[agent] <- %s (JOB sai dinh dang, bo qua)\n", line);
        return 0;
    }
    p++;

    /* job_id: 1-9 chữ số */
    int id = 0, digits = 0;
    while (*p >= '0' && *p <= '9' && digits < 10) {
        id = id * 10 + (*p - '0');
        p++;
        digits++;
    }
    if (digits == 0 || digits > 9 || *p != ' ') {
        /* Không biết id thì không gửi END được */
        printf("[agent] <- %s (JOB sai dinh dang, bo qua)\n", line);
        return 0;
    }
    p++;

    /* Loại job (đến dấu cách hoặc hết dòng) và phần còn lại là tham số */
    char type[16];
    int t = 0;
    while (*p && *p != ' ' && t < (int)sizeof(type) - 1)
        type[t++] = *p++;
    type[t] = '\0';
    const char *args = (*p == ' ') ? p + 1 : p;  /* "" nếu không có tham số */

    printf("[agent] <- %s\n", line);

    JobCtx ctx = { fd, id, 0, MAX_JOB_LINES, 0, 0 };
    int code;
    if (strcmp(type, JOB_NOTIFY) == 0)
        code = args[0] ? job_notify(&ctx, args, opt) : RES_BAD_SYNTAX;
    else if (strcmp(type, JOB_PS) == 0)
        code = args[0] ? RES_BAD_SYNTAX : job_ps(&ctx);
    else if (strcmp(type, JOB_POWER) == 0)
        code = (strcmp(args, POWER_SHUTDOWN) == 0 || strcmp(args, POWER_REBOOT) == 0)
               ? job_power(&ctx, args, opt) : RES_BAD_SYNTAX;
    else if (strcmp(type, JOB_EXEC) == 0)
        code = args[0] ? job_exec(&ctx, args, opt) : RES_BAD_SYNTAX;
    else if (strcmp(type, JOB_KILL) == 0)
        code = job_kill(&ctx, args);
    else if (strcmp(type, JOB_PUT) == 0)
        code = job_put(id, args, opt);
    else
        code = RES_BAD_SYNTAX;          /* Loại job lạ */

    if (ctx.send_err)
        return -1;
    if (code == JOB_PENDING)            /* PUT: END sẽ gửi sau, khi nhận EOF */
        return 0;
    return send_end(fd, id, code, code_name(code));
}
