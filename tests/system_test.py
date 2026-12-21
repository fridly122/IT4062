#!/usr/bin/env python3
"""
tests/system_test.py - Kiểm thử hệ thống cho 3 chương trình chính (chạy: make itest)

Khác integration_test.py (kiểm tra GIAO THỨC của server), file này chạy thật các file
bin/server, bin/agent, bin/admin và kiểm tra hành vi của chúng như người dùng thấy:
  - server: sai tham số, file tài khoản lỗi, port đang bị chiếm, đủ 64 kết nối -> 501,
            dòng quá dài -> 202, gửi rác không có "\\r\\n" -> bị ngắt, agent im lặng quá
            15 giây -> offline, Ctrl+C khi còn client -> đóng gọn.
  - khoá agent (agent.key): server/agent đọc file khoá, agent sai/thiếu khoá bị từ chối.
  - agent : sai tham số, không có server, server từ chối (304) / ngắt khi chờ HELLO,
            server gửi dòng lạ / dòng quá dài / ngắt giữa job (dùng server GIẢ viết bằng Python).
  - admin : điều khiển bằng bàn phím giả (stdin): đủ menu và các thông báo lỗi,
            với 1 agent giả tự trả lời job chạy trong thread.

Chỉ dùng thư viện chuẩn Python 3. In PASS/FAIL, trả mã 1 nếu có FAIL.
"""

import base64
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from integration_test import BIN, Conn, FakeAgent, free_port, stop  # noqa: E402

AGENT_TIMEOUT = 15      # Phải khớp AGENT_TIMEOUT trong common/protocol.h
MAX_CLIENTS = 64        # Phải khớp MAX_CLIENTS trong server/client.h

results = []


def check(name, ok, detail=""):
    results.append(ok)
    print(("PASS" if ok else "FAIL") + "  " + name + ("" if ok else "   -> " + detail[:300]))


def prog(name):
    return os.path.join(BIN, name)


def run(args, stdin="", timeout=30, cwd=None):
    """Chạy 1 chương trình tới khi thoát, trả (mã thoát, stdout + stderr)."""
    r = subprocess.run(args, input=stdin, capture_output=True, text=True, timeout=timeout,
                       cwd=cwd, errors="replace")
    return r.returncode, r.stdout + r.stderr


def is_closed(c, timeout=3):
    """Server đã đóng kết nối c chưa (EOF, hoặc RST nếu server đóng khi còn dữ liệu chưa đọc)"""
    try:
        return c.recv(timeout) is None
    except ConnectionResetError:
        return True


def wait_port(port):
    for _ in range(50):
        try:
            socket.create_connection(("127.0.0.1", port), timeout=0.2).close()
            return
        except OSError:
            time.sleep(0.1)


