/*
 * agent/sysinfo.h - Đọc % CPU và % RAM của máy
 *   Linux: từ file /proc/stat, /proc/meminfo
 *   macOS: không có /proc, hỏi thẳng kernel qua API Mach (host_statistics)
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

/* Agent gọi 2 hàm này: tự chọn cách đọc theo hệ điều hành (Linux: /proc, macOS: Mach).
 * Trả -1 nếu hệ điều hành không hỗ trợ. */
int sysinfo_cpu(CpuSample *prev);
int sysinfo_ram(void);

/* Phần tính toán dùng chung (tách riêng để unit test với số cố định):
 * cpu_from_ticks: % CPU từ tổng thời gian CPU và thời gian rảnh (tích luỹ từ lúc bật máy),
 *                 so với lần trước trong *prev rồi cập nhật *prev.
 * ram_from_bytes: % RAM = used / total * 100. Trả -1 nếu total <= 0. */
int cpu_from_ticks(unsigned long long total, unsigned long long idle, CpuSample *prev);
int ram_from_bytes(long long used, long long total);

#endif /* SYSINFO_H */
