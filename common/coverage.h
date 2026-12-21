/*
 * common/coverage.h - Hỗ trợ đo coverage (chỉ dùng khi build bằng "make coverage")
 *
 * gcov chỉ ghi số liệu khi chương trình kết thúc bình thường (exit/return từ main).
 * Tiến trình con tạo bằng fork() rồi gọi exec...() hoặc _exit() sẽ không ghi gì,
 * nên các dòng chạy trong tiến trình con bị tính là "chưa chạy".
 * COV_FLUSH() ghi số liệu ngay (gọi trước exec/_exit trong tiến trình con).
 * Build bình thường (không có -DCOVERAGE): COV_FLUSH() không làm gì.
 */

#ifndef COVERAGE_H
#define COVERAGE_H

#ifdef COVERAGE
void __gcov_dump(void);         /* Có sẵn trong thư viện gcov của gcc và clang */
#define COV_FLUSH() __gcov_dump()
#else
#define COV_FLUSH() ((void)0)
#endif

#endif /* COVERAGE_H */