def start_server(tmp, accounts="admin 123456\n"):
    with open(os.path.join(tmp, "accounts.txt"), "w") as f:
        f.write(accounts)
    port = free_port()
    p = subprocess.Popen([prog("server"), str(port)], cwd=tmp,
                         stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
    wait_port(port)
    return p, port


# ==================== server ====================

def test_server_cli(tmp):
    code, out = run([prog("server")])
    check("server: thieu tham so -> Usage, ma 1", code == 1 and "Usage" in out, out)
    code, out = run([prog("server"), "abc"])
    check("server: port khong phai so -> bao loi", code == 1 and "port khong hop le" in out, out)
    code, out = run([prog("server"), "5500", "khong_co_file.txt"], cwd=tmp)
    check("server: khong mo duoc file tai khoan -> dung", code == 1 and "khong mo duoc" in out, out)
    with open(os.path.join(tmp, "empty.txt"), "w") as f:
        f.write("# chi co chu thich\nsai_dinh_dang\n")
    code, out = run([prog("server"), "5500", "empty.txt"], cwd=tmp)
    check("server: file khong co tai khoan hop le -> dung", code == 1 and "khong co tai khoan" in out, out)
    ok = True
    for bad in (["--cpu-alert", "0"], ["--ram-alert", "101"], ["--cpu-alert", "9x"]):
        code, out = run([prog("server")] + bad + ["5500"], cwd=tmp)
        ok = ok and code == 1 and "nguong canh bao phai tu 1 den 100" in out
    check("server: nguong canh bao sai (0, 101, 9x) -> bao loi, ma 1", ok, out)

    with open(os.path.join(tmp, "accounts.txt"), "w") as f:
        f.write("admin 123456\n")
    busy = socket.socket()
    busy.bind(("0.0.0.0", 0))
    busy.listen(1)
    code, out = run([prog("server"), str(busy.getsockname()[1]), "accounts.txt"], cwd=tmp)
    busy.close()
    check("server: port dang bi chiem -> bind loi, dung", code == 1 and "bind" in out, out)


def test_server_runtime(tmp):
    server, port = start_server(tmp)

    # Agent im lặng (không heartbeat) -> offline sau AGENT_TIMEOUT. Bắt đầu sớm, kiểm tra cuối.
    silent = FakeAgent(port, "silent01")
    t_silent = time.time()

    c = Conn(port)
    c.send("A" * 2000)                              # 1 dòng quá MAX_LINE
    check("server: dong qua dai -> 202, van giu ket noi",
          c.recv() == "202 LINE_TOO_LONG" and c.req("QUIT") == "101 BYE")
    c.close()

    c = Conn(port)
    c.sock.sendall(b"x" * 5000)                     # Đầy buffer mà không có \r\n
    check("server: gui rac khong co \\r\\n -> bi ngat ket noi", is_closed(c))
    c.close()

    conns = [Conn(port) for _ in range(MAX_CLIENTS - 1)]   # + silent01 = đủ MAX_CLIENTS
    time.sleep(0.3)                                         # Chờ server accept hết
    extra = Conn(port)
    check("server: qua %d ket noi -> 501 SERVER_FULL roi dong" % MAX_CLIENTS,
          extra.recv() == "501 SERVER_FULL" and is_closed(extra))
    extra.close()
    for x in conns:
        x.close()
    time.sleep(0.3)
    c = Conn(port)
    check("server: dong bot ket noi -> nhan client moi binh thuong", c.req("abc") == "200 UNKNOWN_CMD")
    c.close()

    # Chờ đủ AGENT_TIMEOUT
    left = AGENT_TIMEOUT + 2 - (time.time() - t_silent)
    print("      (cho %.0f giay de kiem tra agent timeout...)" % max(left, 0))
    time.sleep(max(left, 0))
    check("server: agent im lang qua %ds -> server dong ket noi" % AGENT_TIMEOUT,
          is_closed(silent, 1))
    silent.close()

    # Ctrl+C khi vẫn còn client đang kết nối
    keep = Conn(port)
    time.sleep(0.2)
    code = stop(server)
    check("server: Ctrl+C khi con client -> dong gon, ma 0, client bi ngat",
          code == 0 and is_closed(keep, 2), "ma thoat %r" % code)
    keep.close()
    log = open(os.path.join(tmp, "server.log")).read()
    check("server.log: ghi timeout, server full, shutdown",
          "heartbeat timeout" in log and "server full" in log and "shutting down" in log)


# ==================== agent ====================

class FakeServer:
    """Server giả: nhận 1 kết nối, chạy kịch bản script(conn) trong thread."""

    def __init__(self, script):
        self.sock = socket.socket()
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("127.0.0.1", 0))
        self.sock.listen(1)
        self.port = self.sock.getsockname()[1]
        self.got = []
        self.t = threading.Thread(target=self._run, args=(script,), daemon=True)
        self.t.start()

    def _run(self, script):
        conn, _ = self.sock.accept()
        conn.settimeout(10)
        f = conn.makefile("rb")

        def recv():
            line = f.readline().decode(errors="replace").rstrip("\r\n")
            self.got.append(line)
            return line

        def send(line):
            conn.sendall(line.encode() + b"\r\n")

        try:
            script(recv, send)
        except OSError:
            pass
        conn.close()
        self.sock.close()


