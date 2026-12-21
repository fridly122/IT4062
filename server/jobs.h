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

/* Mỗi admin tối đa 1 lệnh đang chờ, nhưng 1 lệnh NOTIFY nhiều máy tạo nhiều job
 * (tối đa MAX_CLIENTS - 1 máy online): đủ cho 2 admin cùng gửi cả phòng. */
#define MAX_JOBS    (MAX_CLIENTS * 2)
#define MAX_GROUPS  MAX_CLIENTS     /* Mỗi admin tối đa 1 nhóm đang chờ */
#define MAX_TARGETS MAX_CLIENTS     /* NOTIFY tới tối đa 64 máy trong 1 lệnh */

typedef struct {
    int    used;                    /* 1 = ô đang chứa 1 job */
    int    id;                      /* Mã job (job_id) gửi trong JOB/OUT/END */
    int    admin_slot;              /* Vị trí admin trong mảng clients[] */
    int    agent_slot;              /* Vị trí agent trong mảng clients[] */
    char   type[16];                /* NOTIFY / PS / POWER / EXEC / KILL / PUT */
    char   hostname[MAX_HOSTNAME];  /* Máy nhận lệnh (để ghi log) */
    time_t deadline;                /* Quá thời điểm này -> 502 AGENT_TIMEOUT */
    char **lines;                   /* Các dòng output đã nhận (cấp phát động) */
    int    n_lines;
    int    truncated;               /* 1 = có dòng bị bỏ vì quá MAX_JOB_LINES */
    int    group;                   /* 0 = job đơn; > 0 = thuộc nhóm (NOTIFY nhiều máy) */
    int    group_pos;               /* Vị trí dòng kết quả của máy này trong nhóm */
    /* Chỉ dùng cho PUT (truyền file) */
    long   file_size;               /* Số byte admin khai báo */
    long   file_received;           /* Số byte đã chuyển xuống agent */
    int    file_eof;                /* 1 = đã nhận EOF, đang chờ agent kiểm tra + END */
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

/* ---- Nhóm job: 1 lệnh admin gửi tới nhiều máy (NOTIFY *, NOTIFY pc01,pc02) ----
 * Mỗi máy 1 job thuộc nhóm. Job xong thì điền dòng "<hostname> <mã> <TÊN_MÃ>" của máy
 * đó (output của agent bị bỏ). Khi mọi job xong, admin nhận "130 RESULT <n>" + n dòng,
 * theo đúng thứ tự máy trong lệnh. */

/* Tạo nhóm cho n_targets máy. Trả mã nhóm (> 0), hoặc -1 nếu hết chỗ. */
int group_begin(int admin_slot, int n_targets);

/* Điền kết quả của máy thứ pos (vd máy không tồn tại: 305, không cần tạo job). */
void group_set(int gid, int pos, const char *hostname, int code, const char *name);

/* Gắn job vào nhóm: kết quả của job sẽ điền vào dòng thứ pos. */
void job_set_group(Job *job, int gid, int pos);

/* Đã tạo xong mọi job của nhóm. Nếu tất cả đã có kết quả thì gửi ngay cho admin. */
void group_end(int gid);

/* Agent ở ô agent_slot mất kết nối: các job của nó kết thúc với 306 AGENT_OFFLINE. */
void jobs_on_agent_closed(int agent_slot);

/* Admin ở ô admin_slot mất kết nối: huỷ job (và nhóm) của admin đó. */
void jobs_on_admin_closed(int admin_slot);

/* Job nào quá hạn thì kết thúc với 502 AGENT_TIMEOUT. Gọi ít nhất 1 lần/giây. */
void jobs_check_timeouts(time_t now);

#endif /* JOBS_H */
