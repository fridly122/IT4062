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
} AgentInfo;

/* Tìm máy theo hostname. Trả chỉ số trong bảng, hoặc -1 nếu chưa có. */
int agent_find(const char *hostname);

/* Đăng ký máy (lệnh HELLO): thêm mới hoặc cập nhật máy cũ, đánh dấu online.
 * Gọi khi đã chắc máy này đang KHÔNG online. Trả chỉ số trong bảng. */
int agent_register(const char *hostname, const char *ip);

/* Lấy con trỏ tới máy thứ idx */
AgentInfo *agent_get(int idx);

/* Ghi nhận 1 heartbeat. mem_used/mem_total (MB) = 0 nếu agent không gửi "mem=" */
void agent_heartbeat(int idx, int cpu, int ram, long mem_used, long mem_total);

/* Chuyển máy sang offline và ghi log lý do */
void agent_set_offline(int idx, const char *reason);

/* Gửi phản hồi LIST_AGENTS (nhiều dòng) tới socket fd:
 * "120 LIST <n>" rồi n dòng
 * "<hostname> <status> <cpu> <ram> <ip> <last_seen> <mem_used> <mem_total>" */
void agent_send_list(int fd);

#endif /* AGENTS_H */
