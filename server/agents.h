/*
 * server/agents.h - Danh sách các máy (agent) server đã biết
 *
 * Tách riêng khỏi Client vì: khi agent mất kết nối, ô Client bị giải phóng,
 * nhưng máy vẫn phải còn trong danh sách với trạng thái offline
 * (docs/protocol.md, lệnh HEARTBEAT và LIST_AGENTS).
 */

#ifndef AGENTS_H
#define AGENTS_H

#include <netinet/in.h>     /* INET_ADDRSTRLEN */
#include <time.h>

#include "protocol.h"

#define MAX_AGENTS 128      /* Số máy tối đa được nhớ (cả online và offline) */

/* ---- Cảnh báo vượt ngưỡng ----
 * Bật khi % CPU (hoặc % RAM) >= ngưỡng trong ALERT_SAMPLES heartbeat LIÊN TIẾP (tránh báo
 * nhầm khi CPU vọt lên 1 lần), tắt khi xuống dưới (ngưỡng - ALERT_HYSTERESIS) (tránh bật/tắt
 * liên tục khi số liệu dao động quanh ngưỡng). Mỗi lần bật/tắt: ghi log + lưu lịch sử. */
#define DEFAULT_ALERT_CPU  90   /* Ngưỡng mặc định, đổi bằng ./bin/server --cpu-alert N */
#define DEFAULT_ALERT_RAM  90   /* Đổi bằng --ram-alert N */
#define ALERT_SAMPLES      2    /* Số heartbeat liên tiếp vượt ngưỡng để bật cảnh báo */
#define ALERT_HYSTERESIS   5    /* Tắt cảnh báo khi < ngưỡng - 5 */
#define MAX_ALERT_EVENTS   50   /* Lịch sử: giữ 50 lần bật/tắt gần nhất */

/* Trạng thái cảnh báo của 1 chỉ số (CPU hoặc RAM) của 1 máy */
typedef struct {
    int active;                     /* 1 = đang cảnh báo */
    int count;                      /* Số heartbeat liên tiếp >= ngưỡng */
} AlertState;

typedef struct {
    int    used;                    /* 1 = ô đang chứa 1 máy */
    char   hostname[MAX_HOSTNAME];
    char   ip[INET_ADDRSTRLEN];
    int    online;                  /* 1 = đang kết nối và gửi heartbeat đều */
    int    has_data;                /* 1 = đã nhận ít nhất 1 heartbeat */
    int    cpu;                     /* % CPU trong heartbeat gần nhất */
    int    ram;                     /* % RAM trong heartbeat gần nhất */
    long   mem_used;                /* RAM đã dùng (MB); 0 = agent không gửi (trường tuỳ chọn) */
    long   mem_total;               /* Tổng RAM (MB); 0 = không biết */
    time_t last_heartbeat;          /* Thời điểm HELLO/HEARTBEAT gần nhất */
    AlertState alert_cpu;           /* Cảnh báo CPU cao */
    AlertState alert_ram;           /* Cảnh báo RAM cao */
} AgentInfo;

/* Tìm máy theo hostname. Trả chỉ số trong bảng, hoặc -1 nếu chưa có. */
int agent_find(const char *hostname);

/* Đăng ký máy (lệnh HELLO): thêm mới hoặc cập nhật máy cũ, đánh dấu online.
 * Gọi khi đã chắc máy này đang KHÔNG online. Trả chỉ số trong bảng. */
int agent_register(const char *hostname, const char *ip);

/* Lấy con trỏ tới máy thứ idx */
AgentInfo *agent_get(int idx);

/* Đặt ngưỡng cảnh báo (% , 1..100) */
void agent_set_alert_limits(int cpu, int ram);

/* Ghi nhận 1 heartbeat (và cập nhật cảnh báo vượt ngưỡng).
 * mem_used/mem_total (MB) = 0 nếu agent không gửi "mem=" */
void agent_heartbeat(int idx, int cpu, int ram, long mem_used, long mem_total);

/* Chuyển máy sang offline và ghi log lý do */
void agent_set_offline(int idx, const char *reason);

/* Gửi phản hồi LIST_AGENTS (nhiều dòng) tới socket fd:
 * "120 LIST <n>" rồi n dòng
 * "<hostname> <status> <cpu> <ram> <ip> <last_seen> <mem_used> <mem_total> <alert>"
 * <alert>: "-", "cpu", "ram" hoặc "cpu,ram" */
void agent_send_list(int fd);

/* Gửi phản hồi ALERTS: "120 LIST <n>" rồi n dòng, mới nhất trước:
 * "<giây_trước> <hostname> cpu|ram on|off <giá_trị> <ngưỡng>" */
void agent_send_alerts(int fd);

#endif /* AGENTS_H */
