# Hướng dẫn lập trình: Hệ thống giám sát phòng máy

Tài liệu giải thích **project được lập trình như thế nào**: kiến trúc, từng module, các kỹ thuật
lập trình mạng đã dùng và lý do chọn. Dành cho thành viên nhóm khi đọc/sửa code, và làm tư liệu
cho báo cáo.

- Giao thức chi tiết (cú pháp từng lệnh, mã lỗi): [protocol.md](protocol.md)
- Kiểm thử, coverage, load test: [kiem-thu.md](kiem-thu.md)
- Cách build/chạy/demo: [README.md](../README.md)

Link dạng `file.c:123` trỏ tới dòng code tương ứng (tại thời điểm viết tài liệu).

---

## 1. Tổng quan

### 1.1. Bốn chương trình

| Chương trình | Vai trò | Mô hình | Code |
|---|---|---|---|
| `bin/server` | Trung tâm: nhận kết nối của mọi agent và admin, lưu trạng thái máy, chuyển tiếp lệnh | 1 tiến trình, 1 luồng, `select()` | `server/` |
| `bin/agent` | Chạy trên từng máy lab: đăng ký, gửi heartbeat (CPU/RAM), thực hiện lệnh | Blocking + `select()` có timeout | `agent/` |
| `bin/admin` | Giao diện dòng lệnh cho quản trị viên | Blocking, hỏi–đáp tuần tự | `admin/` |
| `bin/web` | Giao diện web: HTTP server cho trình duyệt, đồng thời là 1 admin của server | Thread cho mỗi kết nối (pthread) | `web/` |

```
  agent (máy lab) ──TCP──┐
  agent (máy lab) ──TCP──┤                         ┌──TCP── admin (dòng lệnh)
  agent (máy lab) ──TCP──┼──►  server :5500  ◄─────┤
          ...            │    (select, 1 luồng)    └──TCP── web ◄──HTTP── trình duyệt
```

**Điểm quan trọng của kiến trúc:** agent và admin đều **chủ động kết nối tới server**, server
không bao giờ kết nối ra. Vì vậy agent nằm sau router/NAT vẫn hoạt động, chỉ cần server có địa
chỉ mà các máy kết nối tới được (IP LAN, IP public trên cloud, hoặc IP Tailscale).

### 1.2. Cấu trúc thư mục

```
common/     Dùng chung cho mọi chương trình
  protocol.h    Hằng số giao thức: tên lệnh, mã phản hồi, giới hạn, timeout
  stream.c/.h   Tách luồng byte TCP thành từng dòng "\r\n" (phần quan trọng nhất)
  net.c/.h      tcp_connect(): kết nối bằng IP hoặc tên miền (getaddrinfo)
  log.c/.h      write_log(): ghi log có thời gian ra màn hình + file
  keyfile.c/.h  Đọc + so sánh khoá agent (agent.key)
  codec.c/.h    Base64, CRC-32, kiểm tra tên file (truyền file PUT)
  coverage.h    COV_FLUSH(): ghi số liệu gcov trong tiến trình con (chỉ khi đo coverage)
server/
  main.c        Vòng lặp select(), accept, đóng kết nối, timeout, Ctrl+C
  handler.c     Phân tích và xử lý từng lệnh (HELLO, LOGIN, LIST_AGENTS, NOTIFY...)
  agents.c/.h   Bảng các máy (online/offline, CPU, RAM, lần cuối heartbeat), cảnh báo vượt ngưỡng
  jobs.c/.h     Bảng job: chuyển lệnh admin -> agent và kết quả agent -> admin
  accounts.c/.h Đọc tài khoản admin từ accounts.txt
  client.h      struct Client: 1 kết nối đang mở
agent/
  main.c        Kết nối, HELLO, vòng lặp heartbeat + nhận JOB
  jobs.c/.h     Thực hiện JOB: NOTIFY, PS, POWER, EXEC (fork + pipe + timeout), KILL, nhận file PUT
  sysinfo.c/.h  Đọc % CPU, % RAM thật (Linux: /proc, macOS: API Mach)
admin/main.c    Menu dòng lệnh 0–10
web/
  main.c        HTTP server, phiên đăng nhập (cookie), các API JSON
  http.c/.h     Đọc request HTTP, giải mã form, trả response, ghép JSON
  upstream.c/.h Kết nối từ bin/web tới server giám sát
  index.html    Trang dashboard (HTML/CSS/JS thuần)
tests/          Unit test C, kiểm thử tích hợp/hệ thống/web, coverage, load test (Python)
deploy/         Hướng dẫn deploy AWS, file systemd
```

### 1.3. Build

`Makefile` biên dịch mỗi chương trình từ file `.c` của nó + toàn bộ `common/*.c`:

