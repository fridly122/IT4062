/*
 * server/agents.c - Cài đặt danh sách máy (xem agents.h)
 */

#include <stdio.h>
#include <string.h>

#include "agents.h"
#include "log.h"
#include "stream.h"

static AgentInfo agents[MAX_AGENTS];

static int limit_cpu = DEFAULT_ALERT_CPU;
static int limit_ram = DEFAULT_ALERT_RAM;

/* Lịch sử cảnh báo: mảng vòng, events[next] là chỗ ghi tiếp theo */
typedef struct {
    time_t time;
    char   hostname[MAX_HOSTNAME];
    char   metric[4];               /* "cpu" / "ram" */
    int    on;                      /* 1 = bật, 0 = tắt */
    int    value;                   /* % lúc bật/tắt */
    int    limit;                   /* Ngưỡng lúc đó */
} AlertEvent;

static AlertEvent events[MAX_ALERT_EVENTS];
static int n_events = 0;            /* Số sự kiện đang lưu (<= MAX_ALERT_EVENTS) */
static int next_event = 0;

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

void agent_set_alert_limits(int cpu, int ram)
{
    limit_cpu = cpu;
    limit_ram = ram;
}

/* Cập nhật cảnh báo của 1 chỉ số với giá trị mới; bật/tắt thì ghi log + lịch sử */
static void update_alert(AgentInfo *a, AlertState *st, const char *metric, int value, int limit)
{
    int changed = 0;
    if (!st->active) {
        st->count = value >= limit ? st->count + 1 : 0;
        if (st->count >= ALERT_SAMPLES) {
            st->active = 1;
            changed = 1;
            write_log("ALERT %s: %s %d%% >= %d%% (%d heartbeat lien tiep)", a->hostname,
                      metric, value, limit, ALERT_SAMPLES);
        }
    } else if (value < limit - ALERT_HYSTERESIS) {
        st->active = 0;
        st->count = 0;
        changed = 1;
        write_log("ALERT %s: %s ve binh thuong (%d%%)", a->hostname, metric, value);
    }
    if (!changed)
        return;

    AlertEvent *e = &events[next_event];
    e->time = time(NULL);
    snprintf(e->hostname, sizeof(e->hostname), "%s", a->hostname);
    snprintf(e->metric, sizeof(e->metric), "%s", metric);
    e->on = st->active;
    e->value = value;
    e->limit = limit;
    next_event = (next_event + 1) % MAX_ALERT_EVENTS;
    if (n_events < MAX_ALERT_EVENTS)
        n_events++;
}

void agent_heartbeat(int idx, int cpu, int ram, long mem_used, long mem_total)
{
    AgentInfo *a = &agents[idx];
    update_alert(a, &a->alert_cpu, "cpu", cpu, limit_cpu);
    update_alert(a, &a->alert_ram, "ram", ram, limit_ram);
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
    /* Máy offline: không còn số liệu nên bỏ cảnh báo (không ghi vào lịch sử) */
    memset(&a->alert_cpu, 0, sizeof(a->alert_cpu));
    memset(&a->alert_ram, 0, sizeof(a->alert_ram));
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
     * "<hostname> <status> <cpu> <ram> <ip> <last_seen> <mem_used> <mem_total> <alert>"
     * (3 cột cuối thêm sau: client cũ chỉ đọc 6 cột đầu vẫn chạy đúng) */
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
        const char *alert = !a->online ? "-" :
                            a->alert_cpu.active && a->alert_ram.active ? "cpu,ram" :
                            a->alert_cpu.active ? "cpu" : a->alert_ram.active ? "ram" : "-";
        snprintf(line, sizeof(line), "%s %s %s %s %s %ld %s %s %s",
                 a->hostname, a->online ? STATUS_ONLINE : STATUS_OFFLINE,
                 cpu, ram, a->ip, (long)(now - a->last_heartbeat), used, total, alert);
        if (send_line(fd, line) < 0)
            return;
    }
}

void agent_send_alerts(int fd)
{
    char line[MAX_LINE];
    snprintf(line, sizeof(line), "%d LIST %d", RES_LIST, n_events);
    if (send_line(fd, line) < 0)
        return;
    time_t now = time(NULL);
    for (int k = 1; k <= n_events; k++) {     /* Mới nhất trước: lùi từ next_event */
        AlertEvent *e = &events[(next_event - k + MAX_ALERT_EVENTS) % MAX_ALERT_EVENTS];
        snprintf(line, sizeof(line), "%ld %s %s %s %d %d", (long)(now - e->time), e->hostname,
                 e->metric, e->on ? "on" : "off", e->value, e->limit);
        if (send_line(fd, line) < 0)
            return;
    }
}
