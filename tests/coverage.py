#!/usr/bin/env python3
"""
tests/coverage.py - Đo độ phủ code (line coverage) bằng gcov. Chạy: make coverage

1. Build lại server, agent, admin, web và các unit test với cờ --coverage vào build/coverage/
   (mỗi file .c biên dịch riêng thành .o để gcov tìm được file .gcno/.gcda).
2. Chạy unit test (tests/test_*.c), rồi kiểm thử tích hợp và hệ thống
   (tests/integration_test.py, tests/system_test.py, tests/web_test.py)
   dùng chính các file chạy vừa build (biến môi trường IT4062_BIN).
3. Gọi gcov cho từng file, gộp kết quả (1 dòng được tính là đã chạy nếu chạy ở bất kỳ
   chương trình nào) và in 2 bảng:
     - Unit test: chỉ tính các unit test, trên các module (không gồm 4 file main.c).
     - Tổng: unit test + kiểm thử tích hợp, trên toàn bộ code C của project.
Trả mã 1 nếu 1 trong 2 con số dưới MIN_COVERAGE.

Dùng được với clang (macOS, gcov = llvm-cov gcov) và gcc (Linux). Đổi trình biên dịch:
    CC=gcc-16 GCOV=gcov-16 make coverage
"""

import glob
import os
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, "build", "coverage")
CC = os.environ.get("CC", "cc")
GCOV = os.environ.get("GCOV", "gcov")
MIN_COVERAGE = 90.0
CFLAGS = ["-g", "-O0", "--coverage", "-DCOVERAGE", "-Wall", "-Wextra", "-Icommon"]

MAINS = ["server/main.c", "agent/main.c", "admin/main.c", "web/main.c"]


def srcs(pattern):
    return sorted(glob.glob(pattern, root_dir=ROOT))


COMMON = srcs("common/*.c")
SERVER_LIB = [f for f in srcs("server/*.c") if f not in MAINS]
WEB_LIB = [f for f in srcs("web/*.c") if f not in MAINS]

# (tên chương trình, file .c, cờ thêm, là unit test?). bin/web dùng thread: thêm -pthread
PROGRAMS = [
    ("server", srcs("server/*.c") + COMMON, [], False),
    ("agent", srcs("agent/*.c") + COMMON, [], False),
    ("admin", srcs("admin/*.c") + COMMON, [], False),
    ("web", srcs("web/*.c") + COMMON, ["-pthread"], False),
    ("test_stream", ["tests/test_stream.c"] + COMMON, [], True),
    ("test_common", ["tests/test_common.c"] + COMMON, ["-Itests"], True),
    ("test_server", ["tests/test_server.c"] + SERVER_LIB + COMMON, ["-Iserver", "-Itests"], True),
    ("test_agent", ["tests/test_agent.c"] + COMMON, ["-Iagent", "-Itests"], True),
    ("test_web", ["tests/test_web.c"] + WEB_LIB + COMMON, ["-Iweb", "-Itests"], True),
]


def run(cmd, **kw):
    r = subprocess.run(cmd, cwd=kw.pop("cwd", ROOT), **kw)
    if r.returncode != 0:
        print("LOI khi chay: " + " ".join(cmd))
        sys.exit(1)


def build():
    shutil.rmtree(BUILD, ignore_errors=True)
    os.makedirs(os.path.join(BUILD, "bin"))
    for name, files, extra, _ in PROGRAMS:
        objs = []
        for src in files:
            obj = os.path.join(BUILD, "obj", name, src[:-2] + ".o")
            os.makedirs(os.path.dirname(obj), exist_ok=True)
            # Đường dẫn tuyệt đối: gcov (chạy ở thư mục tạm) mới tìm thấy file nguồn
            run([CC] + CFLAGS + extra + ["-c", os.path.join(ROOT, src), "-o", obj])
            objs.append(obj)
        link = ["-pthread"] if "-pthread" in extra else []
        run([CC, "--coverage"] + link + ["-o", os.path.join(BUILD, "bin", name)] + objs)
    # bin/web tìm giao diện ở ../web/index.html (cạnh thư mục chứa file chạy)
    os.makedirs(os.path.join(BUILD, "web"))
    shutil.copy(os.path.join(ROOT, "web", "index.html"), os.path.join(BUILD, "web"))
    print("Da build ban do coverage vao build/coverage/")


