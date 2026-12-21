/*
 * agent/sysinfo.h - Đọc % CPU và % RAM của máy (Linux, từ /proc)
 */

#ifndef SYSINFO_H
#define SYSINFO_H

#define PROC_STAT    "/proc/stat"
#define PROC_MEMINFO "/proc/meminfo"

/* Tổng thời gian CPU và thời gian rảnh ở lần đọc trước, để tính hiệu số */
typedef struct {
    unsigned long long total;
    unsigned long long idle;
} CpuSample;

/* % CPU đang dùng (0..100) tính từ file dạng /proc/stat, so với lần đọc trước
 * lưu trong *prev (rồi cập nhật *prev). Lần đầu ({0,0}) cho trung bình từ lúc bật máy.
 * Trả -1 nếu không đọc được file (vd macOS) hoặc sai định dạng. */
int sysinfo_cpu_percent(const char *path, CpuSample *prev);

/* % RAM đang dùng (0..100) từ file dạng /proc/meminfo:
 * (MemTotal - MemAvailable) / MemTotal * 100. Trả -1 nếu không đọc được. */
int sysinfo_ram_percent(const char *path);

#endif /* SYSINFO_H */
