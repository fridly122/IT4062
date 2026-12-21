/*
 * server/agents.c - Cài đặt danh sách máy (xem agents.h)
 */

#include <stdio.h>
#include <string.h>

#include "agents.h"
#include "log.h"
#include "stream.h"

static AgentInfo agents[MAX_AGENTS];

int agent_find(const char *hostname)
{
    for (int i = 0; i < MAX_AGENTS; i++) {
        if (agents[i].used && strcmp(agents[i].hostname, hostname) == 0)
            return i;
    }
    return -1;
}

int agent_register(const char *hostname, const char *ip)
{
    int idx = agent_find(hostname);     /* Máy cũ kết nối lại? */

    if (idx < 0) {
        /* Máy mới: tìm ô trống */
        for (int i = 0; i < MAX_AGENTS; i++) {
            if (!agents[i].used) {
                idx = i;
                break;
            }
        }
    }
    if (idx < 0) {
        /* Bảng đầy: thay máy offline lâu nhất. Luôn tìm được vì số máy
         * online <= MAX_CLIENTS (64) < MAX_AGENTS (128). */
        for (int i = 0; i < MAX_AGENTS; i++) {
            if (!agents[i].online &&
                (idx < 0 || agents[i].last_heartbeat < agents[idx].last_heartbeat))
                idx = i;
        }
    }

    AgentInfo *a = &agents[idx];
    memset(a, 0, sizeof(*a));
    a->used = 1;
    snprintf(a->hostname, sizeof(a->hostname), "%s", hostname);
    snprintf(a->ip, sizeof(a->ip), "%s", ip);
    a->online = 1;
    a->last_heartbeat = time(NULL);     /* Tính thời gian timeout từ lúc HELLO */
    return idx;
}

AgentInfo *agent_get(int idx)
{
    return &agents[idx];
}

void agent_heartbeat(int idx, int cpu, int ram, long mem_used, long mem_total)
{
    AgentInfo *a = &agents[idx];
    a->cpu = cpu;
    a->ram = ram;
    a->mem_used = mem_used;
    a->mem_total = mem_total;
    a->has_data = 1;
    a->last_heartbeat = time(NULL);
}

void agent_set_offline(int idx, const char *reason)
{
    AgentInfo *a = &agents[idx];
    if (!a->online)
        return;
    a->online = 0;
    write_log("agent %s (%s) offline: %s", a->hostname, a->ip, reason);
}

void agent_send_list(int fd)
{
    /* Đếm số máy để gửi dòng đầu "120 LIST <n>" */
    int n = 0;
    for (int i = 0; i < MAX_AGENTS; i++)
        if (agents[i].used)
            n++;

    char line[MAX_LINE];
    snprintf(line, sizeof(line), "%d LIST %d", RES_LIST, n);
    if (send_line(fd, line) < 0)
        return;     /* Admin vừa ngắt: select() sẽ phát hiện ở vòng sau */

    /* Sau đó đúng n dòng, mỗi dòng 1 máy:
     * "<hostname> <status> <cpu> <ram> <ip> <last_seen> <mem_used> <mem_total>"
     * (2 cột cuối thêm sau: client cũ chỉ đọc 6 cột đầu vẫn chạy đúng) */
    time_t now = time(NULL);
    for (int i = 0; i < MAX_AGENTS; i++) {
        AgentInfo *a = &agents[i];
        if (!a->used)
            continue;

        /* Chưa có số liệu (offline hoặc chưa gửi heartbeat nào) thì dùng "-" */
        char cpu[12] = "-", ram[12] = "-";     /* 12: đủ cho mọi số int */
        char used[24] = "-", total[24] = "-";
        if (a->online && a->has_data) {
            snprintf(cpu, sizeof(cpu), "%d", a->cpu);
            snprintf(ram, sizeof(ram), "%d", a->ram);
            if (a->mem_total > 0) {
                snprintf(used, sizeof(used), "%ld", a->mem_used);
                snprintf(total, sizeof(total), "%ld", a->mem_total);
            }
        }
        snprintf(line, sizeof(line), "%s %s %s %s %s %ld %s %s",
                 a->hostname, a->online ? STATUS_ONLINE : STATUS_OFFLINE,
                 cpu, ram, a->ip, (long)(now - a->last_heartbeat), used, total);
        if (send_line(fd, line) < 0)
            return;
    }
}
