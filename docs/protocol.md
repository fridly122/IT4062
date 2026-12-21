# Giao thức ứng dụng — Hệ thống giám sát phòng máy (phiên bản 3)

Tài liệu mô tả giao thức tầng ứng dụng giữa **agent**, **admin** và **server**.
Giao thức chạy trên TCP, dạng text (giống SMTP/FTP), dễ đọc và dễ thử bằng `nc`/`telnet`.

Các hằng số trong tài liệu này được định nghĩa trong [`common/protocol.h`](../common/protocol.h).
Hai file phải luôn khớp nhau.

**Thay đổi so với phiên bản 1:**
- `LIST_AGENTS` trả về **nhiều dòng** (bỏ giới hạn ~12–40 máy của dạng 1 dòng).
- Thêm 4 lệnh điều khiển máy của admin: `NOTIFY`, `PS`, `POWER`, `EXEC` (mục 4).
- Thêm lệnh server → agent `JOB` và agent → server `OUT`, `END` để chuyển tiếp lệnh điều khiển.
- Thêm mã `130 RESULT`, `305`–`308`, `502`.

**Thay đổi ở phiên bản 3:**
- `HELLO` có thêm tham số `<khoá>` để server **xác thực agent** (mục 3.1).
- Thêm lệnh `KILL` kết thúc tiến trình (mục 4.6) và mã `309 NO_SUCH_PROCESS`.
- `NOTIFY` gửi được tới **nhiều máy** trong 1 lệnh: `*` (cả phòng) hoặc `pc01,pc02,...` (mục 4.2).
- **Cảnh báo vượt ngưỡng** CPU/RAM: cột thứ 9 `<alert>` trong `LIST_AGENTS` và lệnh mới
  `ALERTS` xem lịch sử cảnh báo (mục 3.6).
- **Truyền file** admin → máy trạm: lệnh `PUT` + các dòng `DATA`/`EOF` (mục 4.7), mã `140 READY`.

---

## 1. Quy ước chung

### 1.1. Khung thông điệp

- Mỗi thông điệp là **1 dòng text**, kết thúc bằng `\r\n` (CR LF).
- Độ dài tối đa của 1 dòng là **1024 byte, tính cả `\r\n`** (`MAX_LINE`).
- Dạng của một lệnh:

  ```
  LỆNH tham_số1 tham_số2 ...\r\n
  ```

  - Các phần cách nhau bởi **đúng 1 dấu cách**.
  - Tên lệnh viết **HOA** và phân biệt hoa/thường (`hello` là lệnh không tồn tại).
  - Tham số **không chứa dấu cách**, trừ **tham số cuối** của `NOTIFY`, `EXEC`, `OUT` và `JOB`
    (đánh dấu `...` trong cú pháp): đó là **phần còn lại của dòng**, được chứa dấu cách.
    Với `NOTIFY`/`EXEC`, phần này không được chứa ký tự điều khiển (mã < 32 hoặc 127, vd tab),
    được phép chứa UTF-8. Với `OUT`, server không kiểm tra (agent nên đổi tab thành dấu cách).
- Dòng rỗng (chỉ có `\r\n`) bị server bỏ qua, không phản hồi.

> Vì TCP là luồng byte (stream), một lần `recv()` có thể nhận được nửa dòng hoặc nhiều dòng.
> Bên nhận phải gom dữ liệu vào bộ đệm và chỉ xử lý khi gặp `\r\n`.

### 1.2. Phản hồi của server

Mỗi lệnh client gửi lên nhận **đúng 1 phản hồi**, trừ các lệnh agent gửi khi thành công:
`HEARTBEAT`, `OUT`, `END` — server **không phản hồi** (lỗi vẫn có phản hồi).

Phản hồi có 2 dạng:

```
Dạng 1 dòng:      MÃ_SỐ TÊN_MÃ [dữ liệu]\r\n

Dạng nhiều dòng:  MÃ_SỐ TÊN_MÃ <n>\r\n
                  <dòng dữ liệu 1>\r\n
                  ...
                  <dòng dữ liệu n>\r\n
```

- `MÃ_SỐ`: 3 chữ số, chương trình dựa vào đây để xử lý.
- `TÊN_MÃ`: tên ngắn để người đọc dễ hiểu (vd `OK`, `BAD_SYNTAX`).
- Dạng nhiều dòng chỉ dùng cho `120 LIST` và `130 RESULT`. Client đọc dòng đầu, lấy `<n>`,
  rồi đọc thêm **đúng `<n>` dòng**. `<n>` có thể bằng 0.

### 1.3. Giới hạn tham số

| Tham số      | Quy định                                                    |
|--------------|-------------------------------------------------------------|
| `<hostname>` | 1–63 ký tự, chỉ gồm chữ, số, `-`, `_`, `.` (`MAX_HOSTNAME`) |
| `<ip>`       | Địa chỉ IPv4 dạng chấm, vd `192.168.1.10`                   |
| `cpu=<n>`    | Số nguyên 0–100 (phần trăm CPU đang dùng)                   |
| `ram=<n>`    | Số nguyên 0–100 (phần trăm RAM đang dùng)                   |
| `mem=<u>/<t>` | (Tuỳ chọn) RAM đã dùng / tổng RAM, đơn vị MB: số nguyên 1–9 chữ số, `<t>` ≥ 1, `<u>` ≤ `<t>` |
| `<username>` | 1–31 ký tự, không có dấu cách (`MAX_USERNAME`)              |
| `<password>` | 1–31 ký tự, không có dấu cách (`MAX_PASSWORD`)              |
| `<khoá>`     | 8–63 ký tự in được, không có dấu cách (`MIN_AGENT_KEY`, `MAX_AGENT_KEY`) |
| `<job_id>`   | Số nguyên dương do server cấp                               |
| `<tên_file>` | 1–63 ký tự, chỉ gồm chữ, số, `.`, `-`, `_`, không bắt đầu bằng `.` (`MAX_FILENAME`) |
| `<số_byte>`  | Kích thước file: 1–9 chữ số, 0 … `MAX_FILE_SIZE` (10 MB)     |
| `<base64>`   | Dữ liệu file mã hoá Base64 (RFC 4648), độ dài chia hết cho 4 |
| `<crc32>`    | CRC-32 (như zip/PNG) của cả file, đúng 8 chữ số hex          |
| `<nội dung...>`, `<câu lệnh...>` | Phần còn lại của dòng, ≥ 1 ký tự, không có ký tự điều khiển |

