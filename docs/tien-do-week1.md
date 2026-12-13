# Báo cáo tiến độ — Tuần 1

**Đề tài:** Hệ thống giám sát phòng máy
**Môn:** Lập trình mạng (IT4062) — lớp Sáng T3
**Thành viên:** Nguyễn Anh Nguyên (20235796), Trần Văn Tùng (20235868)
**Cập nhật lần cuối:** 13/12/2026

---

## 1. Tóm tắt

Nhóm đã hoàn thành **luồng chạy đầu-cuối**: agent kết nối và gửi heartbeat về server, admin
đăng nhập và xem được danh sách máy kèm trạng thái online/offline, % CPU, % RAM.
Sau đó đã bổ sung: **đo CPU/RAM thật** (trên Linux) và **đọc tài khoản admin từ file**.

| Hạng mục                                   | Người làm | Trạng thái |
|--------------------------------------------|-----------|:----------:|
| Khởi tạo project, Makefile, README          | Nguyên    | ✅ Xong    |
| Thiết kế giao thức ứng dụng                 | Nguyên    | ✅ Xong    |
| Xử lý truyền dòng trên TCP (line buffering) | Nguyên    | ✅ Xong    |
| Server phục vụ nhiều client bằng `select()` | Nguyên    | ✅ Xong    |
| Agent heartbeat + Admin xem danh sách máy   | Nguyên    | ✅ Xong    |
| Agent đo % CPU, % RAM thật                  | Tùng      | ✅ Xong (Linux) |
| Đọc tài khoản admin từ file                 | Tùng      | ✅ Xong    |

Quy mô hiện tại: 10 commit, khoảng 2.600 dòng (code C, Makefile, tài liệu).

---

## 2. Các commit

| #  | Commit    | Người làm | Ngày       | Nội dung |
|----|-----------|-----------|------------|----------|
| 1  | `5edc8b4` | Nguyên    | 22/11/2026 | `init: project structure, Makefile, README` |
| 2  | `7746e76` | Nguyên    | 22/11/2026 | `docs: define text-based protocol and response codes` |
| 3  | `b778eb2` | Nguyên    | 22/11/2026 | `feat(common): stream handling with line buffering` |
| 4  | `82fff51` | Nguyên    | 22/11/2026 | `feat(server): multi-client TCP server using select() and logging` |
| 5  | `bb62238` | Nguyên    | 22/11/2026 | `feat: agent heartbeat and admin LIST_AGENTS end-to-end` |
| 6  | `132e6e2` | Tùng      | 06/12/2026 | `fix(admin): avoid snprintf truncation warning when building LOGIN` |
| 7  | `59bfc0f` | Tùng      | 06/12/2026 | `fix(agent): validate hostname argument before connecting` |
| 8  | `c885598` | Tùng      | 06/12/2026 | `feat(agent): report real CPU and RAM usage from /proc` |
| 9  | `a6b3b8b` | Tùng      | 06/12/2026 | `feat(server): load admin accounts from a file` |
| 10 | `d1ad2ca` | Tùng      | 06/12/2026 | `docs: describe accounts file and real CPU/RAM reporting` |

---

## 3. Chi tiết những gì đã làm

### 3.1. Khung project (commit 1)

- Cấu trúc thư mục: `common/`, `server/`, `agent/`, `admin/`, `tests/`, `docs/`.
- `Makefile` chạy được trên macOS và Linux:
  - `make` build cả 3 chương trình vào `bin/`; `make test` chạy test; `make clean` xoá `bin/`.
  - Dùng `wildcard` nên thêm file `.c` mới không cần sửa Makefile; mọi file trong `common/`
    tự được link vào cả 3 chương trình.
- `.gitignore` loại bỏ `bin/`, `*.o`, `*.log`, file của IDE.

### 3.2. Giao thức ứng dụng (commit 2, cập nhật ở commit 5 và 10)

Tài liệu: [`docs/protocol.md`](protocol.md) — hằng số trong code: `common/protocol.h`.

- Dạng text, mỗi thông điệp 1 dòng ASCII kết thúc bằng `\r\n`, tối đa 1024 byte.
- Phản hồi dạng `MÃ_SỐ TÊN_MÃ [dữ liệu]`, chia nhóm: 1xx thành công, 2xx lỗi cú pháp,
  3xx lỗi xác thực/quyền/trạng thái, 5xx lỗi server — tổng cộng 14 mã.
