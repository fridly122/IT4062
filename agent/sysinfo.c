/*
 * agent/sysinfo.c - Đọc % CPU và % RAM của máy
 *
 * Linux: đọc /proc/stat và /proc/meminfo. Đường dẫn file được truyền vào (thay vì
 * viết cứng) để unit test dùng được file giả, kiểm tra cả trên macOS.
 * macOS: không có /proc, dùng API Mach của kernel (đúng số liệu Activity Monitor hiển thị).
 */

#include <stdio.h>
#include <string.h>

#ifdef __APPLE__
#include <mach/mach.h>
#include <sys/sysctl.h>
#endif

#include "sysinfo.h"

/* Giới hạn giá trị vào 0..100 (giao thức chỉ nhận phần trăm hợp lệ) */
static int clamp_percent(long long v)
{
    return v < 0 ? 0 : v > 100 ? 100 : (int)v;
}

/*
 * % CPU từ 2 lần đọc liên tiếp. total, idle là tổng thời gian CPU và thời gian rảnh
 * (đơn vị tick) tính từ lúc bật máy:  % CPU = (Δtổng - Δrảnh) / Δtổng * 100.
 * Lần đầu (*prev = {0,0}) cho trung bình từ lúc bật máy.
 */
int cpu_from_ticks(unsigned long long total, unsigned long long idle, CpuSample *prev)
{
    unsigned long long d_total = total - prev->total;
    unsigned long long d_idle = idle - prev->idle;
    prev->total = total;
    prev->idle = idle;
    if (d_total == 0)
        return 0;
    return clamp_percent((long long)((d_total - d_idle) * 100 / d_total));
}

int ram_from_bytes(long long used, long long total)
{
    if (total <= 0)
        return -1;
    return clamp_percent(used * 100 / total);
}

int mem_from_bytes(long long used, long long total, MemInfo *mem)
{
    int pct = ram_from_bytes(used, total);
    if (pct >= 0 && mem != NULL) {
        if (used < 0)
            used = 0;
        if (used > total)
            used = total;
        mem->used_mb = used / (1024 * 1024);
        mem->total_mb = total / (1024 * 1024);
    }
    return pct;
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
    return cpu_from_ticks(total, idle_all, prev);
}

/*
 * % RAM đang dùng, đọc từ /proc/meminfo (chỉ có trên Linux):
 *     % RAM = (MemTotal - MemAvailable) / MemTotal * 100
 * MemAvailable là lượng RAM còn dùng được (tính cả cache có thể giải phóng),
 * nên phản ánh đúng hơn MemFree. Trả -1 nếu không đọc được.
 */
int sysinfo_ram_percent(const char *path)
{
    return sysinfo_mem_file(path, NULL);
}

int sysinfo_mem_file(const char *path, MemInfo *mem)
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
    return mem_from_bytes((total - avail) * 1024, total * 1024, mem);    /* kB -> byte */
}

#ifdef __APPLE__
/*
 * macOS - % CPU: host_statistics(HOST_CPU_LOAD_INFO) trả tổng số tick của mọi nhân
 * theo 4 trạng thái user, system, idle, nice (tích luỹ từ lúc bật máy, giống /proc/stat).
 */
static int mac_cpu(CpuSample *prev)
{
    host_cpu_load_info_data_t info;
    mach_msg_type_number_t count = HOST_CPU_LOAD_INFO_COUNT;
    if (host_statistics(mach_host_self(), HOST_CPU_LOAD_INFO, (host_info_t)&info, &count) !=
        KERN_SUCCESS)
        return -1;
    unsigned long long idle = info.cpu_ticks[CPU_STATE_IDLE];
    unsigned long long total = idle + info.cpu_ticks[CPU_STATE_USER] +
                               info.cpu_ticks[CPU_STATE_SYSTEM] + info.cpu_ticks[CPU_STATE_NICE];
    return cpu_from_ticks(total, idle, prev);
}

/*
 * macOS - % RAM: tính "Memory Used" giống Activity Monitor:
 *   used = App Memory (internal - purgeable) + Wired + Compressed   (số trang x kích thước trang)
 * Tổng RAM lấy bằng sysctl hw.memsize.
 */
static int mac_ram(MemInfo *mem)
{
    vm_statistics64_data_t vm;
    mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
    if (host_statistics64(mach_host_self(), HOST_VM_INFO64, (host_info64_t)&vm, &count) !=
        KERN_SUCCESS)
        return -1;
    long long total = 0;
    size_t len = sizeof(total);
    if (sysctlbyname("hw.memsize", &total, &len, NULL, 0) < 0)
        return -1;
    long long pages = (long long)vm.internal_page_count - vm.purgeable_count +
                      vm.wire_count + vm.compressor_page_count;
    return mem_from_bytes(pages * (long long)vm_kernel_page_size, total, mem);
}
#endif

int sysinfo_cpu(CpuSample *prev)
{
#ifdef __APPLE__
    return mac_cpu(prev);
#else
    return sysinfo_cpu_percent(PROC_STAT, prev);
#endif
}

int sysinfo_mem(MemInfo *mem)
{
#ifdef __APPLE__
    return mac_ram(mem);
#else
    return sysinfo_mem_file(PROC_MEMINFO, mem);
#endif
}

int sysinfo_ram(void)
{
    return sysinfo_mem(NULL);
}