def test_agent_cli():
    a = prog("agent")
    for args, expect, name in [
        ([], "Usage", "thieu tham so"),
        (["--bay", "127.0.0.1", "1"], "tuy chon khong hop le", "tuy chon la"),
        (["127.0.0.1", "1", "pc", "thua"], "Usage", "thua tham so"),
        (["127.0.0.1", "0"], "port khong hop le", "port 0"),
        (["127.0.0.1", "5500", "pc 01"], "hostname khong hop le", "hostname co dau cach"),
    ]:
        code, out = run([a] + args)
        check("agent: %s -> bao loi, ma 1" % name, code == 1 and expect in out, out)

    port = free_port()
    code, out = run([a, "127.0.0.1", str(port)])
    check("agent: khong co server -> bao loi ket noi, ma 1", code == 1 and "connect" in out, out)

    def reject(recv, send):
        recv()
        send("304 HOSTNAME_IN_USE")
    s = FakeServer(reject)
    code, out = run([a, "127.0.0.1", str(s.port)])
    check("agent: khong truyen hostname -> dung ten may (gethostname)",
          bool(s.got) and s.got[0].startswith("HELLO AGENT ") and len(s.got[0].split()) == 4, repr(s.got))
    check("agent: server tu choi dang ky (304) -> thoat, ma 1",
          code == 1 and "tu choi dang ky" in out, out)

    def hangup(recv, send):
        recv()
    s = FakeServer(hangup)
    code, out = run([a, "127.0.0.1", str(s.port), "pc01"])
    check("agent: server ngat khi cho HELLO -> thoat, ma 1",
          code == 1 and "mat ket noi khi cho phan hoi HELLO" in out, out)

    def chatty(recv, send):
        recv()                          # HELLO
        send("100 OK")
        recv()                          # HEARTBEAT đầu
        send("201 BAD_SYNTAX")          # Dòng lạ -> agent in ra
        send("B" * 1500)                # Dòng quá dài -> agent bỏ qua
        send("JOB 1 NOTIFY xin chao")
        recv()                          # OUT
        recv()                          # END
        send("JOB 2 EXEC sleep 1")      # Agent không có --allow-exec -> END 307
        recv()
        # Đóng kết nối -> agent phát hiện và thoát
    s = FakeServer(chatty)
    code, out = run([a, "--no-popup", "--allow-power", "127.0.0.1", str(s.port), "pc01"])
    check("agent: in dong la tu server, bo dong qua dai, xu ly JOB, thoat khi server dong",
          code == 1 and "<- 201 BAD_SYNTAX" in out and "mat ket noi toi server" in out and
          "OUT 1 da hien thong bao" in s.got and "END 1 100 OK" in s.got and
          "END 2 307 FORBIDDEN" in s.got, repr(s.got) + out[-300:])

    def die_mid_job(recv, send):
        recv()
        send("100 OK")
        recv()
        send("JOB 3 EXEC sleep 1; echo xong")   # Server đóng khi agent đang chạy lệnh
    s = FakeServer(die_mid_job)
    code, out = run([a, "--no-popup", "--allow-exec", "127.0.0.1", str(s.port), "pc01"])
    check("agent: server dong giua job -> gui ket qua loi -> thoat, ma 1",
          code == 1 and "mat ket noi toi server" in out, out[-300:])


