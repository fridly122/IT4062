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
    const char *recv_dir;   /* PUT: thư mục lưu file nhận được (--recv-dir), NULL = "received" */
} AgentOptions;

/* Xử lý 1 dòng "JOB ..." nhận từ server: thực hiện rồi gửi OUT/END qua fd.
 * Hàm chạy đồng bộ, lâu nhất khoảng EXEC_TIMEOUT giây (PS, EXEC).
 * Trả 0 nếu ok, -1 nếu gửi lỗi (mất kết nối tới server). */
int handle_job(int fd, const char *line, const AgentOptions *opt);

/* Truyền file (JOB PUT): sau dòng JOB, server gửi tiếp nhiều dòng "DATA <id> <base64>"
 * rồi "EOF <id> <crc32>". Agent gọi hàm này cho mỗi dòng DATA/EOF nhận được: ghi dần vào
 * file tạm, đến EOF thì kiểm tra số byte + CRC-32, đổi tên thành file thật và gửi OUT/END.
 * Không chặn vòng lặp chính (heartbeat vẫn gửi đều trong lúc nhận file).
 * Trả 0 nếu ok, -1 nếu gửi lỗi. */
int handle_transfer(int fd, const char *line);

/* Bỏ file đang nhận dở nếu quá JOB_TIMEOUT giây không có dữ liệu (server đã báo lỗi
 * cho admin). Gọi định kỳ trong vòng lặp chính. */
void transfer_check_timeout(void);

#endif /* AGENT_JOBS_H */
