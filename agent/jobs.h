/*
 * agent/jobs.h - Agent thực hiện lệnh điều khiển (JOB) do server gửi xuống
 *
 * Xem docs/protocol.md mục 4: server gửi "JOB <id> <loại> [tham số]",
 * agent trả từng dòng kết quả bằng "OUT <id> ..." rồi kết thúc bằng
 * "END <id> <mã> <TÊN>".
 */

#ifndef AGENT_JOBS_H
#define AGENT_JOBS_H

/* Quyền của agent, đặt bằng cờ dòng lệnh khi khởi động */
typedef struct {
    int allow_exec;     /* --allow-exec: cho phép EXEC (mặc định trả 307 FORBIDDEN) */
    int allow_power;    /* --allow-power: tắt/khởi động lại thật (mặc định chỉ giả lập) */
    int popup;          /* 1: NOTIFY hiện thêm popup (osascript/notify-send); --no-popup tắt */
} AgentOptions;

/* Xử lý 1 dòng "JOB ..." nhận từ server: thực hiện rồi gửi OUT/END qua fd.
 * Hàm chạy đồng bộ, lâu nhất khoảng EXEC_TIMEOUT giây (PS, EXEC).
 * Trả 0 nếu ok, -1 nếu gửi lỗi (mất kết nối tới server). */
int handle_job(int fd, const char *line, const AgentOptions *opt);

#endif /* AGENT_JOBS_H */
