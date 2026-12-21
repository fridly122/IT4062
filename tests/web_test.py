#!/usr/bin/env python3
"""
tests/web_test.py - Kiểm thử giao diện web bin/web (chạy: make itest)

Bật bin/server + 1 agent giả tự trả lời job + bin/web, rồi gọi HTTP như trình duyệt:
trang chính, đăng nhập/đăng xuất (cookie), danh sách máy (JSON), 4 loại lệnh điều khiển,
các lỗi 400/401/404/405/502, request HTTP sai định dạng, server giám sát khởi động lại.

Chỉ dùng thư viện chuẩn Python 3. In PASS/FAIL, trả mã 1 nếu có FAIL.
"""

import http.cookiejar
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.parse
import urllib.request

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from integration_test import BIN, FakeAgent, free_port, stop  # noqa: E402
from system_test import AutoAgent, run, start_server, wait_port  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
results = []


def check(name, ok, detail=""):
    results.append(ok)
    print(("PASS" if ok else "FAIL") + "  " + name + ("" if ok else "   -> " + str(detail)[:300]))


class Browser:
    """Trình duyệt giả: giữ cookie giữa các request"""

    def __init__(self, port):
        self.base = "http://127.0.0.1:%d" % port
        self.jar = http.cookiejar.CookieJar()
        self.op = urllib.request.build_opener(urllib.request.HTTPCookieProcessor(self.jar))

    def call(self, path, data=None, method=None):
        """Trả (mã HTTP, nội dung: dict nếu là JSON, str nếu không)"""
        body = urllib.parse.urlencode(data).encode() if data is not None else None
        req = urllib.request.Request(self.base + path, data=body, method=method)
        try:
            with self.op.open(req, timeout=20) as r:
                status, raw, ctype = r.status, r.read(), r.headers.get("Content-Type", "")
        except urllib.error.HTTPError as e:
            status, raw, ctype = e.code, e.read(), e.headers.get("Content-Type", "")
        text = raw.decode()
        return status, json.loads(text) if "json" in ctype else text

    def job(self, type_, host, arg=""):
        return self.call("/api/job", {"type": type_, "host": host, "arg": arg})


def raw_http(port, data, read=True):
    """Gửi byte tuỳ ý tới bin/web, trả dòng trạng thái"""
    s = socket.create_connection(("127.0.0.1", port), timeout=5)
    s.sendall(data)
    s.shutdown(socket.SHUT_WR)
    out = s.recv(4096).decode(errors="replace") if read else ""
    s.close()
    return out.split("\r\n")[0]


