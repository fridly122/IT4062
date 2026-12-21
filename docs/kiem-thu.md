# Kiểm thử: unit test, coverage, load test

**Cập nhật:** 21/12/2026. Máy đo: MacBook Apple M1 (8 nhân), macOS, clang. Mọi kết nối qua `127.0.0.1`.

| Lệnh | Nội dung | Thời gian | Kết quả |
|------|----------|-----------|:-------:|
| `make test` | 5 bộ unit test C, **306 test** | ~5 giây | 306/306 PASS |
| `make itest` | Kiểm thử tích hợp (76) + hệ thống (67) + giao diện web (46) | ~2 phút | 189/189 PASS |
| `make coverage` | Đo độ phủ code bằng gcov | ~2 phút | Unit **96,8%**, tổng **95,5%** |
| `make loadtest` | Kiểm thử chịu tải, 5 kịch bản | ~30 giây | 13/13 PASS |

---

## 1. Unit test (`make test`)

Viết bằng C, không cần thư viện ngoài. Kết quả từng test in ra stderr, chương trình trả mã
khác 0 nếu có test FAIL. Hàm dùng chung ở `tests/test_util.h` (`CHECK`, `read_avail`...).

| File test | Kiểm tra | Số test | Cách làm |
|-----------|----------|:-------:|----------|
| `tests/test_stream.c` | `common/stream.c` | 6 | `socketpair()`: dòng trọn vẹn, bị cắt, dính nhau, cắt giữa `\r\n`, quá dài, đóng kết nối |
| `tests/test_common.c` | `common/log.c`, `net.c`, `keyfile.c`, `codec.c`, lỗi của `stream.c` | 37 | Ghi log ra file tạm rồi đọc lại; đọc file khoá agent (thiếu/sai/quá ngắn); Base64 theo ví dụ RFC 4648 + đủ 256 byte, CRC-32 chuẩn, tên file `PUT` hợp lệ/`../`; `tcp_connect` bằng IP / `localhost` / port đóng / tên miền không tồn tại; buffer đầy, dòng đúng bằng `MAX_LINE` |
| `tests/test_server.c` | `server/handler.c`, `jobs.c`, `agents.c`, `accounts.c` | 156 | Tự tạo mảng `clients[]` (không chạy `main.c`), mỗi client là 1 `socketpair`; gọi thẳng `handle_line()` rồi so khớp **từng byte** server gửi về. Đủ mọi mã lỗi 200–502, job: OUT/END sai, của agent khác, cắt 200 dòng, agent ngắt, admin thoát, timeout, bảng job đầy, bảng máy đầy; khoá agent; `KILL`; `NOTIFY` nhiều máy; cảnh báo vượt ngưỡng (bật/tắt, lịch sử vòng); `PUT`/`DATA`/`EOF` (thành công, lỗi giữa chừng, agent ngắt) |
| `tests/test_web.c` | `web/http.c`, `web/upstream.c` | 29 | Gửi request HTTP qua `socketpair`: GET/POST, cookie, body chia nhiều lần, 9 kiểu request sai/quá dài/đóng giữa chừng; giải mã form (`+`, `%XX`, UTF-8); escape JSON; mã trạng thái; kết nối tới server (phản hồi nhiều dòng, mất kết nối giữa chừng, LOGIN đúng/sai qua 1 server giả chạy ở tiến trình con) |
| `tests/test_agent.c` | `agent/jobs.c`, `agent/sysinfo.c` | 78 | `#include` thẳng file `.c` để test cả hàm `static`; file `/proc/stat`, `/proc/meminfo` **giả** (test được phần Linux trên macOS); phần tính % dùng chung với số cố định; đọc CPU/RAM thật của máy chạy test (Linux hoặc macOS); `EXEC_TIMEOUT` đổi thành 1 giây cho nhanh; `KILL` tiến trình `sleep` thật (SIGTERM, bỏ qua SIGTERM → SIGKILL); nhận file `PUT` vào thư mục tạm (CRC sai, thiếu byte, quá hạn, không tạo được thư mục) |

**An toàn khi test `POWER --allow-power`:** test tạo thư mục tạm chứa chương trình `shutdown`, `ps`,
`head` **giả** (script `exit 0` / `exit 1`) và đặt `PATH` chỉ gồm thư mục đó. Lệnh `shutdown`
thật không bao giờ được gọi.

## 2. Kiểm thử tích hợp và hệ thống (`make itest`)

