# Hệ thống giám sát phòng máy

Bài tập lớn môn **Lập trình mạng (IT4062)** — lớp Sáng T3, Đại học Bách khoa Hà Nội.

## Thành viên

| Họ và tên          | MSSV     |
|--------------------|----------|
| Nguyễn Anh Nguyên  | 20235796 |
| Trần Văn Tùng      | 20235868 |

## Mô tả

Hệ thống gồm 4 chương trình viết bằng C, giao tiếp với nhau qua TCP:

- **agent**: chạy trên từng máy trong phòng lab, thu thập và gửi thông tin máy
  (tên máy, trạng thái, ...) định kỳ về server.
- **server**: chương trình trung tâm, nhận kết nối TCP đồng thời từ nhiều agent
  và admin, lưu trạng thái các máy và chuyển tiếp lệnh điều khiển.
- **admin**: client dòng lệnh cho quản trị viên, dùng để xem danh sách / trạng thái
  các máy và gửi lệnh điều khiển tới máy.
- **web**: giao diện web cho quản trị viên (dashboard trên trình duyệt). Là 1 HTTP server
  nhỏ tự viết bằng socket + pthread, đóng vai 1 admin của server (dùng đúng giao thức trên).

## Kiến trúc

```
  +---------+
  | agent 1 |----+
  +---------+    |
                 |   TCP    +----------+   TCP    +---------+
  +---------+    +--------->|          |<---------|  admin  |
  | agent 2 |-------------->|  server  |          +---------+
  +---------+    +--------->|          |   TCP    +---------+   HTTP   +------------+
                 |          +----------+<---------|   web   |<---------| trình duyệt|
  +---------+    |                                +---------+          +------------+
  | agent N |----+
  +---------+
```

## Tài liệu

- [docs/huong-dan-lap-trinh.md](docs/huong-dan-lap-trinh.md): project được lập trình như thế nào
  (kiến trúc, từng module, kỹ thuật lập trình mạng, cách thêm lệnh mới)
- [docs/protocol.md](docs/protocol.md): đặc tả giao thức
- [docs/kiem-thu.md](docs/kiem-thu.md): kiểm thử, coverage, load test

## Cấu trúc thư mục

```
.
├── common/     # Code dùng chung: giao thức, truyền dòng, log, kết nối TCP (getaddrinfo)
├── server/     # Mã nguồn server
│   ├── main.c      # Vòng lặp select(), quản lý kết nối
│   ├── handler.c   # Xử lý từng lệnh của giao thức
│   ├── agents.c    # Danh sách máy (online/offline, CPU, RAM)
│   ├── jobs.c      # Chuyển tiếp lệnh điều khiển admin -> agent và kết quả về
│   └── accounts.c  # Đọc tài khoản admin từ file
├── agent/      # Mã nguồn agent
│   ├── main.c      # Đăng ký, heartbeat, nhận JOB
│   ├── sysinfo.c   # Đọc % CPU, % RAM thật: /proc (Linux), API Mach (macOS)
│   └── jobs.c      # Thực hiện NOTIFY, PS, POWER, EXEC, KILL (fork + pipe, timeout 5s)
├── admin/      # Mã nguồn admin
│   └── main.c
├── web/        # Giao diện web (bin/web)
│   ├── main.c      # HTTP server (thread mỗi kết nối), phiên đăng nhập, các API JSON
│   ├── http.c      # Đọc request HTTP, form, trả response, ghép JSON
│   ├── upstream.c  # Kết nối tới server giám sát (LOGIN, LIST_AGENTS, lệnh điều khiển)
│   └── index.html  # Trang dashboard (HTML/CSS/JavaScript thuần, không thư viện ngoài)
├── tests/      # Unit test C, kiểm thử tích hợp/hệ thống, coverage, load test (Python)
├── docs/       # Tài liệu: hướng dẫn lập trình, giao thức, kiểm thử, báo cáo tiến độ
├── deploy/     # Deploy server lên AWS EC2 (hướng dẫn + file systemd)
├── accounts.txt  # Tài khoản admin của server
├── Makefile
├── README.md
└── .gitignore
```

## Build

Yêu cầu: `gcc` (hoặc clang trên macOS) và `make`. Chạy được trên macOS và Linux.