Sai bất kỳ quy định nào → `201 BAD_SYNTAX`.

### 1.4. Vai trò của một kết nối

Khi mới kết nối, server chưa biết bên kia là ai. Vai trò được xác định bởi lệnh đầu tiên thành công:

- `HELLO AGENT ...` thành công → kết nối là **agent**.
- `LOGIN ...` thành công → kết nối là **admin**.

Một kết nối chỉ có 1 vai trò. Lệnh dành cho vai trò khác sẽ bị từ chối (mã 3xx).

### 1.5. Các hằng số thời gian và giới hạn

| Hằng số              | Giá trị  | Ý nghĩa                                                        |
|----------------------|----------|----------------------------------------------------------------|
| `DEFAULT_PORT`       | 5500     | Cổng mặc định của server                                       |
| `HEARTBEAT_INTERVAL` | 5 giây   | Chu kỳ agent gửi `HEARTBEAT`                                   |
| `AGENT_TIMEOUT`      | 15 giây  | Quá thời gian này không nhận heartbeat → server coi máy `offline` |
| `JOB_TIMEOUT`        | 10 giây  | Server chờ agent trả kết quả 1 job tối đa bao lâu              |
| `EXEC_TIMEOUT`       | 5 giây   | Agent chạy lệnh của `PS`/`EXEC` tối đa bao lâu, quá thì dừng lệnh |
| `KILL_WAIT_MS`       | 2000 ms  | `KILL`: chờ tiến trình tự thoát sau `SIGTERM`, quá thì `SIGKILL` |
| `MAX_JOB_LINES`      | 200 dòng | Số dòng output tối đa server giữ lại cho 1 job                 |
| `MAX_FILE_SIZE`      | 10 MB    | `PUT`: kích thước file tối đa                                  |
| `FILE_CHUNK`         | 600 byte | `PUT`: số byte mỗi dòng `DATA` (= 800 ký tự Base64)            |

---

## 2. Bảng mã phản hồi

| Nhóm | Ý nghĩa                           |
|------|-----------------------------------|
| 1xx  | Thành công                        |
| 2xx  | Lỗi cú pháp / lệnh không tồn tại  |
| 3xx  | Lỗi xác thực / quyền / trạng thái |
| 5xx  | Lỗi phía server hoặc agent        |

| Mã  | Tên                 | Hằng số trong code      | Ý nghĩa                                                         |
|-----|---------------------|-------------------------|-----------------------------------------------------------------|
| 100 | `OK`                | `RES_OK`                | Lệnh thực hiện thành công                                       |
| 101 | `BYE`               | `RES_BYE`               | Đồng ý đóng kết nối (trả lời `QUIT`)                            |
| 110 | `LOGIN_OK`          | `RES_LOGIN_OK`          | Đăng nhập thành công                                            |
| 120 | `LIST`              | `RES_LIST`              | Danh sách nhiều dòng: máy (mục 3.5) hoặc cảnh báo (mục 3.6)     |
| 130 | `RESULT`            | `RES_RESULT`            | Kết quả lệnh điều khiển, nhiều dòng (mục 4)                     |
| 140 | `READY`             | `RES_READY`             | `PUT`: server sẵn sàng nhận dữ liệu file (mục 4.7)              |
| 200 | `UNKNOWN_CMD`       | `RES_UNKNOWN_CMD`       | Lệnh không tồn tại                                              |
| 201 | `BAD_SYNTAX`        | `RES_BAD_SYNTAX`        | Sai số lượng hoặc định dạng tham số                             |
| 202 | `LINE_TOO_LONG`     | `RES_LINE_TOO_LONG`     | Dòng dài quá `MAX_LINE` byte, cả dòng bị bỏ                     |
| 300 | `NOT_LOGGED_IN`     | `RES_NOT_LOGGED_IN`     | Lệnh cần đăng nhập admin nhưng kết nối chưa đăng nhập           |
| 301 | `WRONG_PASS`        | `RES_WRONG_PASS`        | Sai tên đăng nhập hoặc mật khẩu; hoặc agent sai/thiếu khoá      |
| 302 | `ALREADY_LOGGED_IN` | `RES_ALREADY_LOGGED_IN` | Kết nối đã có vai trò (đã `HELLO` hoặc đã `LOGIN`)               |
| 303 | `NOT_REGISTERED`    | `RES_NOT_REGISTERED`    | Lệnh của agent (`HEARTBEAT`, `OUT`, `END`) từ kết nối chưa `HELLO`, hoặc hostname không khớp |
| 304 | `HOSTNAME_IN_USE`   | `RES_HOSTNAME_IN_USE`   | `HELLO` với hostname đang được 1 agent online khác sử dụng       |
| 305 | `AGENT_NOT_FOUND`   | `RES_AGENT_NOT_FOUND`   | Lệnh điều khiển tới hostname server chưa từng biết              |
| 306 | `AGENT_OFFLINE`     | `RES_AGENT_OFFLINE`     | Máy đang offline, hoặc mất kết nối trong lúc chạy job            |
| 307 | `FORBIDDEN`         | `RES_FORBIDDEN`         | Agent từ chối lệnh (chưa bật quyền `POWER`/`EXEC`)              |
| 308 | `BUSY`              | `RES_BUSY`              | Admin gửi lệnh khi đang chờ kết quả 1 job khác                  |
| 309 | `NO_SUCH_PROCESS`   | `RES_NO_SUCH_PROCESS`   | `KILL`: máy không có tiến trình với PID đó                      |
| 500 | `SERVER_ERR`        | `RES_SERVER_ERR`        | Lỗi nội bộ của server hoặc agent                                |
| 501 | `SERVER_FULL`       | `RES_SERVER_FULL`       | Server đã đủ số kết nối tối đa, server đóng kết nối ngay sau đó  |
| 502 | `AGENT_TIMEOUT`     | `RES_AGENT_TIMEOUT`     | Agent không trả kết quả job trong `JOB_TIMEOUT` = 10 giây        |

