#!/usr/bin/env python3
"""
tests/integration_test.py - Kiểm thử tích hợp cho server (chạy: make itest)

Script tự bật bin/server trên 1 port trống (trong thư mục tạm, kèm file tài khoản riêng),
rồi đóng vai agent và admin qua socket để kiểm tra giao thức (docs/protocol.md):
  - lệnh cơ bản: HELLO, HEARTBEAT, LOGIN, LOGOUT, LIST_AGENTS (nhiều dòng), QUIT
  - lệnh điều khiển: NOTIFY, PS, POWER, EXEC -> JOB/OUT/END -> 130 RESULT
  - các lỗi: 305, 306, 307, 308, 502, agent mất kết nối giữa job...

Agent ở đây là agent GIẢ LẬP (FakeAgent): tự trả lời JOB theo kịch bản của từng test,
nên kiểm thử được server độc lập với agent thật. Sau đó chạy 2 agent THẬT (bin/agent):
real01 có --allow-exec, real02 mặc định, để kiểm tra agent thực hiện JOB đúng giao thức
(NOTIFY, PS, POWER giả lập, EXEC: 307 / exit code / cắt 200 dòng / kill sau 5 giây).

Chỉ dùng thư viện chuẩn của Python 3. In PASS/FAIL từng trường hợp, trả mã 1 nếu có FAIL.
"""

import base64
import os
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
# Thư mục chứa file chạy; "make coverage" đổi sang build/coverage/bin
BIN = os.environ.get("IT4062_BIN", os.path.join(ROOT, "bin"))
TIMEOUT = 3          # Giây chờ 1 dòng phản hồi bình thường
JOB_TIMEOUT = 10     # Phải khớp JOB_TIMEOUT trong common/protocol.h
MAX_JOB_LINES = 200  # Phải khớp MAX_JOB_LINES trong common/protocol.h
EXEC_TIMEOUT = 5     # Phải khớp EXEC_TIMEOUT trong common/protocol.h

results = []


def check(name, ok, detail=""):
    results.append(ok)
    print(("PASS" if ok else "FAIL") + "  " + name + ("" if ok else "   -> " + detail))


def stop(proc, timeout=5):
    """Gửi SIGINT (Ctrl+C) rồi chờ tiến trình thoát; quá lâu thì kill."""
    if proc.poll() is None:
        proc.send_signal(signal.SIGINT)
    try:
        return proc.wait(timeout)
    except subprocess.TimeoutExpired:
        proc.kill()
        return proc.wait()


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


class Conn:
    """1 kết nối TCP tới server, gửi/nhận theo dòng "\\r\\n"."""

    def __init__(self, port):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=TIMEOUT)
        self.buf = b""

    def send(self, line):
        self.sock.sendall(line.encode() + b"\r\n")

    def recv(self, timeout=TIMEOUT):
        """Trả 1 dòng (không có \\r\\n); None nếu server đóng kết nối; "(timeout)" nếu hết giờ."""
        self.sock.settimeout(timeout)
        try:
            while b"\r\n" not in self.buf:
                data = self.sock.recv(4096)
                if not data:
                    return None
                self.buf += data
        except socket.timeout:
            return "(timeout)"
        line, self.buf = self.buf.split(b"\r\n", 1)
        return line.decode(errors="replace")

    def req(self, line, timeout=TIMEOUT):
        self.send(line)
        return self.recv(timeout)

    def recv_multi(self, timeout=TIMEOUT):
        """Đọc phản hồi nhiều dòng: trả (dòng đầu, [n dòng dữ liệu])."""
        head = self.recv(timeout)
        if head is None or head == "(timeout)":
            return head, []
        parts = head.split(" ")
        lines = []
        if len(parts) == 3 and parts[0] in ("120", "130"):
            for _ in range(int(parts[2])):
                lines.append(self.recv())
        return head, lines

    def close(self):
        self.sock.close()


