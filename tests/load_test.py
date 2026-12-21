#!/usr/bin/env python3
"""
tests/load_test.py - Kiểm thử chịu tải (load test) cho server. Chạy: make loadtest

Script tự bật bin/server trên 1 port trống rồi chạy 5 kịch bản:

  1. Sức chứa kết nối : mở đủ MAX_CLIENTS (64) kết nối cùng lúc -> đều được phục vụ;
                         kết nối thứ 65 nhận 501 SERVER_FULL; server vẫn chạy tiếp.
  2. Tải duy trì      : 60 agent giả gửi heartbeat nhanh gấp 50 lần thực tế (10 lần/giây
                         thay vì 5 giây/lần) và tự trả lời job; đồng thời 3 admin liên tục
                         gửi LIST_AGENTS và PS. Đo độ trễ (p50/p95/p99/max), số lệnh/giây,
                         CPU và RAM của server.
  3. Heartbeat dồn dập: 1 agent gửi 100.000 heartbeat liên tục (không chờ) -> đo số dòng
                         server xử lý được mỗi giây.
  4. Kết nối ngắn     : 20 luồng, mỗi luồng 100 lần: kết nối -> LOGIN -> LIST -> QUIT -> đóng.
  5. Client chậm      : 1 client gửi từng byte của 1 dòng, rất chậm; các admin khác vẫn được
                         phục vụ bình thường (select() không bị 1 client chặn).

Tiêu chí ĐẠT: không có lỗi/mất phản hồi nào, server không crash, p99 độ trễ < 200 ms,
RAM của server sau test không tăng quá 5 MB so với lúc đầu (không rò rỉ bộ nhớ).

Tuỳ chọn:  --duration N  (giây cho kịch bản 2, mặc định 20)   --quick (chạy nhanh, ~15 giây)
Lưu ý: client giả viết bằng Python (nhiều luồng) nên chính client có thể là điểm nghẽn;
các con số là cận dưới của khả năng thật của server.
"""

import argparse
import os
import shutil
import signal
import socket
import statistics
import subprocess
import sys
import tempfile
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.environ.get("IT4062_BIN", os.path.join(ROOT, "bin"))
MAX_CLIENTS = 64        # Phải khớp server/client.h
MAX_P99_MS = 200
MAX_RSS_GROWTH_KB = 5 * 1024

results = []


def check(name, ok, detail=""):
    results.append(ok)
    print(("PASS" if ok else "FAIL") + "  " + name + ("" if ok else "   -> " + detail))


class Conn:
    def __init__(self, port, timeout=5):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=timeout)
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.buf = b""

    def send(self, line):
        self.sock.sendall(line.encode() + b"\r\n")

    def recv(self):
        while b"\r\n" not in self.buf:
            data = self.sock.recv(65536)
            if not data:
                return None
            self.buf += data
        line, self.buf = self.buf.split(b"\r\n", 1)
        return line.decode(errors="replace")

    def req(self, line):
        self.send(line)
        return self.recv()

    def recv_multi(self):
        head = self.recv()
        if head is None:
            return None, []
        parts = head.split(" ")
        lines = []
        if len(parts) == 3 and parts[0] in ("120", "130"):
            lines = [self.recv() for _ in range(int(parts[2]))]
        return head, lines

    def close(self):
        try:
            self.sock.close()
        except OSError:
            pass


def server_stats(pid):
    """(%CPU, RSS KB) của server, đọc bằng lệnh ps"""
    try:
        out = subprocess.check_output(["ps", "-o", "%cpu=,rss=", "-p", str(pid)], text=True)
        cpu, rss = out.split()
        return float(cpu), int(rss)
    except (subprocess.CalledProcessError, ValueError):
        return 0.0, 0


def pct(values, p):
    if not values:
        return 0.0
    values = sorted(values)
    return values[min(len(values) - 1, int(len(values) * p / 100))]


def fmt_lat(name, lat_ms):
    return "%-14s n=%-6d p50=%6.2f  p95=%6.2f  p99=%6.2f  max=%7.2f ms" % (
        name, len(lat_ms), pct(lat_ms, 50), pct(lat_ms, 95), pct(lat_ms, 99),
        max(lat_ms) if lat_ms else 0)


# ==================== Kịch bản 1 ====================