> `301 WRONG_PASS` dùng chung cho cả sai username lẫn sai password, để người ngoài
> không dò được username nào tồn tại.

**Quy tắc kiểm tra theo thứ tự:** server kiểm tra lệnh có tồn tại không (200) → admin có đang
chờ job không (308) → đúng cú pháp không (201) → có quyền / đúng trạng thái không (3xx) → thực hiện.

---

## 3. Lệnh cơ bản

### 3.1. `HELLO` — agent đăng ký với server

- **Ai gửi:** agent, ngay sau khi kết nối.
- **Cú pháp:** `HELLO AGENT <hostname> <ip> [<khoá>]`
- **Ý nghĩa:** báo cho server biết kết nối này là agent của máy `<hostname>` có địa chỉ `<ip>`.
  Server thêm máy vào danh sách với trạng thái `online`. Nếu hostname đã có trong danh sách
  ở trạng thái `offline` (máy kết nối lại) thì server cập nhật thông tin và đánh dấu lại `online`.
- **Xác thực agent:** server và mọi agent dùng chung 1 **khoá bí mật** đọc từ file
  (mặc định `agent.key`, đổi bằng `--agent-key` / `--key-file`). Nếu server có khoá, agent
  phải gửi đúng `<khoá>` mới được đăng ký; nhờ vậy máy lạ biết địa chỉ server cũng không giả
  làm agent được. Server so sánh khoá trong thời gian không đổi và **không ghi khoá vào log**.
  Server không có file khoá thì bỏ qua `<khoá>` (chỉ nên dùng khi thử, server ghi cảnh báo).
- **Phản hồi:**
  - `100 OK` — đăng ký thành công
  - `201 BAD_SYNTAX` — thiếu/thừa tham số, từ thứ hai không phải `AGENT`, hostname hoặc ip sai định dạng
  - `301 WRONG_PASS` — server yêu cầu khoá mà agent không gửi, gửi sai hoặc sai định dạng
  - `302 ALREADY_LOGGED_IN` — kết nối này đã `HELLO` hoặc đã `LOGIN` trước đó
  - `304 HOSTNAME_IN_USE` — hostname đang `online` trên 1 kết nối khác
- **Ví dụ:**
  ```
  C: HELLO AGENT lab1-pc01 192.168.1.11 7f3a9c0e5b2d41e8
  S: 100 OK

  C: HELLO AGENT may-la 10.0.0.66
  S: 301 WRONG_PASS
  ```

### 3.2. `HEARTBEAT` — agent báo còn sống

- **Ai gửi:** agent, định kỳ mỗi `HEARTBEAT_INTERVAL` = 5 giây sau khi `HELLO` thành công.
- **Cú pháp:** `HEARTBEAT <hostname> cpu=<n> ram=<n> [mem=<đã dùng MB>/<tổng MB>]`
- **Ý nghĩa:** cập nhật % CPU, % RAM, (tuỳ chọn) dung lượng RAM đã dùng / tổng và thời điểm
  nhận heartbeat cuối cùng của máy. Trường `mem=` được thêm sau: agent không gửi thì server
  coi như không biết dung lượng (cột tương ứng trong `LIST_AGENTS` là `-`).
  Máy chuyển sang `offline` (vẫn giữ trong danh sách) khi:
  - kết nối bị đóng (agent gửi `QUIT`, tắt đột ngột, mất mạng được TCP phát hiện), hoặc
  - quá `AGENT_TIMEOUT` = 15 giây (tức lỡ 3 heartbeat liên tiếp) không nhận được heartbeat.
    Khi đó server coi agent đã treo và **chủ động đóng kết nối**.
  Server kiểm tra timeout ít nhất 1 lần/giây (timeout 1 giây của `select()`).
- **Phản hồi:**
  - Thành công: **không có phản hồi**
  - `201 BAD_SYNTAX` — sai số tham số, thiếu tiền tố `cpu=`/`ram=`/`mem=` hoặc sai thứ tự,
    giá trị không phải số nguyên 0–100, `mem=` sai định dạng hoặc đã dùng > tổng
  - `303 NOT_REGISTERED` — kết nối chưa `HELLO`, hoặc `<hostname>` khác hostname đã đăng ký
- **Ví dụ:**
  ```
  C: HEARTBEAT lab1-pc01 cpu=23 ram=61
     (server không trả lời)
  C: HEARTBEAT lab1-pc01 cpu=23 ram=69 mem=11264/16384
     (server không trả lời; máy dùng 11 GB / 16 GB)
  C: HEARTBEAT lab1-pc01 cpu=150 ram=61
  S: 201 BAD_SYNTAX
  ```