```bash
cc -Wall -Wextra -g -Icommon -o bin/server server/*.c common/*.c
cc -Wall -Wextra -g -Icommon -pthread -o bin/web web/*.c common/*.c   # web dùng thread
```

Không dùng thư viện ngoài, chỉ thư viện chuẩn C + POSIX (socket, select, fork, pthread). Chạy
được trên Linux và macOS. Quy ước của nhóm: build **0 warning** với `-Wall -Wextra`, cả clang
và gcc.

---

## 2. Giao thức ứng dụng (tóm tắt)

Chi tiết đầy đủ ở [protocol.md](protocol.md). Phần này chỉ nêu các quyết định thiết kế.

### 2.1. Dạng văn bản, mỗi thông điệp 1 dòng

```
C: LOGIN admin 123456\r\n
S: 110 LOGIN_OK admin\r\n
```

- **Mỗi thông điệp là 1 dòng kết thúc bằng `\r\n`**, tối đa `MAX_LINE` = 1024 byte.
  Chọn dạng text (thay vì nhị phân) vì: dễ debug (đọc được bằng `nc`/log), dễ viết test, không
  phải lo thứ tự byte (endianness) hay căn lề struct giữa các máy khác nhau.
- **Lệnh** = từ đầu tiên, tham số cách nhau đúng 1 dấu cách. Riêng tham số cuối của `NOTIFY`,
  `EXEC`, `OUT` là "phần còn lại của dòng" (được chứa dấu cách).
- **Phản hồi** bắt đầu bằng mã số 3 chữ số, giống HTTP/FTP/SMTP:
  `1xx` thành công · `2xx` sai cú pháp · `3xx` lỗi quyền/trạng thái · `5xx` lỗi server/agent.
  Client chỉ cần `atoi(line)` là biết kết quả.
- **Phản hồi nhiều dòng**: `120 LIST <n>` hoặc `130 RESULT <n>` rồi **đúng n dòng**. Biết trước
  số dòng nên client đọc đủ n dòng là xong, không cần dòng kết thúc đặc biệt.

### 2.2. Các luồng chính

```
Agent:   HELLO AGENT <host> <ip>           -> 100 OK
         HEARTBEAT <host> cpu=.. ram=.. [mem=used/total]   (5 giây/lần, không có phản hồi)

Admin:   LOGIN <user> <pass>               -> 110 LOGIN_OK <user>
         LIST_AGENTS                       -> 120 LIST <n> + n dòng
         NOTIFY|PS|POWER|EXEC <host> ...   -> 130 RESULT <n> + n dòng (hoặc mã lỗi)

Job:     admin --EXEC pc01 uptime--> server --JOB 7 EXEC uptime--> agent
         admin <--130 RESULT 2 ...-- server <--OUT 7 ...; END 7 100 OK-- agent
```

Tất cả tên lệnh, mã phản hồi, giới hạn được định nghĩa **một chỗ** trong
[common/protocol.h](../common/protocol.h) và dùng chung cho mọi chương trình. Sửa giao thức thì sửa
cả `protocol.h` và `protocol.md` cho khớp.

---

## 3. Module dùng chung `common/`

### 3.1. `stream.c` — tách luồng TCP thành dòng (quan trọng nhất)

**Vấn đề:** TCP là **luồng byte**, không giữ ranh giới thông điệp. Bên gửi gửi 2 dòng
`"HELLO ...\r\n"` và `"HEARTBEAT ...\r\n"`, nhưng bên nhận có thể:
- nhận cả 2 dòng trong 1 lần `recv()` (dính nhau),
- nhận nửa dòng, phần còn lại ở lần `recv()` sau (bị cắt),
- thậm chí `"\r"` ở lần này, `"\n"` ở lần sau.

**Cách giải:** mỗi kết nối có 1 buffer riêng (`struct Conn`, [stream.h](../common/stream.h)):

```c
typedef struct {
    int  fd;                    /* socket */
    char buf[CONN_BUF_SIZE];    /* dữ liệu đã nhận nhưng chưa tách thành dòng */
    int  len;
} Conn;
```

