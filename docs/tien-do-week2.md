# Báo cáo tiến độ — Tuần 2

**Đề tài:** Hệ thống giám sát phòng máy
**Môn:** Lập trình mạng (IT4062) — lớp Sáng T3
**Thành viên:** Nguyễn Anh Nguyên (20235796), Trần Văn Tùng (20235868)
**Cập nhật lần cuối:** 21/12/2026

---

## 1. Tóm tắt

Tuần 2 hoàn thành phần **điều khiển máy từ admin**, đủ 4 chức năng: gửi thông báo, xem tiến
trình, tắt/khởi động lại, chạy lệnh từ xa. Luồng đầu-cuối admin → server → agent → server →
admin đã chạy với **agent thật** và được kiểm thử tự động (`make itest`, 55/55 PASS).
Đã chuẩn bị đủ tài liệu và file systemd để **deploy server lên AWS EC2**, nhưng chưa deploy thật.

| Hạng mục                                              | Trạng thái |
|-------------------------------------------------------|:----------:|
| Giao thức v2: phản hồi nhiều dòng, cơ chế job          | ✅ Xong    |
| `LIST_AGENTS` nhiều dòng (không giới hạn ~12–40 máy)  | ✅ Xong    |
| Server chuyển tiếp job, timeout, agent mất kết nối     | ✅ Xong    |
| Admin menu điều khiển (mục 3–6, xác nhận y/n)         | ✅ Xong    |
| Agent thực hiện `NOTIFY`, `PS`, `POWER`, `EXEC`        | ✅ Xong    |
| Agent/admin kết nối bằng tên miền (`getaddrinfo`)      | ✅ Xong    |
| Kiểm thử tích hợp tự động (`make itest`)              | ✅ Xong    |
| Hướng dẫn deploy AWS + file systemd                    | ✅ Xong    |
| Deploy thật lên EC2, kiểm thử CPU/RAM trên Linux       | ⏳ Chưa    |
| Báo cáo, slide, kịch bản demo                          | ⏳ Chưa    |

> Theo kế hoạch ban đầu, phần agent thực hiện job, `getaddrinfo` và deploy là của Tùng.
> Tuần này các phần đó được Nguyên làm luôn; phần còn lại dự kiến Tùng làm: deploy thật lên EC2, kiểm thử
> trên Linux và slide.

---

## 2. Các commit tuần 2

| #  | Commit    | Ngày       | Nội dung |
|----|-----------|------------|----------|
| 1  | `7a26f99` | 13/12/2026 | `docs: protocol v2 with multi-line responses and remote control jobs` |
| 2  | `9c2ef2e` | 13/12/2026 | `feat: multi-line LIST_AGENTS response` |
| 3  | `c52585e` | 13/12/2026 | `fix(server): open log before loading accounts` |
| 4  | `5f6156b` | 13/12/2026 | `feat(server): forward control jobs between admin and agent` |
| 5  | `c113ba1` | 13/12/2026 | `test: integration tests for server job routing` |
| 6  | `52fcf41` | 13/12/2026 | `feat(admin): remote control menu for NOTIFY, PS, POWER, EXEC` |
| 7  | `7a79c1e` | 13/12/2026 | `docs: README for remote control menu and integration tests` |
| 8  | `b0f13e6` | 21/12/2026 | `feat(common): connect by hostname using getaddrinfo` |
| 9  | `40abff8` | 21/12/2026 | `feat(agent): execute NOTIFY, PS, POWER, EXEC jobs with permission flags` |
| 10 | `ae3859c` | 21/12/2026 | `test: integration tests with real agents executing jobs` |
| 11 | `65e685e` | 21/12/2026 | `deploy: AWS EC2 setup guide and systemd services` |

---

## 3. Chi tiết

### 3.1. Giao thức v2 ([`docs/protocol.md`](protocol.md))

- **Phản hồi nhiều dòng**: `<mã> <TÊN> <n>` rồi đúng `n` dòng. Dùng cho `120 LIST` và `130 RESULT`.
- **Tham số "phần còn lại của dòng"**: nội dung `NOTIFY` và câu lệnh `EXEC` được chứa dấu cách.
- **Cơ chế job**: admin gửi lệnh → server cấp `job_id`, gửi `JOB <id> ...` cho agent → agent trả
  `OUT <id> ...` (0..n dòng) rồi `END <id> <mã> <TÊN>` → server gửi kết quả cho admin.
- 6 mã mới: `130 RESULT`, `305 AGENT_NOT_FOUND`, `306 AGENT_OFFLINE`, `307 FORBIDDEN`,
  `308 BUSY`, `502 AGENT_TIMEOUT` (tổng 20 mã).

### 3.2. Server (`server/jobs.c`, `handler.c`, `main.c`)

- Bảng job: mỗi job giữ admin, agent, hạn chót và tối đa 200 dòng output (cấp phát động).
- Mỗi admin chỉ có 1 job đang chờ; lệnh khác trong lúc chờ → `308 BUSY`.
- Quá 10 giây không có `END` → `502`; agent mất kết nối giữa job → `306`; admin thoát → huỷ job.
- Ghi log mọi lệnh điều khiển, `EXEC` ghi đầy đủ câu lệnh. Không bao giờ ghi mật khẩu.
- Kiểm tra bằng `leaks` (macOS): **0 leak** sau các kịch bản cắt output, agent/admin thoát giữa job.

### 3.3. Agent (`agent/jobs.c`)