### 3.3. `LOGIN` — admin đăng nhập

- **Ai gửi:** admin, ngay sau khi kết nối.
- **Cú pháp:** `LOGIN <username> <password>`
- **Ý nghĩa:** xác thực quản trị viên. Server đọc danh sách tài khoản từ file khi khởi động
  (mặc định `accounts.txt`, mỗi dòng `<username> <password>`); file mẫu có tài khoản `admin` / `123456`.
  Mật khẩu gửi dạng rõ (plain text) — đây là giới hạn đã biết của bài tập, chưa mã hoá.
- **Phản hồi:**
  - `110 LOGIN_OK <username>`
  - `201 BAD_SYNTAX` — thiếu/thừa tham số, quá độ dài cho phép
  - `301 WRONG_PASS` — sai username hoặc password
  - `302 ALREADY_LOGGED_IN` — kết nối đã đăng nhập, hoặc là kết nối agent
- **Ví dụ:**
  ```
  C: LOGIN admin secret123
  S: 110 LOGIN_OK admin
  ```
  ```
  C: LOGIN admin wrongpass
  S: 301 WRONG_PASS
  ```

### 3.4. `LOGOUT` — admin đăng xuất

- **Ai gửi:** admin đã đăng nhập.
- **Cú pháp:** `LOGOUT` (không có tham số)
- **Ý nghĩa:** huỷ đăng nhập nhưng **giữ kết nối**. Sau đó có thể `LOGIN` lại.
- **Phản hồi:**
  - `100 OK`
  - `201 BAD_SYNTAX` — có tham số thừa
  - `300 NOT_LOGGED_IN` — chưa đăng nhập (kể cả khi là kết nối agent)
- **Ví dụ:**
  ```
  C: LOGOUT
  S: 100 OK
  ```

### 3.5. `LIST_AGENTS` — admin xem danh sách máy

- **Ai gửi:** admin, **chỉ khi đã đăng nhập**.
- **Cú pháp:** `LIST_AGENTS` (không có tham số)
- **Ý nghĩa:** lấy danh sách tất cả các máy server biết (cả `online` và `offline`).
- **Phản hồi:**
  - `120 LIST <n>` rồi **đúng `<n>` dòng**, mỗi dòng 1 máy:
    ```
    <hostname> <status> <cpu> <ram> <ip> <last_seen> <mem_used> <mem_total> <alert>
    ```
    - `<status>`: `online` hoặc `offline`
    - `<cpu>`, `<ram>`: % của heartbeat gần nhất. Dùng `-` khi máy `offline`,
      hoặc khi máy `online` nhưng chưa gửi heartbeat nào.
    - `<ip>`: IP agent khai báo trong `HELLO`
    - `<last_seen>`: số giây kể từ `HELLO`/`HEARTBEAT` gần nhất
    - `<mem_used>`, `<mem_total>`: RAM đã dùng / tổng (MB) từ trường `mem=` của heartbeat gần
      nhất. Dùng `-` khi `<cpu>` là `-` hoặc agent không gửi `mem=`. Hai cột này thêm sau ở
      cuối dòng, nên client cũ chỉ đọc 6 cột đầu vẫn chạy đúng.
    - `<alert>`: máy đang bị **cảnh báo vượt ngưỡng** (mục 3.6): `cpu`, `ram`, `cpu,ram`,
      hoặc `-` (bình thường, hoặc máy `offline`).
    - `<n>` có thể bằng 0
  - `201 BAD_SYNTAX` — có tham số thừa
  - `300 NOT_LOGGED_IN` — chưa đăng nhập
- **Ví dụ:**
  ```
  C: LIST_AGENTS
  S: 120 LIST 2
  S: lab1-pc01 online 97 69 192.168.1.11 2 11264 16384 cpu
  S: lab1-pc02 offline - - 192.168.1.12 47 - - -
  ```

### 3.6. Cảnh báo vượt ngưỡng và lệnh `ALERTS`

Server tự kiểm tra số liệu trong mỗi `HEARTBEAT`:

- **Bật cảnh báo** khi `cpu` (hoặc `ram`) **≥ ngưỡng** trong `ALERT_SAMPLES` = 2 heartbeat
  **liên tiếp** (~10 giây) — tránh báo nhầm khi CPU vọt lên 1 lần.
- **Tắt cảnh báo** khi giá trị xuống **dưới (ngưỡng − 5)** — tránh bật/tắt liên tục khi số liệu
  dao động quanh ngưỡng. Máy `offline` thì bỏ cảnh báo.
- Ngưỡng mặc định 90% cho cả CPU và RAM, đổi khi chạy server:
  `./bin/server --cpu-alert 80 --ram-alert 85 5500`.
- Mỗi lần bật/tắt: server ghi log (`ALERT lab1-pc01: cpu 97% >= 90% ...`) và lưu vào lịch sử
  (giữ `MAX_ALERT_EVENTS` = 50 sự kiện gần nhất). Trạng thái hiện tại nằm ở cột `<alert>` của
  `LIST_AGENTS`; giao diện web hỏi danh sách 2 giây/lần nên thấy cảnh báo gần như ngay.

**`ALERTS`** — admin xem lịch sử cảnh báo.

- **Ai gửi:** admin, **chỉ khi đã đăng nhập**.
- **Cú pháp:** `ALERTS` (không có tham số)
- **Phản hồi:**
  - `120 LIST <n>` rồi `<n>` dòng, **mới nhất trước**:
    ```
    <giây_trước> <hostname> cpu|ram on|off <giá_trị> <ngưỡng>
    ```
    `on` = bắt đầu vượt ngưỡng, `off` = trở lại bình thường; `<giá_trị>` là % lúc đó.
  - `201 BAD_SYNTAX` — có tham số thừa
  - `300 NOT_LOGGED_IN` — chưa đăng nhập
