/*
 * server/jobs.h - Job: 1 lệnh điều khiển admin gửi tới 1 máy (NOTIFY, PS, POWER, EXEC)
 *
 * Luồng (docs/protocol.md mục 4):
 *   admin --NOTIFY/PS/POWER/EXEC--> server --JOB <id> ...--> agent
 *   admin <--130 RESULT <n> + n dòng-- server <--OUT <id> ... + END <id> ...-- agent
 *
 * Server lưu output (các dòng OUT) trong job, đến khi nhận END thì gửi một lần cho admin.
 * Mỗi admin chỉ có tối đa 1 job đang chờ.
 */

#ifndef JOBS_H
#define JOBS_H

#include <time.h>

#include "client.h"
#include "protocol.h"

#define MAX_JOBS MAX_CLIENTS    /* Mỗi admin tối đa 1 job nên không cần nhiều hơn */

typedef struct {
    int    used;                    /* 1 = ô đang chứa 1 job */
    int    id;                      /* Mã job (job_id) gửi trong JOB/OUT/END */
    int    admin_slot;              /* Vị trí admin trong mảng clients[] */
    int    agent_slot;              /* Vị trí agent trong mảng clients[] */
    char   type[16];                /* NOTIFY / PS / POWER / EXEC */
    char   hostname[MAX_HOSTNAME];  /* Máy nhận lệnh (để ghi log) */
    time_t deadline;                /* Quá thời điểm này -> 502 AGENT_TIMEOUT */
    char **lines;                   /* Các dòng output đã nhận (cấp phát động) */
    int    n_lines;
    int    truncated;               /* 1 = có dòng bị bỏ vì quá MAX_JOB_LINES */
} Job;

/* Tạo job mới. Trả NULL nếu hết chỗ hoặc hết bộ nhớ. */
Job *job_create(int admin_slot, int agent_slot, const char *type, const char *hostname);

/* Tìm job theo id. Trả NULL nếu không có (đã xong, quá hạn hoặc bị huỷ). */
Job *job_find(int id);

/* Job đang chờ của admin ở ô admin_slot, hoặc NULL nếu không có. */
Job *job_of_admin(int admin_slot);

/* Lưu thêm 1 dòng output (quá MAX_JOB_LINES thì bỏ và đánh dấu truncated). */
void job_add_line(Job *job, const char *text);

/* Kết thúc job: gửi kết quả cho admin rồi giải phóng.
 * code == RES_OK -> "130 RESULT <n>" + n dòng; mã khác -> "<code> <name>". */
void job_finish(Job *job, int code, const char *name);

/* Huỷ job mà không gửi gì cho admin (vd admin đã thoát). */
void job_cancel(Job *job);

/* Agent ở ô agent_slot mất kết nối: các job của nó kết thúc với 306 AGENT_OFFLINE. */
void jobs_on_agent_closed(int agent_slot);

/* Admin ở ô admin_slot mất kết nối: huỷ job của admin đó. */
void jobs_on_admin_closed(int admin_slot);

/* Job nào quá hạn thì kết thúc với 502 AGENT_TIMEOUT. Gọi ít nhất 1 lần/giây. */
void jobs_check_timeouts(time_t now);

#endif /* JOBS_H */