def scenario_capacity(port):
    print("\n[1] Suc chua ket noi: %d ket noi cung luc" % MAX_CLIENTS)
    t = time.time()
    conns = [Conn(port) for _ in range(MAX_CLIENTS)]
    ok = all(c.req("LOGIN admin 123456") == "110 LOGIN_OK admin" for c in conns)
    took = time.time() - t
    check("%d ket noi cung luc deu dang nhap duoc (%.0f ms)" % (MAX_CLIENTS, took * 1000), ok)

    extra = Conn(port)
    r = extra.recv()
    check("ket noi thu %d -> 501 SERVER_FULL" % (MAX_CLIENTS + 1), r == "501 SERVER_FULL", repr(r))
    extra.close()
    ok = True
    for c in conns:                         # Cả 64 kết nối vẫn được phục vụ sau khi từ chối 1
        c.send("LIST_AGENTS")
        ok = ok and c.recv_multi()[0] is not None
    check("ca %d ket noi van duoc phuc vu sau khi tu choi ket noi thua" % MAX_CLIENTS, ok)
    for c in conns:
        c.close()
    time.sleep(0.3)
    c = Conn(port)
    check("sau khi dong het: server nhan ket noi moi", c.req("LOGIN admin 123456") == "110 LOGIN_OK admin")
    c.close()


# ==================== Kịch bản 2 ====================

class LoadAgent(threading.Thread):
    """Agent giả: heartbeat mỗi hb_interval giây, trả lời JOB ngay (PS: 20 dòng)."""

    def __init__(self, port, hostname, hb_interval, stop_evt, counters):
        super().__init__(daemon=True)
        self.c = Conn(port)
        self.host = hostname
        r = self.c.req("HELLO AGENT %s 10.1.0.%d" % (hostname, int(hostname[2:]) % 250 + 1))
        if r != "100 OK":
            raise RuntimeError("HELLO bi tu choi: %r" % r)
        self.hb = hb_interval
        self.stop = stop_evt
        self.counters = counters
        self.sent = 0
        self.start()

    def run(self):
        self.c.sock.settimeout(self.hb)
        next_hb = time.time()
        try:
            while not self.stop.is_set():
                now = time.time()
                if now >= next_hb:
                    self.c.send("HEARTBEAT %s cpu=%d ram=%d" % (self.host, self.sent % 101, 50))
                    self.sent += 1
                    next_hb = now + self.hb
                self.c.sock.settimeout(max(0.001, next_hb - time.time()))
                try:
                    data = self.c.sock.recv(65536)
                except socket.timeout:
                    continue
                if not data:
                    self.counters["agent_closed"] += 1
                    return
                self.c.buf += data
                while b"\r\n" in self.c.buf:
                    line, self.c.buf = self.c.buf.split(b"\r\n", 1)
                    line = line.decode()
                    if line.startswith("JOB "):
                        jid = line.split(" ")[1]
                        out = "".join("OUT %s %5d  1.0  0.5 proc%d\r\n" % (jid, i, i) for i in range(20))
                        self.c.sock.sendall(out.encode() + ("END %s 100 OK\r\n" % jid).encode())
                        self.sent += 21
                    else:
                        self.counters["agent_errors"] += 1
        except OSError:
            self.counters["agent_closed"] += 1


def admin_loop(port, n_agents, stop_evt, lat_list, lat_ps, counters, idx):
    c = Conn(port)
    c.req("LOGIN admin 123456")
    i = 0
    while not stop_evt.is_set():
        try:
            if i % 2 == 0:
                t = time.perf_counter()
                c.send("LIST_AGENTS")
                head, lines = c.recv_multi()
                lat_list.append((time.perf_counter() - t) * 1000)
                if head != "120 LIST %d" % len(lines) or len(lines) < n_agents:
                    counters["admin_errors"] += 1
            else:
                host = "ld%03d" % ((idx * 7 + i) % n_agents)
                t = time.perf_counter()
                c.send("PS " + host)
                head, lines = c.recv_multi()
                lat_ps.append((time.perf_counter() - t) * 1000)
                if head != "130 RESULT 20" or len(lines) != 20:
                    counters["admin_errors"] += 1
            counters["admin_cmds"] += 1
        except (OSError, AttributeError, ValueError):
            counters["admin_errors"] += 1
            return
        i += 1
    c.close()