- **Ví dụ:**
  ```
  C: ALERTS
  S: 120 LIST 2
  S: 12 lab1-pc01 cpu off 40 90
  S: 95 lab1-pc01 cpu on 97 90
  ```

### 3.7. `QUIT` — đóng kết nối

- **Ai gửi:** agent hoặc admin, bất cứ lúc nào (kể cả khi admin đang chờ job).
- **Cú pháp:** `QUIT` (không có tham số)
- **Ý nghĩa:** server trả lời rồi đóng kết nối. Nếu là agent thì máy chuyển `offline`
  (job đang chạy trên máy đó kết thúc với `306`); nếu là admin thì tự động đăng xuất và
  huỷ job đang chờ (kết quả về sau bị bỏ).
- **Phản hồi:**
  - `101 BYE`
  - `201 BAD_SYNTAX` — có tham số thừa (kết nối **không** bị đóng)
- **Ví dụ:**
  ```
  C: QUIT
  S: 101 BYE
  ```

---

## 4. Lệnh điều khiển máy

### 4.1. Cơ chế job

Admin không kết nối thẳng tới agent: server **chuyển tiếp** lệnh. Mỗi lệnh điều khiển là 1 **job**.

```
admin --NOTIFY/PS/POWER/EXEC/KILL--> server --JOB <id> ...--> agent
admin <--130 RESULT <n> + n dòng-- server <--OUT <id> ... (0..n lần) + END <id> ...-- agent
```

1. Admin gửi lệnh điều khiển. Server kiểm tra rồi cấp `<job_id>` mới, gửi `JOB` xuống agent.
   **Server chưa trả lời admin ngay** — admin chờ.
2. Agent thực hiện, gửi từng dòng kết quả bằng `OUT`, cuối cùng gửi `END` kèm mã kết quả.
3. Khi nhận `END`, server trả cho admin:
   - `END ... 100 OK` → `130 RESULT <n>` + `<n>` dòng output đã nhận.
   - `END ... <mã khác>` → 1 dòng `<mã> <TÊN_MÃ>` (vd `307 FORBIDDEN`), bỏ output.
4. Các trường hợp kết thúc khác:
   - Quá `JOB_TIMEOUT` = 10 giây chưa có `END` → admin nhận `502 AGENT_TIMEOUT`.
   - Agent mất kết nối trước khi gửi `END` → admin nhận `306 AGENT_OFFLINE`.
   - Admin `QUIT`/mất kết nối → job bị huỷ; `OUT`/`END` đến sau bị server bỏ qua.

Quy tắc:
- Mỗi admin chỉ có **tối đa 1 job đang chờ**. Trong lúc chờ, mọi lệnh khác (trừ `QUIT`)
  nhận `308 BUSY`.
- Server giữ tối đa `MAX_JOB_LINES` = 200 dòng output. Nếu agent gửi nhiều hơn, phần thừa bị bỏ
  và kết quả có thêm 1 dòng cuối `... (output bi cat, chi giu 200 dong)`.
- `OUT`/`END` mang `<job_id>` không tồn tại (job đã xong, đã quá hạn hoặc bị huỷ) hoặc không
  phải của agent đó → server **bỏ qua, không phản hồi** (chỉ ghi log).

Các lỗi chung cho mọi lệnh điều khiển (trả ngay, không tạo job):

| Mã | Khi nào |
|----|---------|
| `201 BAD_SYNTAX` | Sai số tham số, hostname sai định dạng, nội dung rỗng/có ký tự điều khiển, hoặc dòng `JOB` tạo ra vượt `MAX_LINE` |
| `300 NOT_LOGGED_IN` | Chưa đăng nhập |
| `305 AGENT_NOT_FOUND` | Server chưa từng biết hostname này |
| `306 AGENT_OFFLINE` | Máy đang offline |
| `308 BUSY` | Admin đang chờ 1 job khác |

### 4.2. `NOTIFY` — gửi thông báo tới máy

- **Ai gửi:** admin đã đăng nhập.
- **Cú pháp:** `NOTIFY <hostname> <nội dung...>`
- **Ý nghĩa:** agent hiển thị `<nội dung>` cho người dùng máy đó (in ra terminal; có thể bật
  popup bằng `osascript` trên macOS, `notify-send` trên Linux).
- **Kết quả:** `130 RESULT <n>` (thường 0–1 dòng xác nhận).
- **Ví dụ:**
  ```
  admin  -> server: NOTIFY lab1-pc01 Het gio thuc hanh, vui long luu bai
  server -> agent : JOB 7 NOTIFY Het gio thuc hanh, vui long luu bai
  agent  -> server: OUT 7 da hien thong bao
  agent  -> server: END 7 100 OK
  server -> admin : 130 RESULT 1
  server -> admin : da hien thong bao
  ```

**Gửi tới nhiều máy:** thay `<hostname>` bằng

- `*` — mọi máy đang `online` (cả phòng). Không có máy nào online → `306 AGENT_OFFLINE`.
- `<h1>,<h2>,...` — danh sách hostname cách nhau bởi dấu phẩy, không có dấu cách, tối đa
  `MAX_TARGETS` = 64 máy; hostname trùng chỉ tính 1 lần. Phần rỗng (`pc01,,pc02`), hostname sai
  định dạng → `201 BAD_SYNTAX`.