| Job      | Cách làm |
|----------|----------|
| `NOTIFY` | In khung thông báo ra terminal + popup (`osascript` trên macOS, `notify-send` trên Linux). Popup chạy bằng 2 lần `fork()` nên agent không phải chờ và không để lại zombie. Nội dung truyền làm tham số riêng, không qua shell → không bị chèn lệnh. |
| `PS`     | `ps` sắp xếp theo %CPU, lấy dòng tiêu đề + 50 tiến trình. |
| `POWER`  | Mặc định **giả lập** (`SIMULATED reboot`). Cờ `--allow-power` mới chạy `shutdown` thật (cần root). |
| `EXEC`   | Mặc định **từ chối** (`307`). Cờ `--allow-exec` mới chạy `/bin/sh -c <lệnh>`. |

Hàm `run_command()` dùng chung cho `PS`, `EXEC`, `POWER`:

- `fork()` + `pipe()`; tiến trình con nối stdout/stderr vào pipe, stdin vào `/dev/null`.
- Tiến trình con ở **nhóm tiến trình riêng** (`setpgid`): khi quá 5 giây, agent `kill` cả nhóm,
  nên các lệnh con (vd `sleep` trong `sh -c`) cũng bị dừng.
- Agent đọc pipe bằng `select()` có timeout, tách từng dòng, đổi ký tự điều khiển thành dấu cách,
  cắt dòng quá dài cho vừa `MAX_LINE` (không cắt giữa ký tự UTF-8).
- Tối đa 200 dòng: 198 dòng output + `... (output bi cat)` (nếu có) + `[exit code n]` hoặc
  `[killed after 5s]`.
- Socket tới server có cờ `FD_CLOEXEC` → lệnh con không giữ kết nối của agent.

### 3.4. Kết nối bằng tên miền (`common/net.c`)

`tcp_connect(host, port)` dùng `getaddrinfo()`, nhận cả IP lẫn tên DNS (cần cho DNS public của
EC2). Agent và admin dùng chung hàm này thay cho 2 bản `inet_pton` cũ.

### 3.5. Deploy AWS ([`deploy/`](../deploy/))

- [`aws-setup.md`](../deploy/aws-setup.md): tạo EC2 Ubuntu 24.04 `t3.micro`, Security Group chỉ
  mở 22 và 5500 cho IP của nhóm (thêm IP phòng lab lúc demo), cài đặt, kiểm thử, chi phí, lỗi thường gặp.
- `monitor-server.service`: systemd, tự chạy khi boot, `Restart=on-failure`, file tài khoản
  để **ngoài repo** (`~/monitor-accounts.txt`, mật khẩu riêng, `chmod 600`).
- `monitor-agent.service` (tuỳ chọn): 1 agent trên chính EC2 để kiểm tra CPU/RAM thật từ `/proc`.

---

## 4. Kiểm thử

| Loại | Nội dung | Kết quả |
|------|----------|:-------:|
| Unit test (`make test`) | Module truyền dòng | PASS |
| Tích hợp, agent giả lập (`make itest`) | LIST nhiều dòng; lỗi 201/300/305/306/307/308; NOTIFY/PS/POWER/EXEC; cắt 250 → 200 dòng; agent mất kết nối giữa job; admin thoát khi đang chờ; timeout 502; 2 admin song song; log không chứa mật khẩu | PASS |
| Tích hợp, agent thật (`make itest`) | Kết nối qua tên `localhost`; NOTIFY; PS; POWER giả lập; EXEC bị 307 khi không có cờ; stdout + stderr + exit code; tab → dấu cách; 500 dòng → 200; dòng 3000 ký tự bị cắt vừa `MAX_LINE`; `sleep 30` bị kill sau 5 giây, không còn tiến trình sót; agent vẫn online sau đó | PASS |
| Tổng `make itest` | | **55/55 PASS** |
| Build | clang và GCC 16 (`-Wall -Wextra`, cả `-O2`) | 0 warning |
| Bộ nhớ server | `leaks --atExit` sau các kịch bản job | 0 leak |

> **Chưa kiểm thử:** chạy trên Linux (CPU/RAM thật, `notify-send`, `ps --sort`), `--allow-power`
> thật (cần root, sẽ tắt máy), deploy và kết nối qua Internet tới EC2.

---

## 5. Hạn chế

1. **Giao thức chưa mã hoá**: mật khẩu và lệnh `EXEC` đi dạng rõ. Giảm thiểu bằng Security Group
   chỉ mở cho IP tin cậy, `EXEC`/`POWER` phải bật bằng cờ ở agent và mọi lệnh đều có log.
2. Trong lúc chạy `PS`/`EXEC` (≤ 5 giây) agent không gửi heartbeat; không ảnh hưởng vì timeout là 15 giây.
3. `POWER` thật: agent có thể bị tắt trước khi kịp gửi `END` → admin nhận `306 AGENT_OFFLINE`.
4. Agent thoát khi mất kết nối server, chưa tự kết nối lại (trên EC2 dùng `Restart=always` của systemd).
5. Popup `NOTIFY` không báo được là có hiện thật hay không (vd máy không có màn hình).

---

## 6. Kế hoạch còn lại (22–27/12)

- [ ] Deploy thật lên EC2 theo `deploy/aws-setup.md`, chạy bảng kiểm thử mục 7 — Tùng
- [ ] Chạy `make itest` trên Linux (EC2) để kiểm tra phần `/proc`, `ps --sort` — Tùng
- [ ] Demo thật: server EC2, agent ở ≥ 2 máy khác nhau, admin từ mạng khác — cả nhóm (24/12)
- [ ] Báo cáo: kiến trúc, giao thức, `select()`, cơ chế job, deploy, kiểm thử, hạn chế — Nguyên
- [ ] Slide + kịch bản demo — Tùng
- [ ] Tập dượt demo (27/12)
