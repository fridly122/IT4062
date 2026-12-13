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

void job_finish(Job *job, int code, const char *name)
{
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
}

void jobs_check_timeouts(time_t now)
{
    for (int i = 0; i < MAX_JOBS; i++)
        if (jobs[i].used && now > jobs[i].deadline)
            job_finish(&jobs[i], RES_AGENT_TIMEOUT, "AGENT_TIMEOUT");
}