Server tạo **1 job cho mỗi máy** (gửi `JOB` tới các agent cùng lúc), các job này thuộc 1
**nhóm**. Admin vẫn chỉ chờ 1 phản hồi: khi mọi máy đã xong (hoặc lỗi, hoặc quá
`JOB_TIMEOUT`), admin nhận `130 RESULT <n>` + **mỗi máy 1 dòng** theo đúng thứ tự trong lệnh:
`<hostname> <mã> <TÊN_MÃ>` (output riêng của từng agent bị bỏ). Máy không tồn tại / offline có
kết quả ngay, không làm lỗi cả lệnh.

```
admin  -> server: NOTIFY pc01,pc02,pc09 Het gio
server -> agent pc01: JOB 21 NOTIFY Het gio
server -> agent pc02: JOB 22 NOTIFY Het gio
agent pc02 -> server: OUT 22 da hien thong bao
agent pc02 -> server: END 22 100 OK
agent pc01 -> server: END 21 100 OK
server -> admin : 130 RESULT 3
server -> admin : pc01 100 OK
server -> admin : pc02 100 OK
server -> admin : pc09 306 AGENT_OFFLINE
```

Chỉ `NOTIFY` nhận nhiều máy; `PS`, `POWER`, `EXEC`, `KILL` với `*` hoặc dấu phẩy → `201`.

### 4.3. `PS` — xem tiến trình của máy

- **Ai gửi:** admin đã đăng nhập.
- **Cú pháp:** `PS <hostname>`
- **Ý nghĩa:** agent chạy `ps` (tối đa `EXEC_TIMEOUT` = 5 giây) và gửi về danh sách tiến trình
  tốn CPU nhất (tối đa 50 tiến trình, dòng đầu là tiêu đề cột).
- **Kết quả:** `130 RESULT <n>` + bảng tiến trình.
- **Ví dụ:**
  ```
  admin  -> server: PS lab1-pc01
  server -> agent : JOB 8 PS
  agent  -> server: OUT 8   PID %CPU %MEM COMMAND
  agent  -> server: OUT 8  1234 35.0  4.1 firefox
  agent  -> server: END 8 100 OK
  server -> admin : 130 RESULT 2
  server -> admin :   PID %CPU %MEM COMMAND
  server -> admin :  1234 35.0  4.1 firefox
  ```

### 4.4. `POWER` — tắt / khởi động lại máy

- **Ai gửi:** admin đã đăng nhập.
- **Cú pháp:** `POWER <hostname> shutdown|reboot`
- **Ý nghĩa:** yêu cầu agent tắt (`shutdown`) hoặc khởi động lại (`reboot`) máy.
  - **Mặc định agent chỉ giả lập**: không tắt máy thật, trả về 1 dòng `SIMULATED shutdown`.
  - Chỉ khi agent được chạy với cờ `--allow-power` mới thực hiện thật. Nếu không thực hiện
    được (vd không đủ quyền) → `END <id> 500 SERVER_ERR`.
- **Kết quả:** `130 RESULT <n>`; lỗi riêng: `201 BAD_SYNTAX` nếu tham số thứ 2 không phải
  `shutdown`/`reboot`.
- **Ví dụ:**
  ```
  admin  -> server: POWER lab1-pc01 reboot
  server -> agent : JOB 9 POWER reboot
  agent  -> server: OUT 9 SIMULATED reboot
  agent  -> server: END 9 100 OK
  server -> admin : 130 RESULT 1
  server -> admin : SIMULATED reboot
  ```

### 4.5. `EXEC` — chạy lệnh từ xa

- **Ai gửi:** admin đã đăng nhập.
- **Cú pháp:** `EXEC <hostname> <câu lệnh...>`
- **Ý nghĩa:** agent chạy `<câu lệnh>` bằng `/bin/sh -c` và gửi về output (stdout + stderr).
  - **Mặc định bị tắt**: agent trả `END <id> 307 FORBIDDEN`. Chỉ khi agent được chạy với cờ
    `--allow-exec` mới thực hiện.
  - Lệnh chạy tối đa `EXEC_TIMEOUT` = 5 giây, quá thì agent dừng lệnh.
  - Dòng output cuối do agent thêm: `[exit code <n>]` hoặc `[killed after 5s]`.
  - Server ghi log đầy đủ câu lệnh và admin đã gửi.
- **Kết quả:** `130 RESULT <n>` (kể cả khi lệnh trả exit code khác 0); `307 FORBIDDEN`.
- **Ví dụ:**
  ```
  admin  -> server: EXEC lab1-pc01 uptime
  server -> agent : JOB 10 EXEC uptime
  agent  -> server: OUT 10 10:02  up 3 days,  2 users, load averages: 1.20 1.05 0.98
  agent  -> server: OUT 10 [exit code 0]
  agent  -> server: END 10 100 OK
  server -> admin : 130 RESULT 2
  ...
  ```

> **Bảo mật:** `EXEC` cho phép chạy lệnh tuỳ ý trên máy lab, và giao thức chưa mã hoá. Vì vậy
> agent phải chủ động bật `--allow-exec`, server chỉ nhận lệnh từ admin đã đăng nhập và ghi log
> mọi lệnh. Khi chạy qua Internet, chỉ mở port của server cho IP tin cậy.

### 4.6. `KILL` — kết thúc 1 tiến trình

- **Ai gửi:** admin đã đăng nhập (thường sau khi xem `PS` để biết PID).
- **Cú pháp:** `KILL <hostname> <pid>` — `<pid>`: 1–9 chữ số, ≥ 2 (không cho phép PID 1,
  tiến trình gốc của hệ điều hành).