- 6 lệnh đã định nghĩa và **đã cài đặt đầy đủ**:

| Lệnh          | Ai gửi       | Ý nghĩa                                   |
|---------------|--------------|-------------------------------------------|
| `HELLO`       | agent        | Đăng ký máy với server                    |
| `HEARTBEAT`   | agent        | Báo còn sống + % CPU, % RAM (5 giây/lần)  |
| `LOGIN`       | admin        | Đăng nhập                                 |
| `LOGOUT`      | admin        | Đăng xuất (giữ kết nối)                   |
| `LIST_AGENTS` | admin        | Xem danh sách máy (cần đăng nhập)         |
| `QUIT`        | agent, admin | Đóng kết nối                              |

- Có sơ đồ trình tự (ASCII) cho kịch bản agent + admin.

### 3.3. Module truyền dòng — `common/stream.c` (commit 3)

- Giải quyết vấn đề TCP là luồng byte: 1 lần `recv()` có thể nhận nửa dòng hoặc nhiều dòng dính nhau.
- Mỗi kết nối có buffer riêng 4096 byte (`struct Conn`), chỉ tách lệnh khi gặp `\r\n`.
- Các hàm: `send_all`, `send_line`, `conn_read` (gọi `recv` đúng 1 lần — dùng với `select()`),
  `conn_get_line` (không gọi `recv`), `recv_line` (bản blocking cho agent/admin).
- Dòng quá dài bị bỏ và báo lỗi, không làm hỏng các dòng sau.
- **Unit test** `tests/test_stream.c` dùng `socketpair()`, 6 trường hợp — **tất cả PASS**.

### 3.4. Server đa client — `server/` (commit 4, mở rộng ở commit 5 và 9)

- Một tiến trình, một luồng, dùng `select()` theo dõi đồng thời socket lắng nghe và tối đa
  64 client. Client thứ 65 nhận `501 SERVER_FULL`.
- Bỏ qua `SIGPIPE` → client ngắt đột ngột không làm server chết. `Ctrl+C` tắt server gọn gàng.
- Module log `common/log.c`: mỗi dòng có thời gian `[YYYY-MM-DD HH:MM:SS]`, ghi ra màn hình
  và `server.log`. Không ghi mật khẩu vào log.
- Tách file rõ ràng:
  - `main.c` — vòng lặp `select()`, accept, đọc dữ liệu, đóng kết nối.
  - `handler.c` — kiểm tra cú pháp và xử lý từng lệnh.
  - `agents.c` — bảng các máy đã biết (giữ lại cả máy offline).
  - `accounts.c` — đọc và kiểm tra tài khoản admin.
  - `client.h` — thông tin mỗi kết nối (loại client, hostname, trạng thái đăng nhập...).
- Phát hiện máy offline:
  - Ngay lập tức khi kết nối bị đóng.
  - Sau 15 giây không có heartbeat (timeout 1 giây của `select()` để kiểm tra định kỳ) →
    server chủ động đóng kết nối.
- **Tài khoản admin đọc từ file** (Tùng, commit 9): `./bin/server <port> [accounts_file]`,
  mặc định `accounts.txt`, mỗi dòng `<username> <password>`, dòng `#` là chú thích, tối đa
  32 tài khoản. Dòng sai định dạng bị bỏ qua; không mở được file hoặc không có tài khoản
  hợp lệ nào thì server dừng ngay.

### 3.5. Agent — `agent/main.c` (commit 5, mở rộng ở commit 7 và 8)

- `./bin/agent <server_ip> <port> [hostname]`
- Lấy hostname bằng `gethostname()`, IP bằng `getsockname()`, gửi `HELLO`, chờ `100 OK`.
- Cứ 5 giây gửi `HEARTBEAT`.
- **CPU/RAM thật** (Tùng, commit 8):
  - % CPU từ `/proc/stat`: lấy hiệu số giữa 2 lần đọc, `(Δtổng − Δrảnh) / Δtổng × 100`.
  - % RAM từ `/proc/meminfo`: `(MemTotal − MemAvailable) / MemTotal × 100`.
  - Chỉ có trên **Linux**; trên macOS không có `/proc` nên vẫn dùng số ngẫu nhiên để demo.
- **Kiểm tra hostname** truyền vào trước khi kết nối (Tùng, commit 7): sai thì báo lỗi và thoát.
- Phát hiện ngay khi server đóng kết nối; `Ctrl+C` gửi `QUIT` rồi thoát.