- `conn_read(&c)` ([stream.c:72](../common/stream.c#L72)): gọi `recv()` **đúng 1 lần**, nối dữ liệu
  vào cuối buffer. Dùng trong server (sau khi `select()` báo socket có dữ liệu, gọi `recv` 1 lần
  sẽ không bị chặn).
- `conn_get_line(&c, out, max)` ([stream.c:101](../common/stream.c#L101)): tìm `"\r\n"` trong
  buffer; có thì copy dòng ra `out`, dời phần còn lại lên đầu buffer (`memmove`). **Không gọi
  `recv`**, nên gọi lặp đến khi hết dòng.
- `recv_line(&c, out, max)` ([stream.c:138](../common/stream.c#L138)): bản blocking cho
  agent/admin: lặp `conn_get_line` → chưa có dòng thì `conn_read` → ...
- **Dòng quá dài** (> 1024 byte): bỏ cả dòng, trả `STREAM_TOO_LONG` để server trả `202
  LINE_TOO_LONG`. Buffer đầy mà vẫn chưa có `\r\n` → coi là lỗi, đóng kết nối (chống client gửi
  rác vô tận làm tràn bộ nhớ).

**Gửi:** `send()` cũng có thể gửi **thiếu** (gửi được 300/500 byte). `send_all()`
([stream.c:28](../common/stream.c#L28)) lặp `send()` đến khi gửi hết; `send_line()` thêm `"\r\n"`
và kiểm tra độ dài.

### 3.2. `net.c` — kết nối bằng IP hoặc tên miền

`tcp_connect(host, port)` ([net.c:18](../common/net.c#L18)) dùng `getaddrinfo()` thay cho
`inet_addr()` nên nhận được cả `192.168.1.10`, `localhost` lẫn tên DNS của EC2. Thử lần lượt
từng địa chỉ trả về, cái nào `connect()` được thì dùng. Socket được đặt `FD_CLOEXEC` để tiến
trình con của agent (lệnh EXEC) không thừa hưởng socket tới server.

### 3.3. `keyfile.c`, `codec.c` — khoá agent, Base64, CRC-32

- `key_load()` đọc khoá agent (`agent.key`) và `key_equal()` so sánh **thời gian không đổi**
  (luôn so hết mọi byte), để không đoán được khoá qua thời gian phản hồi.
- `b64_encode()`/`b64_decode()`: nội dung file của lệnh `PUT` có thể là nhị phân (byte 0,
  `\r\n`...), không gửi thẳng được trong giao thức theo dòng. Base64 đổi mỗi 3 byte thành 4 ký tự
  `A-Z a-z 0-9 + /` (tăng kích thước ~33%).
- `crc32_update()`: mã kiểm tra 32 bit của cả file (giống zip/PNG). Admin tính khi đọc file,
  agent tính khi ghi; khác nhau → file hỏng, agent xoá và báo lỗi.
- `valid_filename()`: tên file không có `/`, không bắt đầu bằng `.` → không ghi được ra ngoài
  thư mục nhận (`../../etc/passwd`).

### 3.4. `log.c` — ghi log

`write_log(fmt, ...)` dùng `va_list` (giống `printf`), thêm thời gian
`[2026-12-21 14:44:31]`, in ra màn hình và ghi vào `server.log`. Mật khẩu không bao giờ được ghi
log (`LOGIN` chỉ log là `LOGIN ...`).

---

## 4. Server

### 4.1. Vì sao dùng `select()`

Server phải phục vụ **nhiều client cùng lúc** (tối đa 64 kết nối). Có 3 cách phổ biến:

| Cách | Ưu | Nhược |
|---|---|---|
| `fork()` mỗi client | Đơn giản | Các tiến trình không chung bộ nhớ → khó chia sẻ bảng máy, chuyển job giữa admin và agent |
| Thread mỗi client | Chung bộ nhớ | Phải dùng mutex cho mọi dữ liệu dùng chung, dễ lỗi race condition |
| **`select()` 1 luồng** | Chung bộ nhớ, **không cần khoá**, không có race | Mỗi lần xử lý phải nhanh, không được chặn |

Server chọn `select()`: dữ liệu chính (danh sách client, bảng máy, bảng job) được nhiều client
dùng chung, và mọi xử lý đều ngắn (phân tích 1 dòng, gửi vài dòng).

### 4.2. Vòng lặp chính ([server/main.c:305](../server/main.c#L305))

```c
while (running) {
    FD_ZERO(&readfds);
    FD_SET(listen_fd, &readfds);                 // kết nối mới
    for (mỗi client đang mở) FD_SET(fd, &readfds); // dữ liệu từ client

    struct timeval tv = { 1, 0 };                // tối đa 1 giây
    int ready = select(max_fd + 1, &readfds, NULL, NULL, &tv);

    if (FD_ISSET(listen_fd, &readfds)) accept_client(listen_fd);
    for (mỗi client) if (FD_ISSET(fd, &readfds)) handle_client_data(client);

    check_timeouts();   // agent im lặng > 15 giây, job quá 10 giây
}
```

- **Timeout 1 giây** của `select()`: dù không ai gửi gì, vòng lặp vẫn chạy ít nhất 1 lần/giây để
  phát hiện agent mất liên lạc và job quá hạn.
- `check_timeouts()` chạy **sau** khi đã xử lý xong `readfds`: nếu đóng socket trước, `accept()`
  có thể cấp lại đúng số fd đó cho client mới và `FD_ISSET` cũ sẽ đọc nhầm.
- `handle_client_data()` ([main.c:182](../server/main.c#L182)): `conn_read` 1 lần rồi lặp
  `conn_get_line` → `handle_line` cho **từng dòng** (1 lần recv có thể chứa nhiều lệnh).

### 4.3. Lưu trạng thái: 3 bảng

| Bảng | Kiểu | Vì sao tách riêng |
|---|---|---|
| `clients[64]` ([client.h](../server/client.h)) | Mỗi ô = 1 **kết nối** đang mở: socket + buffer, loại (agent/admin), đã đăng nhập chưa | Ô bị giải phóng khi kết nối đóng |
| `agents[128]` ([agents.h](../server/agents.h)) | Mỗi ô = 1 **máy**: hostname, IP, online/offline, CPU, RAM, lần cuối heartbeat | Máy **vẫn còn** trong danh sách (offline) sau khi agent mất kết nối |
| `jobs[64]` ([jobs.h](../server/jobs.h)) | Mỗi ô = 1 **lệnh đang chờ kết quả**: admin nào, agent nào, deadline, các dòng output | Nối 1 admin với 1 agent trong lúc chờ |

Dùng **mảng tĩnh** cỡ cố định thay cho danh sách liên kết: đơn giản, không rò rỉ bộ nhớ, giới
hạn rõ ràng (kết nối thứ 65 nhận `501 SERVER_FULL`). Riêng output của job được cấp phát động
(`strdup`) và giải phóng khi job kết thúc.

### 4.4. Xử lý 1 dòng lệnh: `handle_line()` ([handler.c:638](../server/handler.c#L638))

1. Dòng rỗng → bỏ qua. Ghi log (trừ HEARTBEAT/OUT/END vì quá nhiều; LOGIN không ghi mật khẩu).
2. Lệnh không tồn tại → `200 UNKNOWN_CMD`.
3. Admin đang chờ kết quả job → mọi lệnh trừ `QUIT` nhận `308 BUSY`.
4. Tách thành các từ bằng `split_tokens()` ([handler.c:84](../server/handler.c#L84)): cắt tại dấu
   cách bằng cách ghi `'\0'` vào chuỗi (không cấp phát). 2 dấu cách liền nhau → `201 BAD_SYNTAX`.
5. Gọi hàm `cmd_xxx()` tương ứng. Mỗi hàm tự kiểm tra: đủ tham số chưa, đúng loại client chưa
   (agent không được `LIST_AGENTS`, admin không được `HEARTBEAT`), giá trị hợp lệ chưa
   (`valid_hostname`, `parse_percent`, `parse_mem`...).

**Nguyên tắc:** không tin bất cứ thứ gì client gửi. Mọi số đều kiểm tra phạm vi, mọi chuỗi đều
kiểm tra độ dài và ký tự trước khi dùng. Test gửi hàng trăm dòng sai để chắc server không crash.

### 4.5. Chuyển tiếp lệnh điều khiển (job)

Ví dụ admin gõ `EXEC pc01 uptime`:

1. `cmd_control()` ([handler.c:405](../server/handler.c#L405)) kiểm tra cú pháp riêng của từng
   lệnh, dòng `JOB` sinh ra có vừa 1024 byte không, đã đăng nhập chưa, `pc01` có trong bảng máy
   và đang online không. Tìm ô client của agent `pc01`.
2. `job_create()` tạo job id 7, deadline = bây giờ + 10 giây; gửi `JOB 7 EXEC uptime` xuống agent.
   **Server không chờ** mà quay về vòng `select()` phục vụ các client khác ngay.
3. Agent gửi dần `OUT 7 <dòng>`: `cmd_out()` lưu vào job (tối đa 200 dòng).
4. Agent gửi `END 7 100 OK`: `job_finish()` gửi `130 RESULT <n>` + n dòng cho admin, giải phóng job.
5. Các tình huống lỗi đều được xử lý:
   - quá 10 giây chưa có `END` → `jobs_check_timeouts()` trả `502 AGENT_TIMEOUT`;
   - agent mất kết nối giữa chừng → `jobs_on_agent_closed()` trả `306 AGENT_OFFLINE`;
   - admin thoát giữa chừng → `jobs_on_admin_closed()` huỷ job, `OUT`/`END` đến sau bị bỏ qua;
   - `OUT`/`END` với id lạ (job đã xong/quá hạn/bị huỷ) hoặc từ agent khác → bị bỏ qua, không
     ảnh hưởng job nào; nếu người gửi không phải agent → `303 NOT_REGISTERED`.

Đây là điểm khó nhất của server: **1 thao tác của admin đi qua 2 kết nối khác nhau**, nên phải
lưu trạng thái trung gian (job) mà không chặn vòng lặp.

### 4.6. Các tính năng thêm ở phiên bản 3

- **Xác thực agent** (`cmd_hello`): `HELLO AGENT <host> <ip> <khoá>`; sai khoá → `301`, log
  ghi "rejected" nhưng **không ghi khoá** (`hello_prefix_len` cắt dòng log trước khoá).
- **`NOTIFY` nhiều máy** (`notify_multi`): tạo 1 **nhóm job** (`group_begin` trong `jobs.c`),
  mỗi máy 1 job. Mỗi job kết thúc ghi 1 dòng `<host> <mã> <TÊN>` vào nhóm; job cuối cùng xong
  thì gửi cả `130 RESULT n` cho admin. Máy offline/không tồn tại được ghi ngay, không tạo job.
- **Cảnh báo vượt ngưỡng** (`update_alert` trong `agents.c`): mỗi heartbeat đếm số lần liên tiếp
  ≥ ngưỡng; đủ 2 lần → bật cảnh báo, ghi log + lưu vào **mảng vòng** 50 sự kiện (ghi đè cái cũ
  nhất). Tắt khi xuống dưới ngưỡng − 5 (*hysteresis*, tránh bật/tắt liên tục).
- **Truyền file `PUT`** (`cmd_put`, `cmd_data`, `cmd_eof`): server **không lưu file**, chỉ chuyển
  tiếp từng dòng `DATA` xuống agent ngay khi nhận (dùng rất ít RAM dù file 10 MB), đếm số byte và
  gia hạn deadline mỗi dòng. `DATA`/`EOF` được phép khi admin đang có job (ngoại lệ của `308
  BUSY`) và **không bao giờ có phản hồi riêng**: nếu job đã lỗi, chúng bị bỏ qua, admin chỉ đọc
  đúng 1 phản hồi sau `EOF`. Phía agent ghi dần vào file tạm `.<tên>.part`, đúng CRC mới
  `rename()` thành file thật — người dùng không bao giờ thấy file dở dang.

### 4.7. Phát hiện máy offline

- Agent gửi `HEARTBEAT` 5 giây/lần. Server lưu `last_heartbeat`.
- `check_timeouts()` mỗi giây: quá 15 giây (lỡ 3 heartbeat) → chuyển máy sang offline và **chủ
  động đóng kết nối** (agent có thể đã treo, hoặc dây mạng bị rút mà TCP chưa biết).
- Agent đóng kết nối bình thường (`QUIT`, Ctrl+C, tắt máy) → `recv()` trả 0 → offline ngay.

### 4.8. Tín hiệu và thoát gọn

- `signal(SIGPIPE, SIG_IGN)`: gửi vào socket đã bị đóng phía bên kia sẽ sinh `SIGPIPE` và **giết
  tiến trình** theo mặc định. Bỏ qua tín hiệu này để `send()` chỉ trả lỗi `EPIPE`, server xử lý
  như mất kết nối.
- Ctrl+C: `sigaction(SIGINT)` **không** có `SA_RESTART`, nên `select()` bị ngắt và trả `EINTR`;
  handler chỉ đặt `running = 0` (kiểu `volatile sig_atomic_t`). Vòng lặp thoát, đóng mọi kết nối,
  đóng file log.

---

## 5. Agent

### 5.1. Vòng đời

1. `tcp_connect()` tới server; lấy IP của chính mình trên kết nối đó bằng `getsockname()`.
2. Gửi `HELLO AGENT <hostname> <ip>`, chờ `100 OK` (hostname trùng máy đang online → `304`, thoát).
3. Vòng lặp ([agent/main.c:254](../agent/main.c#L254)): `select()` trên socket với **timeout =
   thời gian còn lại tới heartbeat tiếp theo**:
   - hết giờ → `send_heartbeat()`;
   - socket có dữ liệu → đọc dòng: `JOB ...` thì gọi `handle_job()`; `recv` trả 0 → server đã
     đóng, thoát.

Nhờ `select()` có timeout, agent vừa gửi heartbeat đúng chu kỳ vừa phản hồi lệnh ngay, mà vẫn
chỉ có 1 luồng.

### 5.2. Đọc CPU/RAM thật ([sysinfo.c](../agent/sysinfo.c))

| | Linux | macOS |
|---|---|---|
| CPU | `/proc/stat` dòng `cpu ...`: tổng tick theo trạng thái từ lúc bật máy | `host_statistics(HOST_CPU_LOAD_INFO)`: tick user/system/idle/nice |
| RAM | `/proc/meminfo`: `MemTotal - MemAvailable` | `host_statistics64(HOST_VM_INFO64)`: App Memory + Wired + Compressed (giống Activity Monitor); tổng từ `sysctl hw.memsize` |

- % CPU **không đọc trực tiếp được**: hệ điều hành chỉ cho tổng số tick tích luỹ. Phải lấy **hiệu
  số giữa 2 lần đọc**: `%CPU = (Δtổng − Δrảnh) / Δtổng × 100`. Lần trước được lưu trong
  `CpuSample` (biến `static` trong `send_heartbeat`).
- Phần tính toán (`cpu_from_ticks`, `mem_from_bytes`) tách khỏi phần đọc số để **unit test với số
  cố định**. Phần đọc Linux nhận đường dẫn file làm tham số nên test được bằng file
  `/proc/stat` giả, ngay trên macOS.
- Chọn cách đọc theo hệ điều hành lúc biên dịch: `#ifdef __APPLE__ ... #else ... #endif`.

### 5.3. Chạy lệnh an toàn: `run_command()` ([agent/jobs.c:127](../agent/jobs.c#L127))

Dùng cho `PS` và `EXEC`. Các bước và lý do:

```
pipe(pfd)                    tạo ống: con ghi output, cha đọc
fork()
  con:  setpgid(0,0)         nhóm tiến trình riêng -> kill được cả lệnh con của lệnh
        stdin  <- /dev/null  lệnh không treo chờ nhập bàn phím
        stdout, stderr -> pipe
        execl("/bin/sh", "sh", "-c", cmd)
  cha:  select() trên pipe với hạn 5 giây (tính bằng mili-giây, đồng hồ monotonic)
        đọc từng dòng -> gửi "OUT <id> <dòng>" (tối đa 200 dòng)
        quá hạn -> kill(-pid, SIGKILL) giết cả nhóm
        waitpid() thu dọn tiến trình con (không để zombie)
```

- Ký tự điều khiển trong output (tab, `\r`, mã màu) đổi thành dấu cách vì giao thức không cho
  phép; dòng quá dài bị cắt **không làm vỡ ký tự UTF-8** (`trim_utf8_tail`).
- **Quyền mặc định an toàn:** `EXEC` bị từ chối (`307 FORBIDDEN`) trừ khi agent chạy với
  `--allow-exec`; `POWER` chỉ giả lập (`SIMULATED reboot`) trừ khi có `--allow-power`.
- **Popup thông báo** (`show_popup`, [jobs.c:251](../agent/jobs.c#L251)): `fork` 2 lần, tiến trình
  cháu chạy `osascript` (macOS) / `notify-send` (Linux), tiến trình con thoát ngay. Agent không
  phải chờ popup đóng và không để lại zombie. Nội dung thông báo được escape trước khi đưa vào
  AppleScript; trên Linux truyền như 1 tham số riêng (không qua shell) nên không bị chèn lệnh.

---

## 6. Admin (dòng lệnh)

[admin/main.c](../admin/main.c) là client **blocking** đơn giản: hiện menu, đọc lựa chọn, gửi
1 lệnh, chờ phản hồi bằng `recv_line()`, in kết quả.

- `request()`: gửi 1 dòng, nhận 1 dòng phản hồi.
- `do_list()`: đọc dòng đầu `120 LIST <n>`, rồi đọc **đúng n dòng**, in thành bảng (STT,
  hostname, trạng thái, CPU, RAM, RAM đã dùng/tổng, IP, lần cuối).
- `run_job()`: dùng chung cho NOTIFY/PS/POWER/EXEC: gửi lệnh, đọc `130 RESULT <n>` + n dòng, hoặc
  in thông báo lỗi tiếng Việt theo mã (`305`, `306`, `307`, `502`...).
- POWER/EXEC hỏi xác nhận `y/n` trước khi gửi. Hết input (Ctrl+D) ở bất kỳ bước nào → thoát gọn.

---

## 7. Giao diện web

### 7.1. Kiến trúc

```
trình duyệt --HTTP--> bin/web (127.0.0.1:8080) --giao thức của nhóm--> bin/server
```

`bin/web` **không đụng tới server hay agent**: với server, nó chỉ là 1 admin dùng đúng giao thức
`LOGIN`, `LIST_AGENTS`, `EXEC`... Nhờ vậy thêm giao diện web không phải sửa phần lõi.

### 7.2. HTTP tự viết trên socket ([web/http.c](../web/http.c))

Không dùng thư viện web: HTTP/1.1 cũng là giao thức text trên TCP, cùng kiểu với giao thức của
nhóm:

```
POST /api/login HTTP/1.1\r\n
Content-Length: 22\r\n
Cookie: sid=...\r\n
\r\n
user=admin&pass=123456
```

- `http_read_request()`: đọc đến khi gặp `"\r\n\r\n"` (hết phần đầu), lấy method, path, header
  `Content-Length` (không phân biệt hoa thường) và cookie `sid`; rồi đọc đủ `Content-Length` byte
  body. Giới hạn 8 KB mỗi phần, quá thì trả 400.
- `form_get()`: giải mã body dạng form (`+` → dấu cách, `%C3%A0` → byte UTF-8).
- `http_send()`: gửi dòng trạng thái + header + body, luôn `Connection: close` (1 request / kết
  nối, đơn giản).
- `Buf` + `buf_json_str()`: ghép chuỗi JSON có tự tăng bộ nhớ, escape `"`, `\` và ký tự điều khiển.

### 7.3. Thread mỗi kết nối

Khác server, `bin/web` dùng **thread** ([web/main.c:616](../web/main.c#L616)): 1 lệnh EXEC có thể
chờ tới 10 giây, nếu xử lý tuần tự thì trang web sẽ đứng trong lúc đó. Mỗi kết nối HTTP → 1
thread `pthread_create` + `pthread_detach`. Dữ liệu dùng chung có mutex:
- bảng phiên đăng nhập `sessions[16]` (`sessions_mu`);
- kết nối dùng chung để lấy danh sách máy `list_conn` (`list_mu`). Trình duyệt hỏi danh sách
  2 giây/lần, giữ kết nối để server không phải LOGIN lại mỗi lần. Kết nối hỏng (server khởi
  động lại) thì tự kết nối lại.

Mỗi **job** mở 1 kết nối riêng tới server, nên "Thông báo cả phòng" chạy song song cho mọi máy
(server chỉ cho mỗi kết nối admin 1 job đang chờ).

### 7.4. Đăng nhập và bảo mật cơ bản

- Đăng nhập: `bin/web` thử `LOGIN` tới server bằng tài khoản người dùng nhập; đúng thì tạo phiên
  với mã ngẫu nhiên 128 bit từ `/dev/urandom`, gửi cookie
  `sid=...; HttpOnly; SameSite=Strict` (JavaScript không đọc được, trang khác không gửi kèm được).
- Chỉ nghe trên `127.0.0.1`: giao diện không mã hoá nên chỉ trình duyệt trên cùng máy dùng được.
- Kiểm tra lại mọi tham số trước khi gửi lên server (loại lệnh, hostname, nội dung không rỗng,
  ký tự điều khiển → dấu cách, độ dài).

### 7.5. Trang `index.html`

HTML/CSS/JavaScript thuần, không thư viện ngoài (chạy được khi không có Internet):
- `fetch("/api/agents")` mỗi 2 giây → vẽ lại các thẻ máy, thanh CPU/RAM, biểu đồ CPU 1 phút
  (SVG tự vẽ), ghi nhật ký khi máy đổi trạng thái.
- Nút lệnh mở hộp thoại → `fetch("/api/job", {method: "POST", body: form})` → hiện kết quả.
- Mọi chuỗi từ server đều đi qua `esc()` trước khi chèn vào HTML (chống chèn mã HTML/JS qua tên
  máy hoặc output lệnh).

---

## 8. Ví dụ đầy đủ: 1 lệnh EXEC đi qua hệ thống

Người dùng bấm **Lệnh → `uptime`** trên thẻ `lab1-pc01` trong trình duyệt:

```
trình duyệt  POST /api/job  type=EXEC&host=lab1-pc01&arg=uptime
bin/web      (thread mới) kiểm tra cookie sid -> mở kết nối mới tới server
             LOGIN admin 123456                         <- 110 LOGIN_OK admin
             EXEC lab1-pc01 uptime
server       cmd_control: đã login, lab1-pc01 online -> job #4, deadline +10s
             -> agent:  JOB 4 EXEC uptime
agent        handle_job -> job_exec: có --allow-exec -> run_command("uptime", 5s)
             fork + pipe + /bin/sh -c uptime
             -> server: OUT 4 14:26  up 67 days, ...
             -> server: OUT 4 [exit code 0]
             -> server: END 4 100 OK
server       job_finish -> bin/web: 130 RESULT 2 + 2 dòng; ghi log
bin/web      QUIT, đóng kết nối; trả JSON {"code":130,"lines":[...]}
trình duyệt  hiện "✓ Thành công · 50 ms" + output
```

---

## 9. Các lỗi thường gặp khi lập trình mạng và cách project xử lý

| Vấn đề | Hậu quả nếu bỏ qua | Cách xử lý |
|---|---|---|
| `recv` nhận nửa dòng / nhiều dòng dính nhau | Phân tích sai lệnh | Buffer mỗi kết nối, tách theo `\r\n` (`stream.c`) |
| `send` gửi thiếu | Mất dữ liệu | `send_all()` lặp đến khi gửi hết |
| Gửi vào socket đã đóng | `SIGPIPE` giết server | `signal(SIGPIPE, SIG_IGN)` |
| Client gửi rác không có `\r\n` | Tràn bộ nhớ | Buffer cố định 4 KB, đầy thì đóng kết nối |
| Client gửi dòng quá dài | Tràn mảng | Giới hạn 1024 byte, trả `202` |
| Máy mất mạng đột ngột | TCP không báo, máy "online" mãi | Heartbeat + timeout 15 giây |
| Agent không trả kết quả | Admin chờ mãi | Job có deadline 10 giây → `502` |
| Lệnh EXEC chạy mãi (`sleep 999`) | Agent treo | Timeout 5 giây, kill cả nhóm tiến trình |
| Tiến trình con kết thúc | Zombie | `waitpid()`; popup dùng `fork` 2 lần |
| Hạn chờ tính bằng giây (`time()`) | Lệnh bị kill sớm tới gần 1 giây | Đồng hồ monotonic tính mili-giây (`now_ms`) |
| Ctrl+C khi đang `select()` | Không thoát được / mất log | `sigaction` không `SA_RESTART`, cờ `running` |
| Socket bị tiến trình con thừa hưởng | Lệnh EXEC giữ kết nối tới server | `FD_CLOEXEC` |

---

## 10. Thêm 1 lệnh mới vào hệ thống (ví dụ)

Giả sử muốn thêm lệnh `UPTIME <host>` (xem thời gian máy đã chạy):

1. **Giao thức:** thêm mục vào [protocol.md](protocol.md), thêm `#define CMD_UPTIME "UPTIME"` vào
   [protocol.h](../common/protocol.h).
2. **Server** ([handler.c](../server/handler.c)): thêm `CMD_UPTIME` vào danh sách lệnh điều
   khiển (`is_control`) trong `handle_line()`, và thêm nhánh kiểm tra cú pháp trong
   `cmd_control()` (giống `PS`: `ok = argc == 2`; nếu không thêm, lệnh lạ rơi vào nhánh `POWER`
   và bị `201`). Phần còn lại của `cmd_control()` (tạo job, gửi `JOB <id> UPTIME` xuống agent, ghi
   log) và toàn bộ phần chuyển tiếp `OUT`/`END` dùng chung, không phải viết thêm.
3. **Agent** ([agent/jobs.c](../agent/jobs.c)): trong `handle_job()` thêm nhánh `UPTIME` gọi
   `run_command("uptime", EXEC_TIMEOUT, ctx)`.
4. **Admin / web:** thêm mục menu trong `admin/main.c` gọi `run_job(c, "UPTIME pc01")`; thêm loại
   `UPTIME` vào `api_job()` trong `web/main.c` và 1 nút trong `index.html`.
5. **Test:** thêm trường hợp vào `tests/test_server.c`, `tests/test_agent.c`,
   `tests/integration_test.py`; chạy `make test`, `make itest`, `make coverage` (phải ≥ 90%).

---

## 11. Kiểm thử (tóm tắt)

| Loại | File | Cách làm |
|---|---|---|
| Unit test C | `tests/test_*.c` | Gọi thẳng hàm, client giả bằng `socketpair()`, so khớp từng byte server gửi |
| Tích hợp | `tests/integration_test.py` | Agent/admin giả bằng Python nói chuyện với server thật; 2 agent thật chạy job |
| Hệ thống | `tests/system_test.py` | Chạy thật 3 chương trình, admin điều khiển bằng stdin giả |
| Web | `tests/web_test.py` | Gọi HTTP như trình duyệt (giữ cookie) tới `bin/web` thật |
| Coverage | `tests/coverage.py` | Build với `--coverage`, chạy mọi test, gộp kết quả gcov, yêu cầu ≥ 90% |
| Chịu tải | `tests/load_test.py` | 64 kết nối, hàng chục nghìn lệnh/giây, đo độ trễ p99 và RAM server |

Chi tiết và kết quả: [kiem-thu.md](kiem-thu.md).

---

## 12. Hạn chế đã biết và hướng phát triển

- **Không mã hoá:** mật khẩu và lệnh gửi dạng chữ thường. Hướng phát triển: TLS (OpenSSL), hoặc
  chạy trong mạng riêng ảo (Tailscale/WireGuard).
- **Agent dùng chung 1 khoá:** lộ khoá ở 1 máy thì phải đổi ở mọi máy. Hướng phát triển: mỗi máy
  có khoá/chứng chỉ riêng.
- **Giao diện web chưa gửi file** (body HTTP tối đa 8 KB); gửi file dùng admin dòng lệnh (menu 10).
- **Agent chưa chạy trên Windows** (dùng `fork`, `/proc`, API Mach). Windows cần viết lại bằng
  Winsock + `CreateProcess` + Windows Service; hiện có thể chạy qua WSL.
- **`select()` giới hạn 1024 fd** (`FD_SETSIZE`). Phòng máy vài chục máy là đủ; hệ thống lớn hơn
  nên dùng `poll()`/`epoll()`.
- **Chưa lưu lịch sử** CPU/RAM vào đĩa (chỉ có `server.log` và 50 cảnh báo gần nhất trong RAM).
  Hướng phát triển: cơ sở dữ liệu, biểu đồ theo ngày.