- **Ý nghĩa:** agent gửi `SIGTERM` (tiến trình có cơ hội tự dọn dẹp), chờ tối đa
  `KILL_WAIT_MS` = 2 giây; nếu vẫn chạy thì gửi `SIGKILL` (không chặn được).
  - Agent chỉ kết thúc được tiến trình **cùng user** với agent (trừ khi chạy agent bằng root);
    agent từ chối kết thúc chính nó.
  - Không cần cờ quyền: thấp hơn nhiều so với `EXEC` (không chạy được lệnh tuỳ ý).
- **Kết quả:** `130 RESULT 1` + 1 dòng mô tả; `309 NO_SUCH_PROCESS` (không có PID đó);
  `307 FORBIDDEN` (tiến trình của user khác, hoặc chính agent).
- **Ví dụ:**
  ```
  admin  -> server: KILL lab1-pc01 4321
  server -> agent : JOB 11 KILL 4321
  agent  -> server: OUT 11 da ket thuc pid 4321 (chrome) bang SIGTERM
  agent  -> server: END 11 100 OK
  server -> admin : 130 RESULT 1
  server -> admin : da ket thuc pid 4321 (chrome) bang SIGTERM
  ```

### 4.7. `PUT` — gửi file xuống máy

Dùng để phát đề thi, tài liệu… cho máy trạm. Vì giao thức là text theo dòng, nội dung file
(có thể là nhị phân) được **mã hoá Base64** và chia thành nhiều dòng `DATA`.

- **Ai gửi:** admin, **chỉ khi đã đăng nhập**.
- **Trình tự:**
  1. Admin: `PUT <hostname> <tên_file> <số_byte>`
  2. Server kiểm tra như mọi lệnh điều khiển (cú pháp, đăng nhập, máy tồn tại/online, `BUSY`),
     tạo job, gửi `JOB <id> PUT <tên_file> <số_byte>` cho agent và trả admin **`140 READY`**.
     Lỗi thì trả mã lỗi như bảng ở mục 4.1 và dừng ở đây.
  3. Admin gửi lần lượt `DATA <base64>` — mỗi dòng `FILE_CHUNK` = 600 byte của file. Server
     **không phản hồi**, chuyển xuống agent dạng `DATA <id> <base64>` và gia hạn `JOB_TIMEOUT`.
  4. Admin gửi `EOF <crc32>`. Server kiểm tra đã nhận đủ `<số_byte>` rồi chuyển `EOF <id> <crc32>`.
  5. Agent ghi dần vào file tạm `.<tên_file>.part`; khi nhận `EOF` thì so số byte và CRC-32.
     Đúng → đổi tên thành `<thư_mục_nhận>/<tên_file>` (ghi đè nếu đã có), trả
     `OUT <id> da luu ...` + `END <id> 100 OK`. Sai → xoá file tạm, `END <id> 201 BAD_SYNTAX`.
  6. Admin nhận `130 RESULT 1` + `da luu received/de-thi.pdf (52341 bytes, crc32 1a2b3c4d)`.
- **Lỗi giữa chừng** (Base64 sai, nhiều byte hơn khai báo, `EOF` khi chưa đủ byte, `<crc32>`
  sai định dạng, agent báo lỗi hoặc mất kết nối, quá `JOB_TIMEOUT` không có `DATA`): job kết thúc,
  admin nhận **đúng 1** phản hồi lỗi (`201`, `306`, `500`, `502`). Các `DATA`/`EOF` admin gửi tiếp
  sau đó bị server **bỏ qua im lặng**, nên admin cứ gửi hết rồi đọc 1 phản hồi là đủ.
- `DATA`/`EOF` khi không có `PUT` đang chạy cũng bị bỏ qua, không phản hồi. Server không ghi
  dòng `DATA` vào log.
- Tên file không chứa `/` và không bắt đầu bằng `.` → không thể ghi ra ngoài thư mục nhận
  (`../../etc/passwd`) hay tạo file ẩn. Thư mục nhận của agent: `--recv-dir` (mặc định `received/`).
- **Ví dụ** (file 6 byte "foobar"):
  ```
  C: PUT lab1-pc01 bai.txt 6
  S: 140 READY
  C: DATA Zm9vYmFy
  C: EOF 9ef61f95
  S: 130 RESULT 1
  S: da luu received/bai.txt (6 bytes, crc32 9ef61f95)
  ```
  Giữa server và agent:
  ```
  S→A: JOB 12 PUT bai.txt 6
  S→A: DATA 12 Zm9vYmFy
  S→A: EOF 12 9ef61f95
  A→S: OUT 12 da luu received/bai.txt (6 bytes, crc32 9ef61f95)
  A→S: END 12 100 OK
  ```

### 4.8. `JOB`, `OUT`, `END` — giữa server và agent

| Lệnh  | Chiều           | Cú pháp                                    |
|-------|-----------------|--------------------------------------------|
| `JOB` | server → agent  | `JOB <job_id> NOTIFY <nội dung...>`        |
|       |                 | `JOB <job_id> PS`                          |
|       |                 | `JOB <job_id> POWER shutdown\|reboot`      |
|       |                 | `JOB <job_id> EXEC <câu lệnh...>`          |
|       |                 | `JOB <job_id> KILL <pid>`                  |
|       |                 | `JOB <job_id> PUT <tên_file> <số_byte>`, tiếp theo `DATA <job_id> <base64>`… và `EOF <job_id> <crc32>` (mục 4.7) |
| `OUT` | agent → server  | `OUT <job_id> <1 dòng output...>`, hoặc `OUT <job_id>` cho dòng trống |
| `END` | agent → server  | `END <job_id> <mã> <TÊN_MÃ>`                |