def start_web(srv_port, web_port, cwd=ROOT, binary=None):
    p = subprocess.Popen([binary or os.path.join(BIN, "web"), "127.0.0.1", str(srv_port), str(web_port)],
                         cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    wait_port(web_port)
    return p


def test_cli(tmp):
    web = os.path.join(BIN, "web")
    code, out = run([web])
    check("web: thieu tham so -> Usage, ma 1", code == 1 and "Usage" in out, out)
    code, out = run([web, "127.0.0.1", "5500", "0"])
    check("web: port sai -> bao loi", code == 1 and "port khong hop le" in out, out)
    # Bản sao file chạy ở thư mục không có web/index.html -> báo lỗi
    lone = os.path.join(tmp, "webcopy")
    shutil.copy(web, lone)
    code, out = run([lone, "127.0.0.1", "5500", str(free_port())], cwd=tmp)
    check("web: khong tim thay web/index.html -> bao loi", code == 1 and "index.html" in out, out)
    busy = socket.socket()
    busy.bind(("127.0.0.1", 0))
    busy.listen(1)
    code, out = run([web, "127.0.0.1", "5500", str(busy.getsockname()[1])], cwd=ROOT)
    busy.close()
    check("web: port HTTP dang bi chiem -> bao loi bind", code == 1 and "bind" in out, out)


def test_web(tmp):
    server, sport = start_server(tmp, "admin 123456\ngv01 matkhau\n")
    agent = AutoAgent(sport, "pc01")
    off = FakeAgent(sport, "pc02")
    off.close()
    wport = free_port()
    # Chạy từ thư mục khác: bin/web phải tự tìm web/index.html cạnh file chạy (../web/)
    web = start_web(sport, wport, cwd=tmp)
    b = Browser(wport)
    try:
        st, page = b.call("/")
        check("GET / -> trang HTML giao dien", st == 200 and "<title>Giám sát phòng máy</title>" in page)
        st, _ = b.call("/index.html")
        check("GET /index.html -> 200", st == 200)
        st, r = b.call("/", {"x": 1})
        check("POST / -> 405", st == 405 and r["ok"] is False)
        st, r = b.call("/khong-co")
        check("duong dan khong ton tai -> 404", st == 404)
        st, r = b.call("/api/login")
        check("GET /api/login (sai method) -> 405", st == 405)

        st, r = b.call("/api/session")
        check("chua dang nhap: session.logged_in = false, co dia chi server",
              st == 200 and r["logged_in"] is False and r["server"] == "127.0.0.1:%d" % sport, r)
        st, r = b.call("/api/agents")
        check("chua dang nhap: /api/agents -> 401", st == 401, r)
        st, r = b.job("PS", "pc01")
        check("chua dang nhap: /api/job -> 401", st == 401, r)

        st, r = b.call("/api/login", {"user": "admin", "pass": "co dau cach"})
        check("dang nhap: password co dau cach -> 400", st == 400, r)
        st, r = b.call("/api/login", {"user": "admin"})
        check("dang nhap: thieu password -> 400", st == 400, r)
        st, r = b.call("/api/login", {"user": "admin", "pass": "sai"})
        check("dang nhap: sai mat khau -> 401", st == 401 and "Sai" in r["error"], r)
        st, r = b.call("/api/login", {"user": "admin", "pass": "123456"})
        cookie = [c for c in b.jar if c.name == "sid"]
        check("dang nhap dung -> 200, cookie sid (32 ky tu hex)",
              st == 200 and r["ok"] and cookie and len(cookie[0].value) == 32, r)
        st, r = b.call("/api/session")
        check("session sau dang nhap: logged_in, user", r["logged_in"] is True and r["user"] == "admin", r)

        time.sleep(0.2)
        st, r = b.call("/api/agents")
        ag = {a["host"]: a for a in r.get("agents", [])}
        check("/api/agents: JSON danh sach may, so lieu dung",
              st == 200 and ag.get("pc01", {}).get("cpu") == 12 and ag["pc01"]["ram"] == 34 and
              ag["pc01"]["status"] == "online" and ag.get("pc02", {}).get("status") == "offline" and
              ag["pc02"]["cpu"] is None and ag["pc01"]["mem_used"] == 5570 and
              ag["pc01"]["mem_total"] == 16384 and ag["pc02"]["mem_total"] is None and
              ag["pc01"]["alert"] == [] and ag["pc02"]["alert"] == [], r)

        st, r = b.job("NOTIFY", "pc01", "Xin chào\tcả lớp")
        check("NOTIFY: 130 + noi dung UTF-8, tab -> dau cach",
              st == 200 and r["code"] == 130 and r["lines"] == ["da hien thong bao: Xin chào cả lớp"], r)
        st, r = b.job("PS", "pc01")
        check("PS: 130 + bang tien trinh", r["code"] == 130 and len(r["lines"]) == 2, r)
        st, r = b.job("POWER", "pc01", "reboot")
        check("POWER reboot: 130", r["code"] == 130 and r["lines"] == ["SIMULATED reboot"], r)
        st, r = b.job("EXEC", "pc01", "uptime")
        check("EXEC: 130 + output", r["code"] == 130 and r["lines"][0] == "ket qua cua uptime", r)
        st, r = b.job("NOTIFY", "*", "Ca lop chu y")
        check("NOTIFY * (ca phong): 1 dong moi may online",
              r["code"] == 130 and r["lines"] == ["pc01 100 OK"], r)
        st, r = b.job("NOTIFY", "pc01,pc02,pc99", "Nhieu may")
        check("NOTIFY danh sach may: ket qua tung may",
              r["code"] == 130 and r["lines"] == ["pc01 100 OK", "pc02 306 AGENT_OFFLINE",
                                                  "pc99 305 AGENT_NOT_FOUND"], r)
        st, r = b.job("PS", "pc01,pc02")
        check("PS danh sach may -> server tra 201", r["code"] == 201, r)
        st, r = b.job("KILL", "pc01", "4321")
        check("KILL: 130 + ket qua", r["code"] == 130 and
              r["lines"] == ["da ket thuc pid 4321 (sleep) bang SIGTERM"], r)
        st, r = b.job("KILL", "pc01", "999")
        check("KILL pid khong ton tai: code 309", r["code"] == 309 and r["name"] == "NO_SUCH_PROCESS", r)
        st, r = b.job("EXEC", "pc01", "cam lenh")
        check("EXEC bi tu choi: code 307, name FORBIDDEN",
              st == 200 and r["code"] == 307 and r["name"] == "FORBIDDEN" and r["lines"] == [], r)
        st, r = b.job("PS", "pc99")
        check("may khong ton tai -> code 305", r["code"] == 305, r)
        st, r = b.job("PS", "pc02")
        check("may offline -> code 306", r["code"] == 306, r)
        st, r = b.job("PS", "pc/01")
        check("hostname sai -> code 201 tu server", r["code"] == 201, r)

        bad = [("POWER", "pc01", "off"), ("NOTIFY", "pc01", "   "), ("XYZ", "pc01", "a"),
               ("EXEC", "pc01", "x" * 1000), ("PS", "a b", ""), ("KILL", "pc01", "12a"),
               ("KILL", "pc01", ""), ("KILL", "pc01", "1234567890")]
        ok = all(b.job(*x)[0] == 400 for x in bad)
        st, r = b.call("/api/job", {"type": "PS"})
        check("lenh sai (tham so POWER/KILL, noi dung trong, loai la, qua dai, host sai, thieu host) -> 400",
              ok and st == 400)

        # Cảnh báo vượt ngưỡng: máy CPU + RAM cao 2 lần liên tiếp
        st, r = b.call("/api/alerts")
        check("/api/alerts: chua co canh bao -> mang rong", st == 200 and r["alerts"] == [], r)
        hot = FakeAgent(sport, "hot01")
        hot.heartbeat(95, 92)
        hot.heartbeat(96, 93)
        time.sleep(0.2)
        st, r = b.call("/api/agents")
        ag = {a["host"]: a for a in r.get("agents", [])}
        check("/api/agents: may vuot nguong -> alert ['cpu', 'ram']",
              ag.get("hot01", {}).get("alert") == ["cpu", "ram"], r)
        st, r = b.call("/api/alerts")
        check("/api/alerts: lich su JSON (host, metric, on, value, limit)",
              st == 200 and len(r["alerts"]) == 2 and
              {(e["host"], e["metric"], e["on"], e["value"], e["limit"]) for e in r["alerts"]} ==
              {("hot01", "cpu", True, 96, 90), ("hot01", "ram", True, 93, 90)} and
              all(isinstance(e["ago"], int) for e in r["alerts"]), r)
        hot.req("QUIT")
        hot.close()
        st, r = Browser(wport).call("/api/alerts")
        check("/api/alerts chua dang nhap -> 401", st == 401, r)

        # Request HTTP sai định dạng / kết nối mở rồi đóng
        check("request HTTP sai dinh dang -> 400", raw_http(wport, b"GARBAGE\r\n\r\n").endswith("400 Bad Request"))
        raw_http(wport, b"", read=False)
        check("ket noi mo roi dong ngay: bin/web van chay", b.call("/api/session")[0] == 200)

        # Nhiều trình duyệt đăng nhập (quá MAX_SESSIONS = 16): phiên cũ nhất bị thay, không lỗi
        others = [Browser(wport) for _ in range(17)]
        ok = all(o.call("/api/login", {"user": "gv01", "pass": "matkhau"})[0] == 200 for o in others)
        check("17 phien dang nhap (vuot 16): phien moi nhat van dung duoc",
              ok and others[-1].call("/api/agents")[0] == 200)

        # Server giám sát khởi động lại: bin/web báo 502 rồi tự kết nối lại
        b.call("/api/login", {"user": "admin", "pass": "123456"})
        stop(server)
        st, r = b.call("/api/agents")
        check("server giam sat tat -> /api/agents 502", st == 502, r)
        st, r = b.job("PS", "pc01")
        check("server giam sat tat -> /api/job 502", st == 502, r)
        st, r = Browser(wport).call("/api/login", {"user": "admin", "pass": "123456"})
        check("server giam sat tat -> dang nhap 502", st == 502, r)
        server = subprocess.Popen([os.path.join(BIN, "server"), str(sport)], cwd=tmp,
                                  stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
        wait_port(sport)
        st, r = b.call("/api/agents")
        check("server chay lai -> /api/agents tu ket noi lai, 200", st == 200, r)

        # Server ngắt kết nối LIST đang giữ (vd timeout) giữa 2 lần hỏi -> tự thử lại
        stop(server)
        server = subprocess.Popen([os.path.join(BIN, "server"), str(sport)], cwd=tmp,
                                  stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
        wait_port(sport)
        st, r = b.call("/api/agents")
        check("ket noi LIST cu da chet -> tu thu lai trong cung 1 request", st == 200, r)

        st, r = b.call("/api/logout", {})
        check("dang xuat -> 200, sau do /api/agents 401",
              st == 200 and b.call("/api/agents")[0] == 401)

        code = stop(web)
        out = web.stdout.read()
        check("web: Ctrl+C -> thoat gon, ma 0; log request", code == 0 and "POST /api/job -> 200" in out,
              out[-300:])
    finally:
        stop(web)
        stop(server)
        agent.a.close()


def main():
    if not os.path.exists(os.path.join(BIN, "web")):
        print("Chua build: chay 'make' truoc")
        return 1
    tmp = tempfile.mkdtemp(prefix="webtest-")
    try:
        test_cli(tmp)
        test_web(tmp)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    failed = results.count(False)
    print("\n%d/%d PASS" % (len(results) - failed, len(results)))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