class FakeAgent(Conn):
    """Agent giả lập: HELLO rồi trả lời JOB theo ý test."""

    def __init__(self, port, hostname):
        super().__init__(port)
        self.hostname = hostname
        self.hello_reply = self.req("HELLO AGENT %s 10.0.0.%d" % (hostname, len(hostname)))

    def heartbeat(self, cpu, ram, mem=None):
        """mem: (MB đã dùng, MB tổng) cho trường tuỳ chọn mem=, hoặc None"""
        extra = " mem=%d/%d" % mem if mem else ""
        self.send("HEARTBEAT %s cpu=%d ram=%d%s" % (self.hostname, cpu, ram, extra))

    def get_job(self):
        """Đọc 1 dòng JOB, trả (id, phần còn lại sau id) hoặc (None, dòng)."""
        line = self.recv()
        if line and line.startswith("JOB "):
            _, job_id, rest = line.split(" ", 2)
            return job_id, rest
        return None, line

    def reply(self, job_id, outputs, code="100 OK"):
        for out in outputs:
            self.send(("OUT %s %s" % (job_id, out)) if out else ("OUT %s" % job_id))
        self.send("END %s %s" % (job_id, code))


def admin(port, login=True):
    a = Conn(port)
    if login:
        a.req("LOGIN admin 123456")
    return a