- `tests/integration_test.py` (76 test): kiểm tra **giao thức** của server bằng agent/admin giả
  viết bằng Python, và 2 agent **thật** thực hiện job (NOTIFY, PS, POWER, EXEC, kill sau 5 giây,
  KILL 1 tiến trình thật, cảnh báo vượt ngưỡng, gửi file nhị phân 300 KB rồi so từng byte...).
- `tests/system_test.py` (67 test): chạy thật 3 chương trình như người dùng:
  - **server:** sai tham số; file tài khoản lỗi; port đang bị chiếm; đủ 64 kết nối thì trả 501;
    dòng quá dài thì trả 202; gửi rác không có `\r\n` thì bị ngắt; agent im lặng 15 giây thì bị
    coi là offline; Ctrl+C khi còn client.
  - **agent:** sai tham số; không có server. Dùng **server giả** (Python) để thử: server từ chối
    304, ngắt khi chờ HELLO, gửi dòng lạ hoặc dòng quá dài, ngắt giữa job.
  - **admin:** điều khiển bằng **stdin giả**, đi đủ menu 0–10 và mọi thông báo lỗi (gồm gửi file: file không có, quá 10 MB, tên sai). Một agent giả
    chạy trong thread để tự trả lời job. Có cả trường hợp hết input ở từng bước nhập và server
    tắt giữa chừng.
- `tests/web_test.py` (46 test): chạy thật `bin/web` + server + 1 agent giả, gọi HTTP như trình
  duyệt (giữ cookie): trang chính; đăng nhập đúng/sai/thiếu; gọi API khi chưa đăng nhập (401);
  danh sách máy dạng JSON (kèm cảnh báo), `/api/alerts`; đủ 5 lệnh + `NOTIFY` nhiều máy và các mã 305/306/307/201; tham số sai (400); sai
  method (405), sai đường dẫn (404), request rác (400); 17 phiên đăng nhập (vượt bảng 16 phiên);
  server giám sát tắt (502) rồi chạy lại (`bin/web` tự kết nối lại); Ctrl+C.

## 3. Coverage (`make coverage`)

`tests/coverage.py` build lại toàn bộ với `--coverage` vào `build/coverage/` (không đụng `bin/`),
chạy unit test, rồi chạy kiểm thử tích hợp, hệ thống và web trên chính các file chạy đó, sau đó gộp
kết quả `gcov` của mọi chương trình. Một dòng được tính là "đã chạy" nếu chạy ở bất kỳ chương
trình nào. Script trả mã 1 nếu 1 trong 2 con số dưới **90%**.

Hai chi tiết kỹ thuật:
- gcov chỉ ghi số liệu khi chương trình **thoát bình thường**, nên các test tắt server/agent
  bằng SIGINT (Ctrl+C), không dùng `kill`.
- Code chạy trong **tiến trình con** sau `fork()` (chạy lệnh EXEC/PS, popup NOTIFY) gọi
  `COV_FLUSH()` (`common/coverage.h`) để ghi số liệu trước `exec`/`_exit`. Build bình thường
  thì macro này không làm gì.

### Kết quả (clang, macOS)

| File | Dòng | Đã chạy | Unit test | Tổng |
|------|-----:|--------:|----------:|-----:|
| `common/log.c` | 28 | 28 | 100,0% | 100,0% |
| `common/net.c` | 26 | 25 | 96,2% | 96,2% |
| `common/stream.c` | 73 | 72 | 98,6% | 98,6% |
| `common/keyfile.c` | 32 | 32 | 100,0% | 100,0% |
| `common/codec.c` | 65 | 64 | 98,5% | 98,5% |
| `server/accounts.c` | 57 | 57 | 100,0% | 100,0% |
| `server/agents.c` | 129 | 127 | 98,4% | 98,4% |
| `server/handler.c` | 479 | 469 | 97,9% | 97,9% |
| `server/jobs.c` | 143 | 140 | 97,9% | 97,9% |
| `agent/jobs.c` | 368 | 344 | 93,5% | 93,5% |
| `agent/sysinfo.c` | 84 | 81 | 96,4% | 96,4% |
| `web/http.c` | 188 | 181 | 95,7% | 96,3% |
| `web/upstream.c` | 49 | 48 | 95,9% | 98,0% |
| **Các module (unit test)** | **1721** | **1666** | **96,8%** | |
| `server/main.c` | 202 | 190 | — | 94,1% |
| `agent/main.c` | 191 | 173 | — | 90,6% |
| `admin/main.c` | 417 | 389 | — | 93,3% |
| `web/main.c` | 374 | 353 | — | 94,4% |
| **Toàn bộ project** | **2905** | **2773** | | **95,5%** |