```bash
make            # build cả 4 chương trình vào thư mục bin/
make server     # chỉ build server (tương tự: make agent, make admin, make web)
make test       # 5 bộ unit test C (306 test, ~5 giây)
make itest      # kiểm thử tích hợp + hệ thống: server, agent, admin, web thật (cần python3, ~1,5 phút)
make coverage   # đo độ phủ code bằng gcov, yêu cầu >= 90% (~1,5 phút)
make loadtest   # kiểm thử chịu tải server (~30 giây)
make clean      # xoá thư mục bin/ và build/
```

## Chạy

```bash
./bin/server [--agent-key FILE] [--cpu-alert N] [--ram-alert N] <port> [accounts_file]
                                     # vd: ./bin/server 5500
./bin/agent  [--allow-exec] [--allow-power] [--no-popup] [--key-file FILE] [--recv-dir DIR]
             <server> <port> [hostname]
                                     # vd: ./bin/agent 127.0.0.1 5500
./bin/admin  <server> <port>         # vd: ./bin/admin 127.0.0.1 5500
./bin/web    <server> <port> [http_port]  # vd: ./bin/web 127.0.0.1 5500 -> http://localhost:8080
```

`<server>` của agent/admin là IP hoặc tên miền (vd tên DNS public của EC2).

- `agent`: `hostname` tuỳ chọn, mặc định lấy tên máy (`gethostname`). Chỉ cần truyền khi chạy
  nhiều agent trên cùng 1 máy, vì server không cho 2 agent online trùng hostname.
- `server`: đọc tài khoản admin từ `accounts.txt` (hoặc file truyền vào), mỗi dòng
  `<username> <password>`, dòng bắt đầu bằng `#` là chú thích. Không đọc được file thì
  server báo lỗi và không chạy. Vì đường dẫn mặc định tính từ thư mục đang chạy lệnh,
  hãy chạy server từ thư mục gốc của project.
- **Xác thực agent** (khoá chung `agent.key`): tạo 1 lần rồi chép file này sang mọi máy lab.
  ```bash
  openssl rand -hex 16 > agent.key && chmod 600 agent.key
  ```
  Server và agent tự đọc `agent.key` trong thư mục đang chạy (hoặc chỉ định bằng
  `--agent-key` / `--key-file`). Agent sai/thiếu khoá bị từ chối (`301`) và server ghi log.
  Không có `agent.key` thì server **không** kiểm tra khoá (chỉ để thử, server in cảnh báo).
  File `agent.key` nằm trong `.gitignore`, không bao giờ commit.
- **Cảnh báo vượt ngưỡng**: máy có CPU hoặc RAM ≥ 90% trong 2 heartbeat liên tiếp bị đánh dấu
  cảnh báo (cột "Canh bao" ở admin, thẻ đỏ + nhật ký trên web, ghi `server.log`). Đổi ngưỡng:
  `./bin/server --cpu-alert 80 --ram-alert 85 5500`. Lịch sử: menu `9` của admin.
- `agent`: gửi % CPU và % RAM **thật** của máy. Linux: đọc `/proc/stat`, `/proc/meminfo`.
  macOS (không có `/proc`): hỏi kernel qua API Mach (`host_statistics`); % RAM tính như
  "Memory Used" của Activity Monitor. Nhiều agent chạy trên cùng 1 máy sẽ báo cùng 1 số.
  Kèm theo số MB RAM đã dùng / tổng, để admin và giao diện web hiện dạng "11,0 / 16,0 GB".
- `agent` — quyền điều khiển (mặc định an toàn):
  - `--allow-exec`: cho admin chạy lệnh (`EXEC`). Không có cờ → trả `307 FORBIDDEN`.
    Lệnh chạy bằng `/bin/sh -c`, tối đa 5 giây (quá thì bị kill), tối đa 200 dòng output.
  - `--allow-power`: tắt/khởi động lại **thật** (cần chạy agent bằng `sudo`).
    Không có cờ → chỉ giả lập, trả `SIMULATED shutdown|reboot`.
  - `--no-popup`: thông báo (`NOTIFY`) chỉ in ra terminal của agent. Mặc định agent hiện thêm
    popup (`osascript` trên macOS, `notify-send` trên Linux nếu có).
  - `--recv-dir DIR`: thư mục lưu file admin gửi xuống (mặc định `received/`, tự tạo).