### 3.6. Admin — `admin/main.c` (commit 5, sửa ở commit 6)

- `./bin/admin <server_ip> <port>`, menu số: 1. Đăng nhập · 2. Xem danh sách · 3. Đăng xuất · 0. Thoát.
- In danh sách máy thành bảng: `STT | Hostname | Trạng thái | CPU | RAM`.
- Tài khoản mặc định trong `accounts.txt`: `admin` / `123456`.
- Tùng sửa cảnh báo `-Wformat-truncation` khi ghép lệnh `LOGIN` (commit 6).

---

## 4. Kiểm thử đã thực hiện

| Loại kiểm thử                         | Nội dung                                                        | Kết quả |
|---------------------------------------|-----------------------------------------------------------------|:-------:|
| Unit test (`make test`)               | Dòng trọn vẹn, bị cắt, dính nhau, cắt giữa `\r\n`, quá dài, đóng kết nối | 6/6 PASS |
| Nhiều client cùng lúc                 | 3 client song song, ngắt đột ngột, đủ 64 kết nối → client 65 bị từ chối | PASS |
| Lỗi giao thức                         | Sai số tham số, sai định dạng, sai thứ tự lệnh, sai quyền       | 33/33 PASS |
| Demo đầu-cuối                         | 1 server + 2 agent + 1 admin: đăng nhập sai/đúng, xem danh sách, tắt agent → offline sau 15 giây, agent kết nối lại → online | PASS |
| File tài khoản (sau commit 9)         | File có 2 tài khoản + 1 dòng sai → đọc được 2; file không tồn tại → server báo lỗi và thoát; đăng nhập bằng tài khoản thứ 2 trong file | PASS |
| Hostname sai (sau commit 7)           | `./bin/agent ... 'pc 01'` → báo lỗi, thoát trước khi kết nối    | PASS |
| Build                                 | `make` với `-Wall -Wextra`                                      | 0 warning |

Các bước kiểm thử thủ công và kịch bản demo được ghi trong [`README.md`](../README.md)
(mục "Kiểm thử thủ công" và "Demo").

> Lưu ý: các kiểm thử trên mới chạy trên **macOS**. Phần đo CPU/RAM thật bằng `/proc`
> **chưa được kiểm thử** vì cần máy Linux. Chưa thử với nhiều máy thật trong mạng LAN.

---

## 5. Hạn chế hiện tại

1. **CPU/RAM thật chỉ có trên Linux**; trên macOS vẫn là số ngẫu nhiên. Heartbeat đầu tiên
   cho % CPU trung bình kể từ lúc bật máy, từ lần thứ 2 mới là số thực tế.
2. **Mật khẩu gửi dạng rõ** (plain text) và lưu dạng rõ trong `accounts.txt`, chưa mã hoá.
3. **Cảnh báo khi đọc `accounts.txt` không được ghi vào `server.log`** (chỉ in ra màn hình),
   vì server đọc file tài khoản trước khi mở file log.
4. **`LIST_AGENTS` trả về trên 1 dòng** (tối đa 1024 byte) → chỉ chứa được khoảng 12–40 máy;
   nhiều hơn sẽ bị cắt bớt (admin có in cảnh báo).
5. Admin mới chỉ **xem**, chưa **điều khiển** được máy.

---

## 6. Kế hoạch tiếp theo

- [x] Agent lấy % CPU, % RAM thật trên Linux (`/proc/stat`, `/proc/meminfo`) — Tùng
- [x] Đọc danh sách tài khoản admin từ file cấu hình — Tùng
- [ ] Kiểm thử phần CPU/RAM thật trên máy Linux.
- [ ] (Tuỳ chọn) Đo CPU/RAM thật trên macOS (`host_statistics`, `sysctl`).
- [ ] Ghi cảnh báo đọc `accounts.txt` vào `server.log` (mở log trước khi đọc tài khoản).
- [ ] Đổi phản hồi `LIST_AGENTS` sang dạng nhiều dòng để hỗ trợ phòng lab lớn.
- [ ] Thêm lệnh điều khiển máy từ admin (vd gửi thông báo, khoá máy, tắt máy) — cần thiết kế thêm lệnh
      server chuyển tiếp từ admin xuống agent.
- [ ] Kiểm thử trên nhiều máy thật trong cùng mạng LAN.
- [ ] Bắt đầu viết báo cáo (kiến trúc, giao thức, kết quả kiểm thử).
