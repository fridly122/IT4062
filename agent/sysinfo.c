/*
 * agent/sysinfo.c - Đọc % CPU và % RAM của máy (Linux, từ /proc)
 *
 * Đường dẫn file được truyền vào (thay vì viết cứng "/proc/stat") để unit test
 * dùng được file giả, kiểm tra cả trên macOS (không có /proc).
 */

#include <stdio.h>
#include <string.h>

#include "sysinfo.h"

/* Giới hạn giá trị vào 0..100 (giao thức chỉ nhận phần trăm hợp lệ) */
static int clamp_percent(long long v)
{
    return v < 0 ? 0 : v > 100 ? 100 : (int)v;
}

/*
 * % CPU đang dùng, đọc từ dòng đầu của /proc/stat (chỉ có trên Linux):
 *     cpu  user nice system idle iowait irq softirq steal ...
 * Các số là tổng thời gian CPU (đơn vị tick) từ lúc bật máy. Lấy hiệu số giữa
 * 2 lần đọc liên tiếp:  % CPU = (Δtổng - Δrảnh) / Δtổng * 100,
 * với rảnh = idle + iowait. Lần gọi đầu tiên tính trung bình từ lúc bật máy.
 * Trả -1 nếu không đọc được (vd chạy trên macOS).
 */
int sysinfo_cpu_percent(const char *path, CpuSample *prev)
{
    FILE *f = fopen(path, "r");
    if (f == NULL)
        return -1;
    unsigned long long user, nice, sys, idle, iowait, irq, softirq, steal = 0;
    int n = fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu",
                   &user, &nice, &sys, &idle, &iowait, &irq, &softirq, &steal);
    fclose(f);
    if (n < 7)
        return -1;

    unsigned long long idle_all = idle + iowait;
    unsigned long long total = user + nice + sys + idle_all + irq + softirq + steal;
    unsigned long long d_total = total - prev->total;
    unsigned long long d_idle = idle_all - prev->idle;
    prev->total = total;
    prev->idle = idle_all;

    if (d_total == 0)
        return 0;
    return clamp_percent((long long)((d_total - d_idle) * 100 / d_total));
}

/*
 * % RAM đang dùng, đọc từ /proc/meminfo (chỉ có trên Linux):
 *     % RAM = (MemTotal - MemAvailable) / MemTotal * 100
 * MemAvailable là lượng RAM còn dùng được (tính cả cache có thể giải phóng),
 * nên phản ánh đúng hơn MemFree. Trả -1 nếu không đọc được.
 */
int sysinfo_ram_percent(const char *path)
{
    FILE *f = fopen(path, "r");
    if (f == NULL)
        return -1;

    long long total = -1, avail = -1, value;
    char key[64];
    /* Mỗi dòng dạng "MemTotal:       16318756 kB" */
    while (fscanf(f, "%63s %lld %*[^\n]", key, &value) == 2) {
        if (strcmp(key, "MemTotal:") == 0)
            total = value;
        else if (strcmp(key, "MemAvailable:") == 0)
            avail = value;
    }
    fclose(f);

    if (total <= 0 || avail < 0)
        return -1;
    return clamp_percent((total - avail) * 100 / total);
}