def main():
    if not os.path.exists(os.path.join(BIN, "server")):
        print("Chua build: chay 'make' truoc")
        return 1

    tmp = tempfile.mkdtemp(prefix="itest-")
    with open(os.path.join(tmp, "accounts.txt"), "w") as f:
        f.write("admin 123456\ngv01 matkhau\n")
    port = free_port()
    server = subprocess.Popen([os.path.join(BIN, "server"), str(port), "accounts.txt"],
                              cwd=tmp, stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
    real_agents = []
    try:
        # Chờ server mở port
        for _ in range(50):
            try:
                socket.create_connection(("127.0.0.1", port), timeout=0.2).close()
                break
            except OSError:
                time.sleep(0.1)

        run_tests(port)

        # Agent thật: real01 cho phép EXEC, real02 mặc định.
        # real01 dùng "localhost" (tên, không phải IP) để kiểm tra getaddrinfo.
        agent_bin = os.path.join(BIN, "agent")
        for args in (["--allow-exec", "--no-popup", "localhost", str(port), "real01"],
                     ["--no-popup", "--recv-dir", os.path.join(tmp, "nhan"), "127.0.0.1",
                      str(port), "real02"]):
            real_agents.append(subprocess.Popen([agent_bin] + args, stdout=subprocess.DEVNULL,
                                                stderr=subprocess.STDOUT))
        wait_agents(port, ["real01", "real02"])
        run_real_agent_tests(port)
        run_put_tests(port, os.path.join(tmp, "nhan"))

        check("server van chay sau toan bo test", server.poll() is None, "server da thoat")
    finally:
        # Tắt bằng Ctrl+C (SIGINT) như người dùng: chương trình thoát gọn
        # (và khi đo coverage, gcov chỉ ghi số liệu khi chương trình thoát bình thường)
        for p in real_agents:
            stop(p)
        stop(server)
        log = open(os.path.join(tmp, "server.log")).read() if os.path.exists(
            os.path.join(tmp, "server.log")) else ""
        shutil.rmtree(tmp, ignore_errors=True)

    check("server.log khong chua mat khau", "123456" not in log and "matkhau" not in log)
    check("server.log ghi day du cau lenh EXEC", "EXEC pc01 ls -la /tmp" in log)

    failed = results.count(False)
    print("\n%d/%d PASS" % (len(results) - failed, len(results)))
    return 1 if failed else 0


def job(a, line, timeout=TIMEOUT):
    """Gửi 1 lệnh điều khiển, trả (dòng đầu, các dòng output)."""
    a.send(line)
    return a.recv_multi(timeout)


def wait_agents(port, hosts, limit=5):
    """Chờ tới khi các agent thật đã đăng ký và gửi heartbeat (bản build coverage khởi động chậm hơn)"""
    a = admin(port)
    t = time.time()
    while time.time() - t < limit:
        a.send("LIST_AGENTS")
        _, lines = a.recv_multi()
        ready = [l.split(" ")[0] for l in lines if l.split(" ")[1:3] != ["online", "-"]
                 and " online " in l]
        if all(h in ready for h in hosts):
            break
        time.sleep(0.1)
    a.close()


def run_real_agent_tests(port):
    a = admin(port)
    a.send("LIST_AGENTS")
    head, lines = a.recv_multi()
    for host in ("real01", "real02"):
        row = [l for l in lines if l.startswith(host + " ")]
        check("agent that %s dang ky + heartbeat, online" % host,
              bool(row) and row[0].split(" ")[1] == "online" and row[0].split(" ")[2] != "-",
              repr(row))

    head, out = job(a, "NOTIFY real02 Het gio, luu bai nhe")
    check("agent that: NOTIFY -> 130 RESULT 1 'da hien thong bao'",
          head == "130 RESULT 1" and out == ["da hien thong bao"], repr((head, out)))

    head, out = job(a, "PS real02", EXEC_TIMEOUT + 2)
    check("agent that: PS -> bang tien trinh co tieu de PID, toi da 51 dong",
          head.startswith("130 RESULT") and out and "PID" in out[0] and 2 <= len(out) <= 51,
          repr((head, out[:2])))

    head, out = job(a, "POWER real02 reboot")
    check("agent that: POWER mac dinh chi gia lap",
          head == "130 RESULT 1" and out == ["SIMULATED reboot"], repr((head, out)))

    a.send("EXEC real02 ls")
    check("agent that: EXEC khi khong co --allow-exec -> 307 FORBIDDEN",
          a.recv() == "307 FORBIDDEN")

    head, out = job(a, "EXEC real01 echo hi; echo loi >&2; exit 3")
    check("agent that: EXEC lay ca stdout + stderr va exit code",
          head == "130 RESULT 3" and out == ["hi", "loi", "[exit code 3]"], repr((head, out)))

    head, out = job(a, "EXEC real01 printf 'a\\tb'")  # \t do printf tạo ra, không gửi TAB thật
    check("agent that: ky tu dieu khien (tab) trong output -> dau cach",
          out == ["a b", "[exit code 0]"], repr(out))

    head, out = job(a, "EXEC real01 seq 1 500")
    check("agent that: output dai bi cat, tong <= 200 dong, van co dong exit code",
          head == "130 RESULT %d" % MAX_JOB_LINES and out[-2] == "... (output bi cat)"
          and out[-1] == "[exit code 0]" and out[0] == "1", repr((head, out[-3:])))

    head, out = job(a, "EXEC real01 head -c 3000 /dev/zero | tr '\\0' x")
    check("agent that: dong output qua dai bi cat cho vua MAX_LINE",
          head == "130 RESULT 2" and 900 < len(out[0]) < 1024 and set(out[0]) == {"x"},
          repr((head, len(out[0]) if out else 0)))

    t = time.time()
    head, out = job(a, "EXEC real01 sleep 30", EXEC_TIMEOUT + 3)
    took = time.time() - t
    check("agent that: lenh chay qua %ds bi kill" % EXEC_TIMEOUT,
          out == ["[killed after %ds]" % EXEC_TIMEOUT] and EXEC_TIMEOUT - 0.5 < took < EXEC_TIMEOUT + 2,
          "%r sau %.1fs" % (out, took))

    # KILL: tiến trình thật do test tạo ra (agent không cần --allow-exec)
    victim = subprocess.Popen(["sleep", "60"])
    head, out = job(a, "KILL real02 %d" % victim.pid, 5)
    victim.wait(3)
    check("agent that: KILL -> SIGTERM, tien trinh that su ket thuc",
          head == "130 RESULT 1" and out[0] == "da ket thuc pid %d (sleep) bang SIGTERM" % victim.pid
          and victim.returncode == -signal.SIGTERM, repr((head, out, victim.returncode)))
    a.send("KILL real02 %d" % victim.pid)
    check("agent that: KILL pid da ket thuc -> 309 NO_SUCH_PROCESS", a.recv(5) == "309 NO_SUCH_PROCESS")

    a.send("LIST_AGENTS")
    head, lines = a.recv_multi()
    row = [l for l in lines if l.startswith("real01 ")]
    check("agent that: van online sau job chay lau",
          bool(row) and row[0].split(" ")[1] == "online", repr(row))
    a.close()


def put_file(a, host, name, data, chunk=600, crc=None):
    """Gửi file qua PUT/DATA/EOF như admin, trả (dòng 140, dòng đầu kết quả, output)."""
    ready = a.req("PUT %s %s %d" % (host, name, len(data)))
    if ready != "140 READY":
        return ready, None, []
    for i in range(0, len(data), chunk):
        a.send("DATA " + base64.b64encode(data[i:i + chunk]).decode())
    a.send("EOF %08x" % (zlib.crc32(data) if crc is None else crc))
    head, out = a.recv_multi(10)
    return ready, head, out


def run_put_tests(port, recv_dir):
    a = admin(port)
    data = os.urandom(300000)                   # ~300 KB nhị phân ngẫu nhiên, 500 dòng DATA
    ready, head, out = put_file(a, "real02", "de-thi.bin", data)
    path = os.path.join(recv_dir, "de-thi.bin")
    check("agent that: PUT 300 KB -> 140 READY, 130 RESULT 'da luu ...'",
          ready == "140 READY" and head == "130 RESULT 1" and out[0].startswith("da luu ") and
          "(300000 bytes, crc32 %08x)" % zlib.crc32(data) in out[0], repr((ready, head, out)))
    check("agent that: file nhan duoc giong het file gui (tu tao thu muc --recv-dir)",
          os.path.exists(path) and open(path, "rb").read() == data)

    ready, head, out = put_file(a, "real02", "rong.txt", b"")
    check("agent that: PUT file 0 byte", head == "130 RESULT 1" and
          os.path.getsize(os.path.join(recv_dir, "rong.txt")) == 0, repr((head, out)))

    ready, head, out = put_file(a, "real02", "hong.txt", b"noi dung", crc=0xdeadbeef)
    check("agent that: CRC sai -> 201, khong luu file, khong de lai file tam",
          head == "201 BAD_SYNTAX" and not os.path.exists(os.path.join(recv_dir, "hong.txt")) and
          [f for f in os.listdir(recv_dir) if f.endswith(".part")] == [], repr((head, os.listdir(recv_dir))))

    # Ghi đè file đã có
    ready, head, out = put_file(a, "real02", "de-thi.bin", b"ban moi\n")
    check("agent that: PUT trung ten -> ghi de", head == "130 RESULT 1" and
          open(path, "rb").read() == b"ban moi\n", repr((head, out)))

    check("PUT ten file co '/' -> 201", a.req("PUT real02 ../../x 1") == "201 BAD_SYNTAX")
    check("PUT qua 10 MB -> 201", a.req("PUT real02 big.bin 10485761") == "201 BAD_SYNTAX")

    # Admin ngắt giữa chừng: agent bỏ file dở khi hết hạn, server vẫn chạy bình thường
    b = admin(port)
    b.req("PUT real02 do-dang.bin 1000")
    b.send("DATA " + base64.b64encode(b"x" * 300).decode())
    b.close()
    time.sleep(0.3)
    check("admin ngat khi dang PUT -> may van nhan lenh khac binh thuong",
          job(a, "NOTIFY real02 tiep tuc")[0] == "130 RESULT 1")
    a.close()


def run_tests(port):
    # ---------- Lệnh cơ bản ----------
    pc01 = FakeAgent(port, "pc01")
    check("HELLO -> 100 OK", pc01.hello_reply == "100 OK", repr(pc01.hello_reply))
    pc01.heartbeat(23, 61, mem=(10000, 16384))
    pc02 = FakeAgent(port, "pc02")
    pc02.req("QUIT")                                  # pc02 thành offline
    pc02.close()

    a = admin(port, login=False)
    check("LIST khi chua dang nhap -> 300", a.req("LIST_AGENTS") == "300 NOT_LOGGED_IN")
    check("LOGIN sai -> 301", a.req("LOGIN admin sai") == "301 WRONG_PASS")
    check("LOGIN tai khoan thu 2 trong file -> 110", a.req("LOGIN gv01 matkhau") == "110 LOGIN_OK gv01")
    a.send("LIST_AGENTS")
    head, lines = a.recv_multi()
    check("LIST_AGENTS -> 120 LIST 2 + 2 dong", head == "120 LIST 2" and len(lines) == 2,
          repr((head, lines)))
    rows = {l.split(" ")[0]: l.split(" ") for l in lines if l}
    check("dong LIST: pc01 online 23 61 <ip> <giay>",
          rows.get("pc01", [])[:5] == ["pc01", "online", "23", "61", "10.0.0.4"], repr(rows.get("pc01")))
    check("dong LIST: 2 cot cuoi RAM da dung / tong (MB)",
          rows.get("pc01", [])[6:8] == ["10000", "16384"], repr(rows.get("pc01")))
    check("dong LIST: pc02 offline - -, mem - -", rows.get("pc02", [])[:4] == ["pc02", "offline", "-", "-"]
          and rows.get("pc02", [])[6:8] == ["-", "-"], repr(rows.get("pc02")))
    check("dong LIST: cot 9 la canh bao, '-' khi binh thuong / offline",
          rows.get("pc01", [])[8:] == ["-"] and rows.get("pc02", [])[8:] == ["-"], repr(rows))
    check("LIST_AGENTS co tham so thua -> 201", a.req("LIST_AGENTS x") == "201 BAD_SYNTAX")

    # ---------- Cảnh báo vượt ngưỡng (mặc định 90%, 2 heartbeat liên tiếp) ----------
    hot = FakeAgent(port, "hot01")
    hot.heartbeat(95, 20)
    time.sleep(0.1)                     # HEARTBEAT không có phản hồi: chờ server xử lý xong
    a.send("LIST_AGENTS")
    _, lines = a.recv_multi()
    row = [l.split(" ") for l in lines if l.startswith("hot01 ")]
    check("canh bao: vuot nguong 1 lan -> chua bao", row and row[0][8] == "-", repr(row))
    hot.heartbeat(97, 93)
    time.sleep(0.1)
    a.send("LIST_AGENTS")
    _, lines = a.recv_multi()
    row = [l.split(" ") for l in lines if l.startswith("hot01 ")]
    check("canh bao: CPU vuot nguong 2 lan lien tiep -> cot canh bao 'cpu'",
          row and row[0][8] == "cpu", repr(row))
    hot.heartbeat(50, 96)
    time.sleep(0.1)
    a.send("ALERTS")
    head, lines = a.recv_multi()
    check("ALERTS -> 120 LIST 3, moi nhat truoc: RAM bat, CPU tat, CPU bat",
          head == "120 LIST 3" and [l.split(" ")[1:] for l in lines] ==
          [["hot01", "ram", "on", "96", "90"], ["hot01", "cpu", "off", "50", "90"],
           ["hot01", "cpu", "on", "97", "90"]] and
          all(l.split(" ")[0].isdigit() for l in lines), repr((head, lines)))
    a.send("LIST_AGENTS")
    _, lines = a.recv_multi()
    row = [l.split(" ") for l in lines if l.startswith("hot01 ")]
    check("canh bao: CPU xuong 50% -> chi con 'ram'", row and row[0][8] == "ram", repr(row))
    hot.req("QUIT")
    hot.close()
    b = admin(port, login=False)
    check("ALERTS khi chua dang nhap -> 300", b.req("ALERTS") == "300 NOT_LOGGED_IN")
    b.close()

    # ---------- Lỗi chung của lệnh điều khiển ----------
    n = Conn(port)
    check("NOTIFY khi chua dang nhap -> 300", n.req("NOTIFY pc01 hi") == "300 NOT_LOGGED_IN")
    n.close()
    check("NOTIFY may chua biet -> 305", a.req("NOTIFY pc99 hi") == "305 AGENT_NOT_FOUND")
    check("NOTIFY may offline -> 306", a.req("NOTIFY pc02 hi") == "306 AGENT_OFFLINE")
    check("NOTIFY thieu noi dung -> 201", a.req("NOTIFY pc01") == "201 BAD_SYNTAX")
    check("NOTIFY noi dung co tab -> 201", a.req("NOTIFY pc01 a\tb") == "201 BAD_SYNTAX")
    check("NOTIFY hostname sai -> 201", a.req("NOTIFY pc/01 hi") == "201 BAD_SYNTAX")
    check("PS co tham so thua -> 201", a.req("PS pc01 x") == "201 BAD_SYNTAX")
    check("POWER tham so la -> 201", a.req("POWER pc01 explode") == "201 BAD_SYNTAX")
    check("EXEC thieu cau lenh -> 201", a.req("EXEC pc01") == "201 BAD_SYNTAX")
    check("NOTIFY qua dai (dong JOB vuot MAX_LINE) -> 201",
          a.req("NOTIFY pc01 " + "x" * 1005) == "201 BAD_SYNTAX")
    check("OUT tu ket noi khong phai agent -> 303", a.req("OUT 1 hello") == "303 NOT_REGISTERED")

    # ---------- NOTIFY: nội dung nhiều từ, giữ nguyên dấu cách ----------
    text = "Het gio  thuc hanh, vui long luu bai: a b c d e f g h i j"
    a.send("NOTIFY pc01 " + text)
    job_id, rest = pc01.get_job()
    check("NOTIFY -> agent nhan 'JOB <id> NOTIFY <noi dung>' nguyen van",
          job_id is not None and rest == "NOTIFY " + text, repr(rest))
    pc01.reply(job_id, ["da hien thong bao"])
    head, lines = a.recv_multi()
    check("NOTIFY -> admin nhan 130 RESULT 1", head == "130 RESULT 1" and lines == ["da hien thong bao"],
          repr((head, lines)))

    # ---------- PS: nhiều dòng, có dòng trống ----------
    a.send("PS pc01")
    job_id, rest = pc01.get_job()
    check("PS -> agent nhan 'JOB <id> PS'", rest == "PS", repr(rest))
    pc01.reply(job_id, ["  PID %CPU COMMAND", " 1234 35.0 firefox", "", " 99 0.1 sh"])
    head, lines = a.recv_multi()
    check("PS -> 130 RESULT 4, giu dong trong va dau cach",
          head == "130 RESULT 4" and lines == ["  PID %CPU COMMAND", " 1234 35.0 firefox", "", " 99 0.1 sh"],
          repr((head, lines)))

    # ---------- POWER ----------
    a.send("POWER pc01 reboot")
    job_id, rest = pc01.get_job()
    check("POWER -> agent nhan 'JOB <id> POWER reboot'", rest == "POWER reboot", repr(rest))
    pc01.reply(job_id, ["SIMULATED reboot"])
    head, lines = a.recv_multi()
    check("POWER -> 130 RESULT 1", head == "130 RESULT 1" and lines == ["SIMULATED reboot"])

    # ---------- EXEC bị agent từ chối ----------
    a.send("EXEC pc01 ls -la /tmp")
    job_id, rest = pc01.get_job()
    check("EXEC -> agent nhan cau lenh nguyen van", rest == "EXEC ls -la /tmp", repr(rest))
    pc01.reply(job_id, ["output nay phai bi bo"], code="307 FORBIDDEN")
    check("agent tra END 307 -> admin nhan 307 FORBIDDEN (khong kem output)",
          a.recv() == "307 FORBIDDEN")
    check("sau do admin gui lenh khac binh thuong", a.req("LIST_AGENTS").startswith("120 LIST"))
    while a.recv(0.3) not in (None, "(timeout)"):     # Bỏ các dòng còn lại của LIST
        pass

    # ---------- BUSY ----------
    a.send("PS pc01")
    job_id, _ = pc01.get_job()
    check("dang cho job, gui LIST -> 308 BUSY", a.req("LIST_AGENTS") == "308 BUSY")
    check("dang cho job, gui PS -> 308 BUSY", a.req("PS pc01") == "308 BUSY")
    check("agent khong nhan JOB thu 2 khi admin BUSY", pc01.recv(0.5) == "(timeout)")
    pc01.reply(job_id, [])
    head, lines = a.recv_multi()
    check("job xong voi 0 dong output -> 130 RESULT 0", head == "130 RESULT 0" and lines == [])

    # ---------- OUT/END lạ bị bỏ qua, không phản hồi ----------
    pc01.send("OUT 999999 rac")
    pc01.send("END 999999 100 OK")
    check("OUT/END cho job khong ton tai -> bo qua, khong phan hoi", pc01.recv(0.5) == "(timeout)")
    check("END sai dinh dang -> 201", pc01.req("END 1 abc OK") == "201 BAD_SYNTAX")

    # ---------- Output quá MAX_JOB_LINES ----------
    a.send("PS pc01")
    job_id, _ = pc01.get_job()
    pc01.reply(job_id, ["dong %d" % i for i in range(MAX_JOB_LINES + 50)])
    head, lines = a.recv_multi()
    check("output %d dong -> giu %d + 1 dong bao bi cat" % (MAX_JOB_LINES + 50, MAX_JOB_LINES),
          head == "130 RESULT %d" % (MAX_JOB_LINES + 1) and lines[-1].startswith("... (output bi cat"),
          repr(head))

    # ---------- Agent mất kết nối giữa job ----------
    pc03 = FakeAgent(port, "pc03")
    a.send("PS pc03")
    pc03.get_job()
    pc03.close()
    check("agent mat ket noi giua job -> admin nhan 306", a.recv() == "306 AGENT_OFFLINE")

    # ---------- Admin QUIT khi đang chờ job, kết quả đến sau bị bỏ ----------
    b = admin(port)
    b.send("PS pc01")
    job_id, _ = pc01.get_job()
    check("admin QUIT khi dang cho job -> 101 BYE", b.req("QUIT") == "101 BYE")
    b.close()
    time.sleep(0.2)
    pc01.reply(job_id, ["muon"])
    check("ket qua den sau khi admin thoat -> bo qua, agent khong bi loi",
          pc01.recv(0.5) == "(timeout)")

    # ---------- Agent không trả lời -> 502 sau JOB_TIMEOUT ----------
    print("      (cho %d giay de kiem tra timeout...)" % (JOB_TIMEOUT + 1))
    a.send("PS pc01")
    pc01.get_job()                                     # Nhận JOB nhưng không trả lời
    t0 = time.time()
    resp = a.recv(timeout=JOB_TIMEOUT + 4)
    waited = time.time() - t0
    check("agent khong tra loi -> 502 AGENT_TIMEOUT sau ~%ds" % JOB_TIMEOUT,
          resp == "502 AGENT_TIMEOUT" and JOB_TIMEOUT - 1 <= waited <= JOB_TIMEOUT + 3,
          "%r sau %.1fs" % (resp, waited))

    # ---------- 2 admin dùng song song ----------
    c = admin(port)
    pc04 = FakeAgent(port, "pc04")
    a.send("PS pc01")
    c.send("PS pc04")
    j1, _ = pc01.get_job()
    j4, _ = pc04.get_job()
    pc04.reply(j4, ["cua c"])
    pc01.reply(j1, ["cua a"])
    _, la = a.recv_multi()
    _, lc = c.recv_multi()
    check("2 admin chay job song song, moi admin nhan dung ket qua cua minh",
          la == ["cua a"] and lc == ["cua c"], repr((la, lc)))

    # ---------- NOTIFY nhiều máy: "*" và danh sách ----------
    a.send("NOTIFY * Het gio, luu bai")
    j1, r1 = pc01.get_job()
    j4, r4 = pc04.get_job()
    check("NOTIFY * -> moi may online nhan JOB NOTIFY",
          r1 == "NOTIFY Het gio, luu bai" and r4 == r1, repr((r1, r4)))
    pc04.reply(j4, ["da hien thong bao"])
    pc01.reply(j1, [], "500 SERVER_ERR")
    head, lines = a.recv_multi()
    check("NOTIFY * -> 130 RESULT <so may online>, moi may 1 dong '<host> <ma> <ten>'",
          head == "130 RESULT %d" % len(lines) and "pc01 500 SERVER_ERR" in lines and
          "pc04 100 OK" in lines and all(len(l.split(" ")) == 3 for l in lines), repr((head, lines)))
    a.send("NOTIFY pc04,pc02,pc77 Nhieu may")
    j4, _ = pc04.get_job()
    pc04.reply(j4, [])
    head, lines = a.recv_multi()
    check("NOTIFY danh sach -> ket qua theo thu tu: OK / offline / khong ton tai",
          head == "130 RESULT 3" and lines == ["pc04 100 OK", "pc02 306 AGENT_OFFLINE",
                                               "pc77 305 AGENT_NOT_FOUND"], repr((head, lines)))
    check("PS khong nhan danh sach may -> 201", a.req("PS pc01,pc04") == "201 BAD_SYNTAX")

    for x in (a, c, pc01, pc04):
        x.close()


if __name__ == "__main__":
    sys.exit(main())