def scenario_sustained(port, pid, duration, n_agents=MAX_CLIENTS - 4, n_admins=3):
    print("\n[2] Tai duy tri: %d agent (heartbeat 10 lan/giay) + %d admin lien tuc, %d giay"
          % (n_agents, n_admins, duration))
    stop_evt = threading.Event()
    counters = {"agent_closed": 0, "agent_errors": 0, "admin_errors": 0, "admin_cmds": 0}
    agents = [LoadAgent(port, "ld%03d" % i, 0.1, stop_evt, counters) for i in range(n_agents)]
    time.sleep(0.5)
    lat_list, lat_ps = [], []
    admins = [threading.Thread(target=admin_loop, daemon=True,
                               args=(port, n_agents, stop_evt, lat_list, lat_ps, counters, k))
              for k in range(n_admins)]
    for a in admins:
        a.start()

    samples = []
    t0 = time.time()
    while time.time() - t0 < duration:
        time.sleep(1)
        samples.append(server_stats(pid))
    stop_evt.set()
    for a in admins:
        a.join(5)
    elapsed = time.time() - t0
    for a in agents:
        a.join(1)
        a.c.close()

    agent_lines = sum(a.sent for a in agents)
    admin_cmds = counters["admin_cmds"]
    cpu = [s[0] for s in samples]
    print("    " + fmt_lat("LIST_AGENTS", lat_list))
    print("    " + fmt_lat("PS (job)", lat_ps))
    print("    Agent -> server : %d dong (%.0f dong/giay)" % (agent_lines, agent_lines / elapsed))
    print("    Admin           : %d lenh (%.0f lenh/giay), moi PS = 1 JOB + 21 dong OUT/END"
          % (admin_cmds, admin_cmds / elapsed))
    print("    Server CPU      : trung binh %.1f%%, cao nhat %.1f%% (1 nhan)"
          % (statistics.mean(cpu) if cpu else 0, max(cpu) if cpu else 0))
    print("    Server RAM (RSS): %d KB -> %d KB" % (samples[0][1], samples[-1][1]))

    check("tai duy tri: khong co loi / mat ket noi",
          counters["admin_errors"] == 0 and counters["agent_errors"] == 0 and
          counters["agent_closed"] == 0, repr(counters))
    check("tai duy tri: p99 LIST_AGENTS < %d ms (%.1f ms)" % (MAX_P99_MS, pct(lat_list, 99)),
          pct(lat_list, 99) < MAX_P99_MS)
    check("tai duy tri: p99 PS (khu hoi qua agent) < %d ms (%.1f ms)" % (MAX_P99_MS, pct(lat_ps, 99)),
          pct(lat_ps, 99) < MAX_P99_MS)
    return {"list": lat_list, "ps": lat_ps, "agent_rate": agent_lines / elapsed,
            "admin_rate": admin_cmds / elapsed, "cpu": cpu, "rss": [s[1] for s in samples]}


# ==================== Kịch bản 3 ====================

def scenario_flood(port, n=100000):
    print("\n[3] Heartbeat don dap: %d dong lien tuc tu 1 agent" % n)
    a = Conn(port)
    a.req("HELLO AGENT flood01 10.2.0.1")
    adm = Conn(port)
    adm.req("LOGIN admin 123456")
    data = "".join("HEARTBEAT flood01 cpu=%d ram=1\r\n" % (i % 100) for i in range(n - 1))
    data += "HEARTBEAT flood01 cpu=77 ram=88\r\n"           # Dòng cuối: dấu hiệu đã xử lý hết

    t = time.time()
    sender = threading.Thread(target=a.sock.sendall, args=(data.encode(),), daemon=True)
    sender.start()
    done = False
    while time.time() - t < 30:
        adm.send("LIST_AGENTS")
        head, lines = adm.recv_multi()
        if any(l.startswith("flood01 online 77 88 ") for l in lines):
            done = True
            break
        time.sleep(0.01)
    took = time.time() - t
    sender.join(5)
    print("    %d dong trong %.2f giay = %.0f dong/giay (%.1f MB/giay)"
          % (n, took, n / took, len(data) / took / 1e6))
    check("heartbeat don dap: xu ly het %d dong, khong mat dong nao" % n, done)
    a.close()
    adm.close()
    return n / took


# ==================== Kịch bản 4 ====================