def test_agent_heartbeat_and_quit(tmp):
    server, port = start_server(tmp)
    p = subprocess.Popen([prog("agent"), "--no-popup", "127.0.0.1", str(port), "hb01"],
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    time.sleep(6.5)                 # Đủ cho heartbeat thứ 2 (5 giây/lần), dư cho bản coverage
    code = stop(p)
    out = p.stdout.read()
    check("agent: gui heartbeat dinh ky, Ctrl+C -> QUIT, nhan 101 BYE, ma 0",
          code == 0 and out.count("-> HEARTBEAT hb01") >= 2 and "<- 101 BYE" in out, out[-300:])

    # Server tắt khi agent đang chạy -> agent phát hiện và thoát
    p = subprocess.Popen([prog("agent"), "--no-popup", "127.0.0.1", str(port), "hb02"],
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    time.sleep(1.5)
    stop(server)
    try:
        code = p.wait(5)
    except subprocess.TimeoutExpired:
        p.kill()
        code = None
    check("agent: server tat -> agent bao mat ket noi, ma 1",
          code == 1 and "mat ket noi toi server" in p.stdout.read())


# ==================== admin ====================

class AutoAgent(threading.Thread):
    """Agent giả trả lời job tự động (để admin chạy blocking không bị treo)."""

    def __init__(self, port, hostname, cpu=12, beats=1):
        super().__init__(daemon=True)
        self.a = FakeAgent(port, hostname)
        self.files = {}                                  # PUT: tên -> nội dung đã nhận
        self.put = None                                  # PUT đang nhận: [id, tên, size, bytes]
        for _ in range(beats):                           # >= 2 lần vượt ngưỡng -> cảnh báo
            self.a.heartbeat(cpu, 34, mem=(5570, 16384))     # 5,4 / 16,0 GB
        self.start()

    def run(self):
        while True:
            line = self.a.recv(timeout=60)
            if line is None or line == "(timeout)":
                return
            if self.put and line.startswith(("DATA ", "EOF ")):
                kind, jid, val = line.split(" ")
                if kind == "DATA":
                    self.put[3] += base64.b64decode(val)
                    continue
                jid, name, size, data = self.put
                self.put = None
                if len(data) == size and int(val, 16) == zlib.crc32(data) and not name.startswith("loi"):
                    self.files[name] = data
                    self.a.reply(jid, ["da luu received/%s (%d bytes)" % (name, size)])
                else:
                    self.a.reply(jid, [], "201 BAD_SYNTAX")
                continue
            if not line.startswith("JOB "):
                continue
            _, jid, rest = line.split(" ", 2)
            typ, _, arg = rest.partition(" ")
            if typ == "PUT":
                name, size = arg.split(" ")
                self.put = [jid, name, int(size), b""]
            elif typ == "NOTIFY":
                self.a.reply(jid, ["da hien thong bao: " + arg])
            elif typ == "PS":
                self.a.reply(jid, ["  PID %CPU COMMAND", "    1  0.1 init"])
            elif typ == "POWER":
                self.a.reply(jid, ["SIMULATED " + arg])
            elif typ == "KILL":
                if arg == "999":
                    self.a.reply(jid, [], "309 NO_SUCH_PROCESS")
                else:
                    self.a.reply(jid, ["da ket thuc pid %s (sleep) bang SIGTERM" % arg])
            elif arg.startswith("cam"):
                self.a.reply(jid, [], "307 FORBIDDEN")
            elif arg.startswith("hong"):
                self.a.reply(jid, [], "500 SERVER_ERR")
            else:
                self.a.reply(jid, ["ket qua cua " + arg, "[exit code 0]"])


def test_admin_cli():
    code, out = run([prog("admin")])
    check("admin: thieu tham so -> Usage, ma 1", code == 1 and "Usage" in out, out)
    code, out = run([prog("admin"), "127.0.0.1", "99999"])
    check("admin: port qua lon -> bao loi", code == 1 and "port khong hop le" in out, out)
    code, out = run([prog("admin"), "127.0.0.1", str(free_port())])
    check("admin: khong co server -> bao loi ket noi", code == 1 and "connect" in out, out)


def admin_session(port, lines, timeout=40):
    return run([prog("admin"), "127.0.0.1", str(port)], stdin="\n".join(lines) + "\n",
               timeout=timeout)


def test_admin_menu(tmp):
    server, port = start_server(tmp, "admin 123456\ngv01 matkhau\n")
    try:
        # --- Phiên 1: chưa đăng nhập, chưa có máy nào ---
        code, out = admin_session(port, [
            "99",                               # Lựa chọn không hợp lệ
            "2",                                # Xem danh sách khi chưa đăng nhập
            "7",                                # Đăng xuất khi chưa đăng nhập
            "9",                                # Cảnh báo khi chưa đăng nhập
            "4", "1",                           # Chọn theo STT khi chưa xem danh sách
            "4", "pc01",                        # Lệnh điều khiển khi chưa đăng nhập -> 300
            "1", "admin", "co dau cach",        # Password có dấu cách
            "1", "admin", "sai",                # Sai mật khẩu
            "1", "admin", "123456",             # Đúng
            "1", "gv01", "matkhau",             # Đăng nhập lần 2
            "2",                                # Chưa có máy nào
            "9",                                # Chưa có cảnh báo nào
            "0",
        ])
        check("admin: lua chon khong hop le", "Lua chon khong hop le" in out, out[-400:])
        check("admin: xem danh sach / lenh dieu khien khi chua dang nhap",
              out.count("Ban can dang nhap truoc") == 3, out[-400:])
        check("admin: chua co canh bao nao", "Chua co canh bao nao" in out)
        check("admin: dang xuat khi chua dang nhap", "Ban chua dang nhap" in out)
        check("admin: chon STT khi chua xem danh sach", "Hay xem danh sach may" in out)
        check("admin: kiem tra username/password phia admin",
              "khong co dau cach" in out and "Sai username hoac password" in out)
        check("admin: dang nhap thanh cong, dang nhap lan 2 -> bao da dang nhap",
              "Dang nhap thanh cong" in out and "Ban da dang nhap roi" in out)
        check("admin: danh sach rong", "Chua co may nao ket noi" in out)
        check("admin: chon 0 -> QUIT, 101 BYE, ma 0", code == 0 and "<- 101 BYE" in out, out[-200:])

        # --- Phiên 2: có máy, đủ các lệnh điều khiển ---
        AutoAgent(port, "pc01")
        off = FakeAgent(port, "pc02")
        off.close()                             # pc02: offline
        time.sleep(0.3)
        long_text = "x" * 1015                  # Lệnh NOTIFY tạo ra quá MAX_LINE
        code, out = admin_session(port, [
            "1", "admin", "123456",
            "2",                                # Bảng có pc01 (online, 12% 34%) và pc02 (offline)
            "3", "9",                           # STT ngoài khoảng
            "3", "a b",                         # Hostname không hợp lệ
            "3", "1", "",                       # Nội dung rỗng
            "3", "1", "Het\tgio",               # Tab -> dấu cách
            "3", "1", long_text,                # Quá dài
            "3", "pc/01", "abc",                # Server trả 201
            "3", "*", "Ca phong chu y",         # Cả phòng (chỉ pc01 online)
            "3", "1,pc02,pc99", "Nhieu may",    # Nhiều máy: OK / offline / không tồn tại
            "3", "1,x y",                       # 1 máy trong danh sách sai
            "4", "pc01",
            "4", "pc99",                        # 305
            "4", "pc02",                        # 306
            "5", "1", "3",                      # Lựa chọn power sai
            "5", "1", "1", "n",                 # Huỷ
            "5", "1", "2", "y",                 # reboot
            "6", "1", "uptime", "n",            # Huỷ
            "6", "1", "uptime", "y",
            "6", "1", "cam lenh", "y",          # Agent trả 307
            "6", "1", "hong", "y",              # Agent trả 500 -> "Loi:"
            "8", "1", "abc",                    # PID sai
            "8", "1", "1234", "n",              # Huỷ
            "8", "1", "1234", "y",              # KILL thành công
            "8", "1", "999", "y",               # 309
            "7",
            "4", "pc01",                        # Sau đăng xuất -> 300
            # Hết input (Ctrl+D) -> admin tự thoát
        ])
        check("admin: bang danh sach co STT, %, offline '-'",
              "pc01" in out and "12%" in out and "34%" in out and "| offline" in out and
              "5.4/16.0 GB" in out and "RAM dung/tong" in out and
              "Tong: 2 may" in out, out[-600:])
        check("admin: STT ngoai khoang, hostname sai, noi dung rong",
              "STT phai tu 1 den 2" in out and "Hostname khong hop le" in out and
              "Noi dung khong duoc de trong" in out)
        check("admin: NOTIFY gui noi dung (tab -> dau cach), in ket qua",
              "da hien thong bao: Het gio" in out and "Ket qua (1 dong)" in out, out[-600:])
        check("admin: noi dung qua dai -> bao loi, khong gui", "Noi dung qua dai" in out)
        check("admin: NOTIFY * va danh sach nhieu may -> bang ket qua tung may",
              "Ket qua (1 may)" in out and "Da gui toi 1/1 may" in out and
              "Ket qua (3 may)" in out and "AGENT_OFFLINE" in out and "AGENT_NOT_FOUND" in out and
              "Da gui toi 1/3 may" in out and out.count("Hostname khong hop le") == 2, out[-1500:])
        check("admin: loi 201 / 305 / 306 / 300 -> thong bao de hieu",
              "Sai cu phap" in out and "Khong tim thay may nay" in out and
              "May dang offline" in out and out.count("Ban can dang nhap truoc") == 1)
        check("admin: PS in bang tien trinh", "    1  0.1 init" in out)
        check("admin: POWER: lua chon sai, huy, reboot", out.count("Da huy") >= 2 and
              "SIMULATED reboot" in out and out.count("Lua chon khong hop le") == 1)
        check("admin: EXEC: ket qua, 307 -> may tu choi, 500 -> Loi",
              "ket qua cua uptime" in out and "May tu choi lenh nay" in out and
              "=> Loi: 500 SERVER_ERR" in out)
        check("admin: KILL: PID sai, huy, thanh cong, 309 -> thong bao de hieu",
              "PID phai la so nguyen" in out and out.count("Da huy") == 3 and
              "da ket thuc pid 1234 (sleep) bang SIGTERM" in out and
              "Khong co tien trinh voi PID nay" in out, out[-800:])
        check("admin: dang xuat, het input (Ctrl+D) -> thoat gon, ma 0",
              "Da dang xuat" in out and code == 0 and "<- 101 BYE" in out, out[-300:])

        # --- Phiên 2b: máy CPU cao -> cột cảnh báo + lịch sử cảnh báo ---
        AutoAgent(port, "pc03", cpu=95, beats=2)
        time.sleep(0.3)
        code, out = admin_session(port, ["1", "admin", "123456", "2", "9", "0"])
        check("admin: bang danh sach co cot 'Canh bao', may CPU cao -> 'CPU cao' + dong CANH BAO",
              "Canh bao" in out and "CPU cao" in out and "!!! CANH BAO: pc03 (CPU cao)" in out, out[-900:])
        check("admin: muc 9 -> lich su canh bao (VUOT NGUONG, gia tri, nguong)",
              "VUOT NGUONG" in out and "95% (nguong 90%)" in out and "pc03" in out, out[-600:])

        # --- Phiên 2c: gửi file (menu 10) ---
        fdir = tempfile.mkdtemp(prefix="put-")
        small = os.path.join(fdir, "de-bai.txt")
        with open(small, "wb") as f:
            f.write("Đề thi cuối kỳ\n".encode() * 200)        # 4400 byte, có UTF-8
        bin3 = os.path.join(fdir, "anh.bin")
        with open(bin3, "wb") as f:
            f.write(os.urandom(3000))
        big = os.path.join(fdir, "lon.bin")
        with open(big, "wb") as f:
            f.truncate(10 * 1024 * 1024 + 1)                   # 10 MB + 1 byte
        put_agent = AutoAgent(port, "pc04")
        time.sleep(0.3)
        code, out = admin_session(port, [
            "10", "pc04", small, "",                           # Chưa đăng nhập -> 300
            "1", "admin", "123456",
            "10", "pc04", small, "",                           # Tên mặc định = tên file
            "10", "pc04", bin3, "hinh-1.bin",                  # Đổi tên lưu
            "10", "pc04", bin3, "loi.bin",                     # Agent báo lỗi -> 201
            "10", "pc04", os.path.join(fdir, "khong-co"),      # File không tồn tại
            "10", "pc04", fdir,                                # Là thư mục
            "10", "pc04", big,                                 # Quá 10 MB
            "10", "pc04", small, "../ra-ngoai.txt",            # Tên có '/'
            "10", "pc02", small, "",                           # Máy offline
            "0",
        ])
        shutil.rmtree(fdir, ignore_errors=True)
        check("admin: muc 10 gui file -> may nhan dung noi dung, ten mac dinh / doi ten",
              put_agent.files.get("de-bai.txt") == "Đề thi cuối kỳ\n".encode() * 200 and
              len(put_agent.files.get("hinh-1.bin", b"")) == 3000 and
              "da luu received/de-bai.txt (4400 bytes)" in out, out[-1200:])
        check("admin: gui file hien tien do (%) va crc32",
              "... 40% (1200/3000 bytes)" in out and "Da gui 3000 bytes (crc32 " in out, out[-1200:])
        check("admin: gui file: chua dang nhap, khong mo duoc, qua lon, ten sai, offline, agent loi",
              out.count("Ban can dang nhap truoc") == 1 and out.count("Khong mo duoc file") == 2 and
              "File qua lon" in out and "Ten file chi gom chu, so" in out and
              "May dang offline" in out and "Sai cu phap" in out and
              "loi.bin" not in put_agent.files and code == 0, out[-1500:])

        # --- Phiên 3: hết input giữa chừng ở từng bước nhập ---
        ok = True
        for lines in (["1", "admin"], ["3"], ["3", "pc01"], ["5", "pc01"], ["5", "pc01", "1"],
                      ["1", "admin", "123456", "6", "pc01", "ls"], ["8", "pc01"],
                      ["8", "pc01", "1234"], ["10"], ["10", "pc01"],
                      ["10", "pc01", os.path.abspath(__file__)]):
            code, out = admin_session(port, lines)
            ok = ok and code == 0 and "<- 101 BYE" in out
        check("admin: het input o moi buoc nhap -> van thoat gon", ok)

        # --- Phiên 4: server tắt khi admin đang chạy ---
        p = subprocess.Popen([prog("admin"), "127.0.0.1", str(port)], stdin=subprocess.PIPE,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        time.sleep(1.0)
        stop(server)
        try:
            out, _ = p.communicate("2\n", timeout=5)
        except subprocess.TimeoutExpired:
            p.kill()
            out = ""
        check("admin: server tat -> bao mat ket noi, ma 1",
              p.returncode == 1 and "mat ket noi toi server" in out, out[-200:])
    finally:
        stop(server)


# ==================== khoá agent ====================

def test_agent_key(tmp):
    kdir = os.path.join(tmp, "key")
    os.makedirs(kdir, exist_ok=True)
    with open(os.path.join(kdir, "accounts.txt"), "w") as f:
        f.write("admin 123456\n")
    with open(os.path.join(kdir, "agent.key"), "w") as f:
        f.write("khoa-phong-lab-01\n")
    with open(os.path.join(kdir, "sai.key"), "w") as f:
        f.write("khoa-khac-hoan-toan\n")
    with open(os.path.join(kdir, "ngan.key"), "w") as f:
        f.write("abc\n")

    code, out = run([prog("server"), "--agent-key", "khong_co.key", "5500"], cwd=kdir)
    check("server: --agent-key file khong ton tai -> dung, ma 1",
          code == 1 and "khong mo duoc file khoa" in out, out)
    code, out = run([prog("server"), "--agent-key", "ngan.key", "5500"], cwd=kdir)
    check("server: khoa qua ngan -> dung, ma 1", code == 1 and "sai dinh dang" in out, out)
    code, out = run([prog("server"), "5500", "--bay"], cwd=kdir)
    check("server: tuy chon la -> bao loi, ma 1", code == 1 and "tuy chon khong hop le" in out, out)
    code, out = run([prog("agent"), "--key-file", "khong_co.key", "127.0.0.1", "1"], cwd=kdir)
    check("agent: --key-file khong ton tai -> dung, ma 1",
          code == 1 and "khong mo duoc file khoa" in out, out)

    # Server tự đọc agent.key trong thư mục chạy (không cần cờ)
    port = free_port()
    server = subprocess.Popen([prog("server"), "--cpu-alert", "80", "--ram-alert", "85", str(port)],
                              cwd=kdir, stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
    wait_port(port)
    try:
        c = Conn(port)
        check("khoa agent: HELLO khong co khoa -> 301 WRONG_PASS",
              c.req("HELLO AGENT gia01 10.0.0.1") == "301 WRONG_PASS")
        check("khoa agent: HELLO sai khoa -> 301 WRONG_PASS",
              c.req("HELLO AGENT gia01 10.0.0.1 khoa-doan-bua") == "301 WRONG_PASS")
        check("khoa agent: HELLO dung khoa -> 100 OK",
              c.req("HELLO AGENT gia01 10.0.0.1 khoa-phong-lab-01") == "100 OK")
        c.close()

        # Agent thật: sai khoá -> thoát, báo rõ; đúng khoá (agent.key cùng thư mục) -> online
        code, out = run([prog("agent"), "--no-popup", "--key-file", "sai.key", "127.0.0.1",
                         str(port), "lab-sai"], cwd=kdir)
        check("agent that sai khoa -> bi tu choi, ma 1, goi y --key-file",
              code == 1 and "301 WRONG_PASS" in out and "--key-file" in out, out)
        p = subprocess.Popen([prog("agent"), "--no-popup", "127.0.0.1", str(port), "lab-dung"],
                             cwd=kdir, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        time.sleep(1)
        a = Conn(port)
        a.req("LOGIN admin 123456")
        a.send("LIST_AGENTS")
        _, lines = a.recv_multi()
        a.close()
        stop(p)
        out = p.stdout.read()
        check("agent that tu doc agent.key -> dang ky thanh cong, khong in khoa ra man hinh",
              any(l.startswith("lab-dung online") for l in lines) and "khoa-phong-lab-01" not in out
              and "<khoa>" in out, repr(lines) + out[-300:])
    finally:
        stop(server)
    log = open(os.path.join(kdir, "server.log")).read()
    check("server.log: ghi agent bi tu choi, KHONG ghi khoa",
          "rejected: wrong agent key" in log and "rejected: missing agent key" in log and
          "authentication ON" in log and "khoa-phong-lab-01" not in log and "khoa-doan-bua" not in log)
    check("server: --cpu-alert 80 --ram-alert 85 -> ghi nguong vao log",
          "CPU >= 80% hoac RAM >= 85%" in log, log[-300:])


def main():
    for name in ("server", "agent", "admin"):
        if not os.path.exists(prog(name)):
            print("Chua build: chay 'make' truoc")
            return 1
    tmp = tempfile.mkdtemp(prefix="systest-")
    try:
        test_server_cli(tmp)
        test_agent_key(tmp)
        test_agent_cli()
        test_admin_cli()
        test_admin_menu(tmp)
        test_agent_heartbeat_and_quit(tmp)
        test_server_runtime(tmp)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    failed = results.count(False)
    print("\n%d/%d PASS" % (len(results) - failed, len(results)))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