- `admin`: tài khoản mặc định trong `accounts.txt` là `admin` / `123456`. Menu:
  `1` đăng nhập · `2` xem danh sách · `3` gửi thông báo · `4` xem tiến trình ·
  `5` tắt/khởi động lại · `6` chạy lệnh từ xa · `7` đăng xuất ·
  `8` kết thúc tiến trình (theo PID xem ở mục 4) · `9` xem cảnh báo ·
  `10` gửi file xuống máy · `0` thoát.
  Ở các mục điều khiển, chọn máy bằng STT của lần xem danh sách gần nhất hoặc gõ hostname.
  Mục 3 (thông báo) chọn được nhiều máy: `1,3,lab1-pc05`, hoặc `*` = cả phòng; kết quả hiện
  từng máy (OK / offline / không tồn tại...).
  Mục 5, 6, 8 hỏi xác nhận `y/n` trước khi gửi.
  Mục 10 gửi 1 file (tối đa 10 MB, vd đề thi) tới máy trạm: nội dung mã hoá Base64, kiểm tra
  CRC-32; máy trạm lưu vào `received/<tên_file>`. Giao diện web chưa hỗ trợ gửi file.

- `web`: giao diện web, mở `http://localhost:8080` (hoặc `http_port`) trên trình duyệt, đăng nhập
  bằng tài khoản admin của server. Chạy từ thư mục gốc của project (để đọc `web/index.html`).
  Chỉ nghe trên `127.0.0.1` (trình duyệt cùng máy) vì không mã hoá. Server ở AWS thì chạy
  `bin/web` trên laptop: `./bin/web <IP-EC2> 5500`.

Server ghi log ra màn hình và vào file `server.log` (trong thư mục đang chạy lệnh).
Nhấn `Ctrl+C` để tắt server.

## Kiểm thử tự động

Chi tiết và kết quả đo: [docs/kiem-thu.md](docs/kiem-thu.md).

| Lệnh | Kết quả (macOS, M1) |
|------|---------------------|
| `make test` | 306/306 PASS |
| `make itest` | 189/189 PASS |
| `make coverage` | Unit test 96,8% (các module) · Tổng 95,5% (toàn bộ code) |
| `make loadtest` | 13/13 PASS: 64 kết nối cùng lúc, ~16.000 lệnh admin/giây, p99 < 0,5 ms, không rò rỉ RAM |

## Kiểm thử thủ công

Dùng `nc` (netcat) đóng vai client. **Chú ý:** giao thức yêu cầu mỗi dòng kết thúc bằng `\r\n`,
còn `nc` mặc định chỉ gửi `\n`, nên phải thêm cờ để `nc` gửi CRLF:

- macOS: `nc -c localhost 5500`
- Linux (netcat-openbsd): `nc -C localhost 5500`

Thiếu cờ này thì server không thấy dòng hoàn chỉnh và sẽ không phản hồi.

**Các bước:**

1. Terminal 1 — chạy server:
   ```bash
   make
   ./bin/server 5500
   ```
2. Terminal 2, 3, 4 — mỗi terminal mở 1 client:
   ```bash
   nc -c localhost 5500
   ```
   Server in `connect 127.0.0.1:<port> (slot N)` cho mỗi client.
3. Ở các client, gõ lệnh linh tinh, vd `abc`, `hello world`.
   Mỗi lệnh nhận `200 UNKNOWN_CMD`; server log `127.0.0.1:<port> -> abc`.
4. Gõ `QUIT now` → `201 BAD_SYNTAX` (QUIT không có tham số), kết nối vẫn giữ.
5. Gõ `QUIT` → nhận `101 BYE`, server đóng kết nối, log `disconnect ... (quit)`.
6. Ở 1 client khác, nhấn `Ctrl+C` để tắt `nc` đột ngột.
   Server log `disconnect ... (closed by peer)` và **không crash**.
7. Ở client còn lại, gõ tiếp vài lệnh → vẫn nhận phản hồi bình thường.
8. Ở terminal server, nhấn `Ctrl+C` → server log `shutting down` và thoát.
9. Xem lại log: `cat server.log`.