def scenario_churn(port, threads=20, rounds=100):
    print("\n[4] Ket noi ngan: %d luong x %d lan (ket noi -> LOGIN -> LIST -> QUIT)" % (threads, rounds))
    errors = []
    lat = []
    lock = threading.Lock()

    def worker():
        for _ in range(rounds):
            t = time.perf_counter()
            try:
                c = Conn(port)
                r1 = c.req("LOGIN admin 123456")
                c.send("LIST_AGENTS")
                head, _ = c.recv_multi()
                r3 = c.req("QUIT")
                c.close()
                ok = r1 == "110 LOGIN_OK admin" and head and head.startswith("120 LIST") and r3 == "101 BYE"
                # Đông quá MAX_CLIENTS cùng lúc thì 501 là đúng thiết kế, không tính là lỗi
                if not ok and r1 != "501 SERVER_FULL":
                    with lock:
                        errors.append((r1, head, r3))
            except OSError as e:
                with lock:
                    errors.append(str(e))
            with lock:
                lat.append((time.perf_counter() - t) * 1000)

    t = time.time()
    ws = [threading.Thread(target=worker) for _ in range(threads)]
    for w in ws:
        w.start()
    for w in ws:
        w.join()
    took = time.time() - t
    total = threads * rounds
    print("    %d phien trong %.2f giay = %.0f phien/giay" % (total, took, total / took))
    print("    " + fmt_lat("1 phien", lat))
    check("ket noi ngan: %d phien khong loi" % total, not errors, repr(errors[:3]))
    return total / took, lat


# ==================== Kịch bản 5 ====================

def scenario_slow_client(port):
    print("\n[5] Client cham: 1 client gui tung byte, 0.05 giay/byte")
    slow = Conn(port)
    stop_evt = threading.Event()

    def trickle():
        msg = b"LOGIN admin 123456\r\n"
        for i in range(len(msg)):
            if stop_evt.is_set():
                return
            slow.sock.sendall(msg[i:i + 1])
            time.sleep(0.05)

    th = threading.Thread(target=trickle, daemon=True)
    th.start()
    c = Conn(port)
    c.req("LOGIN admin 123456")
    lat = []
    while th.is_alive():
        t = time.perf_counter()
        c.send("LIST_AGENTS")
        c.recv_multi()
        lat.append((time.perf_counter() - t) * 1000)
    r = slow.recv()
    print("    " + fmt_lat("LIST (admin khac)", lat))
    check("client cham khong chan admin khac (p99 %.1f ms)" % pct(lat, 99), pct(lat, 99) < MAX_P99_MS)
    check("client cham: dong lenh ghep tu tung byte van dung", r == "110 LOGIN_OK admin", repr(r))
    stop_evt.set()
    slow.close()
    c.close()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--duration", type=int, default=20)
    ap.add_argument("--quick", action="store_true")
    args = ap.parse_args()
    duration = 5 if args.quick else args.duration

    if not os.path.exists(os.path.join(BIN, "server")):
        print("Chua build: chay 'make' truoc")
        return 1
    tmp = tempfile.mkdtemp(prefix="loadtest-")
    with open(os.path.join(tmp, "accounts.txt"), "w") as f:
        f.write("admin 123456\n")
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    server = subprocess.Popen([os.path.join(BIN, "server"), str(port)], cwd=tmp,
                              stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
    try:
        for _ in range(50):
            try:
                socket.create_connection(("127.0.0.1", port), timeout=0.2).close()
                break
            except OSError:
                time.sleep(0.1)
        time.sleep(0.2)
        rss_start = server_stats(server.pid)[1]
        print("Server pid %d, port %d, RSS ban dau %d KB" % (server.pid, port, rss_start))

        scenario_capacity(port)
        scenario_sustained(port, server.pid, duration)
        scenario_flood(port, 20000 if args.quick else 100000)
        scenario_churn(port, 10 if args.quick else 20, 30 if args.quick else 100)
        scenario_slow_client(port)

        time.sleep(0.5)
        rss_end = server_stats(server.pid)[1]
        print("\nRSS server: dau %d KB, cuoi %d KB (tang %d KB)" % (rss_start, rss_end, rss_end - rss_start))
        check("server van chay sau toan bo load test", server.poll() is None)
        check("RAM server khong tang qua %d MB (khong ro ri)" % (MAX_RSS_GROWTH_KB // 1024),
              rss_end - rss_start < MAX_RSS_GROWTH_KB)
    finally:
        if server.poll() is None:
            server.send_signal(signal.SIGINT)
            try:
                server.wait(5)
            except subprocess.TimeoutExpired:
                server.kill()
        shutil.rmtree(tmp, ignore_errors=True)

    failed = results.count(False)
    print("\n%d/%d PASS" % (len(results) - failed, len(results)))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