def parse_gcov(text):
    """Đọc output của "gcov -t" (có thể gồm nhiều file nối nhau).
    Trả {đường dẫn nguồn: {số dòng: đã chạy?}}"""
    result, lines = {}, None
    for raw in text.splitlines():
        parts = raw.split(":", 2)
        if len(parts) < 3:
            continue
        count, lineno = parts[0].strip(), parts[1].strip()
        if lineno == "0":
            if parts[2].startswith("Source:"):     # Bắt đầu 1 file mới
                lines = result.setdefault(parts[2][len("Source:"):].strip(), {})
            continue
        if lines is None or count == "-":
            continue                # Dòng không sinh mã (chú thích, khai báo...)
        c = count.rstrip("*")
        lines[int(lineno)] = c.isdigit() and int(c) > 0     # "#####" = chưa chạy
    return result


def collect(unit_only):
    """Gộp coverage của các chương trình. Trả {file tương đối: {dòng: đã chạy?}}"""
    merged = {}
    for name, files, _, is_unit in PROGRAMS:
        if unit_only and not is_unit:
            continue
        for src in files:
            objdir = os.path.join(BUILD, "obj", name, os.path.dirname(src))
            # -t: in kết quả ra stdout thay vì tạo file .gcov
            r = subprocess.run([GCOV, "-t", "-o", objdir, src], cwd=ROOT,
                               capture_output=True, text=True, errors="replace")
            for source, lines in parse_gcov(r.stdout).items():
                rel = os.path.relpath(os.path.realpath(os.path.join(ROOT, source)),
                                      os.path.realpath(ROOT))
                if not rel.endswith(".c") or rel.split(os.sep)[0] not in (
                        "common", "server", "agent", "admin", "web"):
                    continue
                dst = merged.setdefault(rel, {})
                for ln, ex in lines.items():
                    dst[ln] = dst.get(ln, False) or ex
    return merged


def report(title, merged, exclude=()):
    print("\n" + title)
    print("%-22s %7s %7s %7s" % ("File", "Dong", "Da chay", "%"))
    print("-" * 46)
    tot = cov = 0
    missing = {}
    for f in sorted(merged):
        if f in exclude:
            continue
        lines = merged[f]
        n, c = len(lines), sum(1 for v in lines.values() if v)
        tot, cov = tot + n, cov + c
        missing[f] = sorted(ln for ln, v in lines.items() if not v)
        print("%-22s %7d %7d %6.1f%%" % (f, n, c, 100.0 * c / n if n else 100))
    pct = 100.0 * cov / tot if tot else 0
    print("-" * 46)
    print("%-22s %7d %7d %6.1f%%" % ("TONG", tot, cov, pct))
    return pct, missing


def ranges(nums):
    """[1,2,3,7,9,10] -> "1-3,7,9-10" """
    out, i = [], 0
    while i < len(nums):
        j = i
        while j + 1 < len(nums) and nums[j + 1] == nums[j] + 1:
            j += 1
        out.append(str(nums[i]) if i == j else "%d-%d" % (nums[i], nums[j]))
        i = j + 1
    return ",".join(out)


def main():
    build()
    env = dict(os.environ, IT4062_BIN=os.path.join(BUILD, "bin"))

    print("\n=== Unit test ===")
    for name, _, _, is_unit in PROGRAMS:
        if is_unit:
            run([os.path.join(BUILD, "bin", name)], env=env)
    unit = collect(unit_only=True)

    print("\n=== Kiem thu tich hop ===")
    run([sys.executable, "tests/integration_test.py"], env=env)
    print("\n=== Kiem thu he thong ===")
    run([sys.executable, "tests/system_test.py"], env=env)
    print("\n=== Kiem thu giao dien web ===")
    run([sys.executable, "tests/web_test.py"], env=env)
    total = collect(unit_only=False)

    unit_pct, _ = report("Coverage UNIT TEST (cac module, khong gom main.c)", unit, exclude=MAINS)
    total_pct, missing = report("Coverage TONG (unit test + kiem thu tich hop, toan bo code)", total)

    print("\nCac dong chua chay (de bo sung test):")
    for f, nums in missing.items():
        if nums:
            print("  %s: %s" % (f, ranges(nums)))

    ok = unit_pct >= MIN_COVERAGE and total_pct >= MIN_COVERAGE
    print("\nUnit test: %.1f%%, tong: %.1f%% (yeu cau >= %.0f%%) -> %s" %
          (unit_pct, total_pct, MIN_COVERAGE, "DAT" if ok else "CHUA DAT"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