**Kết quả mong đợi:** server phục vụ đồng thời nhiều client, client này thoát (dù đúng cách
hay đột ngột) không ảnh hưởng client khác. Khi đã có đủ `MAX_CLIENTS` = 64 kết nối,
client tiếp theo nhận `501 SERVER_FULL` và bị đóng ngay.

## Demo

Kịch bản demo luồng end-to-end: 1 server, 2 agent, 1 admin, mỗi chương trình 1 terminal.
Chạy trên 1 máy nên 2 agent phải đặt hostname khác nhau (`pc01`, `pc02`).
Nếu chạy trên nhiều máy thật, thay `127.0.0.1` bằng IP của máy chạy server.

1. **Terminal 1 — server:**
   ```bash
   make
   ./bin/server 5500
   ```
2. **Terminal 2 — agent 1:**
   ```bash
   ./bin/agent 127.0.0.1 5500 pc01
   ```
   Agent in `<- 100 OK`, `dang ky thanh cong`, rồi cứ 5 giây in 1 dòng `-> HEARTBEAT pc01 cpu=.. ram=..`.
   Server log `agent pc01 (127.0.0.1) online`.
3. **Terminal 3 — agent 2:**
   ```bash
   ./bin/agent 127.0.0.1 5500 pc02
   ```
4. **Terminal 4 — admin:**
   ```bash
   ./bin/admin 127.0.0.1 5500
   ```
   - Chọn `2` khi chưa đăng nhập → `Ban can dang nhap truoc.`
   - Chọn `1`, nhập `admin` / `sai` → `Sai username hoac password.` (server log `login failed`)
   - Chọn `1`, nhập `admin` / `123456` → `Dang nhap thanh cong.`
   - Chọn `2` → bảng có cả `pc01` và `pc02` đều `online`, kèm % CPU và RAM:
     ```
     STT  | Hostname             | Trang thai | CPU   | RAM   | IP              | Lan cuoi
     -----+----------------------+------------+-------+-------+-----------------+---------
     1    | pc01                 | online     | 79%   | 42%   | 127.0.0.1       | 2s truoc
     2    | pc02                 | online     | 77%   | 50%   | 127.0.0.1       | 1s truoc
     ```
5. **Tắt 1 agent:** ở Terminal 3 (pc02), có 2 cách:
   - `Ctrl+C`: agent gửi `QUIT` rồi thoát → server chuyển `pc02` sang offline **ngay lập tức**
     (log `agent pc02 ... offline: quit`).
   - `Ctrl+Z` (tạm dừng tiến trình, kết nối vẫn mở nhưng ngừng gửi heartbeat) → minh hoạ
     **timeout**: sau hơn 15 giây server log `agent pc02 ... offline: heartbeat timeout` và
     chủ động đóng kết nối. (Gõ `fg` để chạy tiếp, agent sẽ báo mất kết nối và thoát.)
6. **Chờ hơn 15 giây**, ở admin chọn `2` lại → `pc02` hiện `offline`, CPU/RAM là `-`;
   `pc01` vẫn `online` với số liệu mới.
7. Chạy lại `./bin/agent 127.0.0.1 5500 pc02` → `pc02` trở lại `online`.
   Thử chạy thêm 1 agent `pc01` nữa → bị từ chối `304 HOSTNAME_IN_USE`.
8. Ở admin chọn `7` (đăng xuất), rồi `0` (thoát, nhận `101 BYE`).
9. Xem toàn bộ sự kiện trong `server.log`.

### Demo điều khiển máy (mục 3–6 của admin)

Để thử cả `EXEC`, chạy agent pc01 với `--allow-exec`:
`./bin/agent --allow-exec 127.0.0.1 5500 pc01`. Sau khi đăng nhập và xem danh sách (bước 4 ở trên):

- Chọn `3`, máy `1`, nội dung `Het gio thuc hanh` → máy pc01 hiện thông báo, admin nhận kết quả.
- Chọn `4`, máy `1` → bảng tiến trình của pc01.
- Chọn `5`, máy `1`, `2` (reboot), `y` → agent mặc định chỉ **giả lập** (`SIMULATED reboot`).
  Chạy agent với `--allow-power` mới tắt/khởi động lại thật.