- "Unit test" tính trên các module, **không gồm 4 file `main.c`**: đó là vòng lặp chính và menu
  tương tác, được kiểm thử bằng kiểm thử hệ thống.
- Các dòng còn lại chưa chạy hầu hết là nhánh xử lý khi lời gọi hệ thống lỗi (`socket()`,
  `setsockopt()`, `listen()`, `accept()`, `select()`, `pipe()`, `fork()`, `calloc()`/`strdup()`
  hết bộ nhớ) hoặc Ctrl+C đúng lúc `send()`/`recv()` đang chạy. Các lỗi này không tạo ra được
  trong test thông thường. Danh sách chi tiết in ở cuối output của `make coverage`.
- Trên Linux dùng gcc: `CC=gcc GCOV=gcov make coverage`.

## 4. Kiểm thử chịu tải (`make loadtest`)

`tests/load_test.py` tự bật server rồi chạy 5 kịch bản. Tiêu chí **ĐẠT**:
- không có lỗi hay mất phản hồi nào, server không crash;
- p99 độ trễ < 200 ms;
- RAM của server không tăng quá 5 MB (không rò rỉ).

| # | Kịch bản | Kết quả đo |
|---|----------|------------|
| 1 | **Sức chứa:** 64 kết nối cùng lúc đăng nhập | Cả 64 kết nối được phục vụ, mất 19 ms; kết nối thứ 65 nhận `501 SERVER_FULL`; cả 64 vẫn hoạt động sau đó |
| 2 | **Tải duy trì 20 giây:** 60 agent gửi heartbeat 10 lần/giây (nhanh gấp **50 lần** thực tế) và tự trả lời job; 3 admin gửi liên tục `LIST_AGENTS` (60 máy) và `PS` (1 job, 20 dòng output), không nghỉ | 324.314 lệnh admin = **16.106 lệnh/giây**; server nhận **~170.000 dòng/giây** từ agent. Độ trễ `LIST_AGENTS`: p50 0,15 ms, p99 0,28 ms, max 16 ms. Độ trễ `PS` (khứ hồi admin → server → agent → server → admin): p50 0,20 ms, p99 0,34 ms, max 9 ms. CPU server ~90% của 1 nhân. RAM 1,9 MB, không tăng |
| 3 | **Heartbeat dồn dập:** 1 agent gửi liên tục 100.000 dòng (3,2 MB) | Xử lý hết, không mất dòng nào, khoảng **2,7 triệu dòng/giây** |
| 4 | **Kết nối ngắn:** 20 luồng × 100 lần: kết nối → LOGIN → LIST → QUIT → đóng | 2.000 phiên, **~7.600 phiên/giây**, không lỗi; p99 6,5 ms/phiên |
| 5 | **Client chậm:** 1 client gửi từng byte, 0,05 giây/byte | Các admin khác vẫn nhận phản hồi trong p99 0,12 ms; dòng ghép từ từng byte vẫn được xử lý đúng |

RAM của server suốt load test: 1,5 MB lúc đầu, 1,9 MB lúc cuối. Bảng job và bảng máy là mảng cố
định, output job được `free` khi xong (đã kiểm tra thêm bằng `leaks`: 0 leak).

### Nhận xét

- **Mô hình `select()` 1 luồng đủ cho phòng lab:** tải thực tế của 1 phòng 60 máy chỉ là
  60 / 5 = **12 heartbeat/giây**, trong khi server xử lý được ~170.000 dòng/giây mà độ trễ vẫn
  dưới 1 ms.
- **Một client chậm không chặn được server** (kịch bản 5): mỗi kết nối có buffer riêng, server
  chỉ `recv` khi `select()` báo có dữ liệu.
- **Giới hạn hiện tại là `MAX_CLIENTS` = 64 kết nối** (`server/client.h`): agent và admin dùng
  chung, nên 1 server phục vụ tối đa khoảng 60 máy và vài admin. Phòng lớn hơn thì tăng hằng số
  này. `select()` hỗ trợ tới `FD_SETSIZE` = 1024 fd, và phải tăng `ulimit -n` nếu cần.
- Client giả viết bằng Python nhiều luồng và dùng nhiều CPU hơn server (140% so với 90%), nên các
  con số trên là **cận dưới** khả năng thật của server.
- Đo trên `127.0.0.1` nên không có độ trễ mạng. Khi chạy qua Internet tới EC2, độ trễ sẽ cộng thêm
  thời gian khứ hồi (RTT), khoảng 30–60 ms từ Việt Nam tới Singapore. Nên chạy lại
  `python3 tests/load_test.py --quick` từ chính EC2 để so sánh.
