/*
 * server/jobs.c - Cài đặt quản lý job (xem jobs.h)
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jobs.h"
#include "log.h"
#include "stream.h"

static Job jobs[MAX_JOBS];
static int next_id = 1;         /* Mã job tiếp theo, tăng dần */

/* Nhóm job (xem jobs.h). Mã nhóm = vị trí trong mảng + 1 */
typedef struct {
    int  used;
    int  admin_slot;
    int  pending;               /* Số job chưa xong (+1 trong lúc đang tạo job) */
    int  n;                     /* Số máy */
    char lines[MAX_TARGETS][MAX_HOSTNAME + 32];     /* "<hostname> <mã> <TÊN_MÃ>" */
} Group;

static Group groups[MAX_GROUPS];

Job *job_create(int admin_slot, int agent_slot, const char *type, const char *hostname)
{
    for (int i = 0; i < MAX_JOBS; i++) {
        Job *job = &jobs[i];
        if (job->used)
            continue;

        /* calloc: cấp phát và gán 0 -> mảng MAX_JOB_LINES con trỏ đều là NULL */
        char **lines = calloc(MAX_JOB_LINES, sizeof(char *));
        if (lines == NULL)
            return NULL;

        memset(job, 0, sizeof(*job));
        job->used = 1;
        job->id = next_id++;
        job->admin_slot = admin_slot;
        job->agent_slot = agent_slot;
        snprintf(job->type, sizeof(job->type), "%s", type);
        snprintf(job->hostname, sizeof(job->hostname), "%s", hostname);
        job->deadline = time(NULL) + JOB_TIMEOUT;
        job->lines = lines;
        return job;
    }
    return NULL;
}

Job *job_find(int id)
{
    for (int i = 0; i < MAX_JOBS; i++)
        if (jobs[i].used && jobs[i].id == id)
            return &jobs[i];
    return NULL;
}

Job *job_of_admin(int admin_slot)
{
    for (int i = 0; i < MAX_JOBS; i++)
        if (jobs[i].used && jobs[i].admin_slot == admin_slot)
            return &jobs[i];
    return NULL;
}

void job_add_line(Job *job, const char *text)
{
    if (job->n_lines >= MAX_JOB_LINES) {
        job->truncated = 1;
        return;
    }
    char *copy = strdup(text);      /* strdup: cấp phát + copy chuỗi, nhớ free */
    if (copy == NULL) {
        job->truncated = 1;
        return;
    }
    job->lines[job->n_lines++] = copy;
}

/* Giải phóng bộ nhớ output và trả ô về trạng thái trống */
static void job_free(Job *job)
{
    for (int i = 0; i < job->n_lines; i++)
        free(job->lines[i]);
    free(job->lines);
    memset(job, 0, sizeof(*job));
}

/* ==================== Nhóm job ==================== */

int group_begin(int admin_slot, int n_targets)
{
    for (int i = 0; i < MAX_GROUPS; i++) {
        if (groups[i].used)
            continue;
        memset(&groups[i], 0, sizeof(groups[i]));
        groups[i].used = 1;
        groups[i].admin_slot = admin_slot;
        groups[i].n = n_targets;
        groups[i].pending = 1;  /* Giữ nhóm sống tới group_end, kể cả khi job xong ngay */
        return i + 1;
    }
    return -1;
}

void group_set(int gid, int pos, const char *hostname, int code, const char *name)
{
    Group *g = &groups[gid - 1];
    snprintf(g->lines[pos], sizeof(g->lines[pos]), "%s %d %s", hostname, code, name);
}

void job_set_group(Job *job, int gid, int pos)
{
    job->group = gid;
    job->group_pos = pos;
    groups[gid - 1].pending++;
}

/* Bớt 1 việc đang chờ; hết thì gửi kết quả tổng hợp cho admin và giải phóng nhóm */
static void group_release(int gid)
{
    Group *g = &groups[gid - 1];
    if (--g->pending > 0)
        return;

    Client *admin = &clients[g->admin_slot];
    int ok = 0;
    for (int i = 0; i < g->n; i++)
        if (strstr(g->lines[i], " 100 OK") != NULL)
            ok++;
    write_log("group NOTIFY for admin '%s': %d/%d machine(s) OK", admin->username, ok, g->n);

    if (admin->active) {
        char line[MAX_LINE];
        snprintf(line, sizeof(line), "%d RESULT %d", RES_RESULT, g->n);
        send_line(admin->conn.fd, line);
        for (int i = 0; i < g->n; i++)
            send_line(admin->conn.fd, g->lines[i]);
    }
    memset(g, 0, sizeof(*g));
}

void group_end(int gid)
{
    group_release(gid);
}

/* ==================== Kết thúc job ==================== */

void job_finish(Job *job, int code, const char *name)
{
    if (job->group) {
        /* Job thuộc nhóm: chỉ điền kết quả của máy này, admin nhận khi cả nhóm xong */
        int gid = job->group;
        write_log("job #%d (%s on %s, group): %d %s", job->id, job->type, job->hostname,
                  code, name);
        group_set(gid, job->group_pos, job->hostname, code, name);
        job_free(job);
        group_release(gid);
        return;
    }

    Client *admin = &clients[job->admin_slot];
    write_log("job #%d (%s on %s) for admin '%s': %d %s, %d line(s)%s",
              job->id, job->type, job->hostname, admin->username, code, name,
              job->n_lines, job->truncated ? " (truncated)" : "");

    if (admin->active) {
        char line[MAX_LINE];
        int fd = admin->conn.fd;

        if (code == RES_OK) {
            /* "130 RESULT <n>" rồi đúng n dòng; có thêm 1 dòng báo nếu bị cắt */
            int n = job->n_lines + (job->truncated ? 1 : 0);
            snprintf(line, sizeof(line), "%d RESULT %d", RES_RESULT, n);
            send_line(fd, line);
            for (int i = 0; i < job->n_lines; i++)
                send_line(fd, job->lines[i]);
            if (job->truncated) {
                snprintf(line, sizeof(line), "... (output bi cat, chi giu %d dong)",
                         MAX_JOB_LINES);
                send_line(fd, line);
            }
        } else {
            snprintf(line, sizeof(line), "%d %s", code, name);
            send_line(fd, line);
        }
        /* Gửi lỗi (admin vừa ngắt) thì bỏ qua: select() sẽ phát hiện ở vòng sau */
    }
    job_free(job);
}

void job_cancel(Job *job)
{
    write_log("job #%d (%s on %s) cancelled", job->id, job->type, job->hostname);
    job_free(job);
}

void jobs_on_agent_closed(int agent_slot)
{
    for (int i = 0; i < MAX_JOBS; i++)
        if (jobs[i].used && jobs[i].agent_slot == agent_slot)
            job_finish(&jobs[i], RES_AGENT_OFFLINE, "AGENT_OFFLINE");
}

void jobs_on_admin_closed(int admin_slot)
{
    for (int i = 0; i < MAX_JOBS; i++)
        if (jobs[i].used && jobs[i].admin_slot == admin_slot)
            job_cancel(&jobs[i]);
    for (int i = 0; i < MAX_GROUPS; i++)
        if (groups[i].used && groups[i].admin_slot == admin_slot)
            memset(&groups[i], 0, sizeof(groups[i]));
}

void jobs_check_timeouts(time_t now)
{
    for (int i = 0; i < MAX_JOBS; i++)
        if (jobs[i].used && now > jobs[i].deadline)
            job_finish(&jobs[i], RES_AGENT_TIMEOUT, "AGENT_TIMEOUT");
}