- Chọn `6`, máy `1` (pc01, có `--allow-exec`), câu lệnh `uptime`, `y` → output của lệnh và
  dòng cuối `[exit code 0]`. Thử `sleep 30` → sau 5 giây nhận `[killed after 5s]`.
- Chọn `6`, máy `2` (pc02, không có cờ) → agent từ chối (`307`, admin in "May tu choi lenh nay").
- Chọn `4`, gõ hostname `pc99` → "Khong tim thay may nay" (`305`); chọn máy đang offline → `306`.
- Server ghi log mọi lệnh điều khiển, gồm cả câu lệnh `EXEC` đầy đủ:
  `admin 'admin' -> pc01: EXEC uptime (job #4)`. Terminal của agent cũng in mọi `JOB` nhận được.

### Demo bằng giao diện web

Chạy server và các agent như trên, rồi ở terminal khác:

```bash
./bin/web 127.0.0.1 5500
```

Mở `http://localhost:8080`, đăng nhập `admin` / `123456`:

- Thống kê tổng số máy / online / offline / CPU trung bình; mỗi máy 1 thẻ với thanh CPU, RAM
  (xanh < 50%, vàng < 80%, đỏ ≥ 80%) và biểu đồ CPU 1 phút gần nhất. Tự cập nhật 2 giây/lần.
- Tìm máy theo tên/IP, lọc online/offline.
- Nút trên mỗi máy: **Thông báo**, **Tiến trình**, **Nguồn** (tắt/khởi động lại, có xác nhận),
  **Lệnh** (EXEC, có xác nhận). Kết quả hiện trong hộp thoại kèm thời gian phản hồi.
- **Thông báo cả phòng**: gửi cùng lúc tới mọi máy online (mỗi máy 1 job, chạy song song).
- Nhật ký hoạt động: máy online/offline, máy mới kết nối, mọi lệnh đã gửi và kết quả.
- Tắt 1 agent → thẻ máy chuyển xám (offline) sau tối đa 15 giây; nút điều khiển bị khoá.

## Deploy lên AWS

Server chạy trên EC2 (Ubuntu, systemd), agent và admin kết nối tới IP/tên DNS public của EC2.
Security Group chỉ mở port 5500 cho IP của nhóm và phòng lab. Xem hướng dẫn từng bước:
[deploy/aws-setup.md](deploy/aws-setup.md).

## Tiến độ

- [x] Khởi tạo project
- [x] Thiết kế giao thức (xem [docs/protocol.md](docs/protocol.md))
- [x] Xử lý truyền dòng (`common/stream.c`, kiểm tra bằng `make test`)
- [x] Server đa client (`select()`, log vào `server.log`)
- [x] Agent heartbeat + Admin xem danh sách (xem mục [Demo](#demo))
- [x] Agent đo CPU/RAM thật (Linux), tài khoản admin đọc từ file
- [x] Giao thức v2: `LIST_AGENTS` nhiều dòng, lệnh điều khiển `NOTIFY`/`PS`/`POWER`/`EXEC`
- [x] Server chuyển tiếp lệnh điều khiển (job) + admin menu điều khiển (`make itest`)
- [x] Agent thực hiện lệnh điều khiển (`JOB` → `OUT`/`END`, `--allow-power`, `--allow-exec`)
- [x] Agent/admin kết nối bằng tên miền (`getaddrinfo`)
- [x] Hướng dẫn + file systemd để deploy server lên AWS EC2 ([deploy/](deploy/))
- [x] Unit test đầy đủ, coverage > 90% (`make coverage`), load test (`make loadtest`)
- [x] Giao diện web (`bin/web`): dashboard trên trình duyệt, đủ 4 lệnh điều khiển
- [x] Xác thực agent bằng khoá chung, `KILL` tiến trình, `NOTIFY` nhiều máy
- [x] Cảnh báo vượt ngưỡng CPU/RAM (`ALERTS`), truyền file xuống máy trạm (`PUT`)
- [ ] Deploy thật lên EC2 và kiểm thử theo [deploy/aws-setup.md](deploy/aws-setup.md) mục 7