- Agent phải gửi `END` cho **mọi** `JOB` nhận được (với `PUT`: sau khi nhận `EOF` hoặc khi lỗi), kể cả khi từ chối (`307 FORBIDDEN`) hoặc
  lỗi (`500 SERVER_ERR`). `JOB` có loại lạ → `END <id> 201 BAD_SYNTAX`.
- Mã trong `END`: `100 OK`, `201 BAD_SYNTAX`, `307 FORBIDDEN`, `309 NO_SUCH_PROCESS`, `500 SERVER_ERR`.
- Thành công: server **không phản hồi** `OUT`/`END`. Lỗi: `201 BAD_SYNTAX` (sai định dạng),
  `303 NOT_REGISTERED` (kết nối không phải agent).
- Mỗi dòng `OUT` (tính cả `OUT <id> ` và `\r\n`) không được vượt `MAX_LINE`; output dài hơn thì
  agent cắt bớt.

---

## 5. Tóm tắt các lệnh

| Lệnh          | Ai gửi       | Cú pháp                                | Phản hồi thành công  |
|---------------|--------------|----------------------------------------|----------------------|
| `HELLO`       | agent        | `HELLO AGENT <hostname> <ip> [<khoá>]` | `100 OK`             |
| `HEARTBEAT`   | agent        | `HEARTBEAT <hostname> cpu=<n> ram=<n>` | *(không phản hồi)*   |
| `OUT`         | agent        | `OUT <job_id> [<dòng...>]`             | *(không phản hồi)*   |
| `END`         | agent        | `END <job_id> <mã> <TÊN_MÃ>`           | *(không phản hồi)*   |
| `LOGIN`       | admin        | `LOGIN <username> <password>`          | `110 LOGIN_OK`       |
| `LOGOUT`      | admin        | `LOGOUT`                               | `100 OK`             |
| `LIST_AGENTS` | admin        | `LIST_AGENTS`                          | `120 LIST <n>` + n dòng |
| `ALERTS`      | admin        | `ALERTS`                               | `120 LIST <n>` + n dòng |
| `NOTIFY`      | admin        | `NOTIFY <hostname>\|<h1,h2,...>\|* <nội dung...>` | `130 RESULT <n>` + n dòng |
| `PS`          | admin        | `PS <hostname>`                        | `130 RESULT <n>` + n dòng |
| `POWER`       | admin        | `POWER <hostname> shutdown\|reboot`    | `130 RESULT <n>` + n dòng |
| `EXEC`        | admin        | `EXEC <hostname> <câu lệnh...>`        | `130 RESULT <n>` + n dòng |
| `KILL`        | admin        | `KILL <hostname> <pid>`                | `130 RESULT 1` + 1 dòng |
| `PUT`         | admin        | `PUT <hostname> <tên_file> <số_byte>`  | `140 READY`          |
| `DATA`        | admin        | `DATA <base64>`                        | *(không phản hồi)*   |
| `EOF`         | admin        | `EOF <crc32>`                          | `130 RESULT 1` + 1 dòng |
| `QUIT`        | agent, admin | `QUIT`                                 | `101 BYE`            |
| `JOB`         | server → agent | `JOB <job_id> <loại> [tham số...]`   | agent trả `OUT`... + `END` |

Lệnh không có trong bảng → `200 UNKNOWN_CMD`. Dòng quá dài → `202 LINE_TOO_LONG`.

---

## 6. Sơ đồ trình tự

### 6.1. Agent kết nối, admin xem danh sách

```
   agent (lab1-pc01)               server                          admin
        |                            |                               |
        |------ TCP connect -------->|                               |
        |  HELLO AGENT lab1-pc01     |                               |
        |        192.168.1.11        |                               |
        |--------------------------->|  thêm lab1-pc01, online       |
        |<--------- 100 OK ----------|                               |
        |                            |                               |
        |  HEARTBEAT lab1-pc01       |                               |
        |        cpu=23 ram=61       |                               |
        |--------------------------->|  cập nhật cpu, ram,           |
        |   (không có phản hồi)      |  last_heartbeat               |
        |                            |<-------- TCP connect ---------|
        |                            |                               |
        |                            |<---- LOGIN admin secret123 ---|
        |                            |---- 110 LOGIN_OK admin ------>|
        |   ... 5 giây sau ...       |                               |
        |  HEARTBEAT lab1-pc01       |                               |
        |        cpu=30 ram=62       |                               |
        |--------------------------->|                               |
        |                            |<-------- LIST_AGENTS ---------|
        |                            |--- 120 LIST 1 --------------->|
        |                            |--- lab1-pc01 online 30 62     |
        |                            |    192.168.1.11 1 ----------->|
        |   (tiếp tục heartbeat      |                               |
        |    mỗi 5 giây ...)         |                               |
```

### 6.2. Admin xem tiến trình của 1 máy (job)

```
   agent (lab1-pc01)               server                          admin
        |                            |<------- PS lab1-pc01 ---------|
        |                            |  tạo job 8, chờ tối đa 10s    |
        |<-------- JOB 8 PS ---------|                               |   (admin chờ)
        |  chạy ps (tối đa 5s)       |                               |
        |-- OUT 8   PID %CPU ... --->|  lưu dòng 1                   |
        |-- OUT 8  1234 35.0 ... --->|  lưu dòng 2                   |
        |------ END 8 100 OK ------->|  job xong                     |
        |                            |------- 130 RESULT 2 -------->|
        |                            |-------   PID %CPU ... ------->|
        |                            |-------  1234 35.0 ... ------->|
```

Nếu agent mất kết nối hoặc ngừng gửi heartbeat quá 15 giây, lần `LIST_AGENTS` tiếp theo sẽ
thấy `lab1-pc01 offline - - ...`; job đang chạy trên máy đó kết thúc với `306 AGENT_OFFLINE`.
