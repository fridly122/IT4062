# Deploy server lên AWS EC2

Mô hình: **chỉ server chạy trên EC2**. Agent (máy lab, laptop) và admin chủ động kết nối
ra IP public của EC2 qua port `5500`. Vì vậy máy lab nằm sau NAT/router vẫn dùng được,
không cần mở port gì ở phía máy lab.

```
 máy lab (agent) ──┐
 laptop (agent) ───┼──TCP 5500──▶  EC2: bin/server (systemd)  ◀── laptop/4G (admin)
 EC2 (agent, tuỳ chọn) ┘                 Security Group: chỉ IP của nhóm + phòng lab
```

> **Bảo mật:** giao thức gửi dạng văn bản rõ (cả mật khẩu `LOGIN` và lệnh `EXEC`).
> Bảo vệ chính là **Security Group chỉ mở port 5500 cho IP tin cậy**. Không mở `0.0.0.0/0`.
> Agent ở máy lab chỉ bật `--allow-exec` khi thật sự cần demo.

---

## 1. Tạo EC2

AWS Console → **EC2** → **Launch instance**:

| Mục | Giá trị |
|-----|---------|
| Name | `it4062-monitor` |
| AMI | Ubuntu Server 24.04 LTS (x86_64) |
| Instance type | `t3.micro` (hoặc `t2.micro`): loại free tier tuỳ tài khoản/region |
| Key pair | Tạo mới, ví dụ `it4062-key` (tải file `.pem`, **không commit**) |
| Storage | 8 GB mặc định là đủ |
| Network | Để mặc định, bật **Auto-assign public IP** |

Region gần Việt Nam: `ap-southeast-1` (Singapore).

## 2. Security Group

Tạo Security Group `it4062-sg` với **Inbound rules**:

| Type | Port | Source | Ghi chú |
|------|------|--------|---------|
| SSH | 22 | IP của Nguyên `/32`, IP của Tùng `/32` | Chọn "My IP" cho nhanh |
| Custom TCP | 5500 | IP của Nguyên `/32`, IP của Tùng `/32` | agent + admin |
| Custom TCP | 5500 | IP public phòng lab `/32` | **chỉ thêm lúc demo**, xoá sau |

- Xem IP public của mình: `curl -4 ifconfig.me`.
- IP nhà mạng có thể đổi sau khi modem khởi động lại. Khi đó sửa lại rule.
- Outbound: để mặc định (cho phép tất cả) để `apt` và `git clone` chạy được.

## 3. SSH vào máy và cài đặt

```bash
chmod 400 it4062-key.pem
ssh -i it4062-key.pem ubuntu@<PUBLIC_DNS_HOAC_IP>
```

Trên EC2:

```bash
sudo apt update
sudo apt install -y build-essential git python3
git clone https://github.com/fridly122/IT4062.git
cd IT4062
make            # phải không có warning
make test       # unit test
make itest      # kiểm thử tích hợp + hệ thống (khoảng 1 phút)
make coverage   # đo coverage bằng gcc trên Linux (cần gcov: có sẵn trong build-essential)
make loadtest   # kiểm thử chịu tải ngay trên EC2
```

## 4. File tài khoản riêng cho EC2

**Không** dùng `accounts.txt` trong repo (mật khẩu `123456`). Tạo file ngoài repo:

```bash
nano ~/monitor-accounts.txt      # mỗi dòng: <username> <password>, vd: admin <mat-khau-manh>
chmod 600 ~/monitor-accounts.txt # chỉ user ubuntu đọc được
```

File này nằm ngoài thư mục repo nên `git pull` không bị xung đột và không bao giờ bị commit.

Tạo luôn **khoá agent** (agent nào không có đúng khoá sẽ bị server từ chối):

```bash
openssl rand -hex 16 > ~/monitor-agent.key
chmod 600 ~/monitor-agent.key
cat ~/monitor-agent.key          # chép nội dung này sang máy lab (file agent.key)
```

## 5. Chạy server bằng systemd

```bash
sudo cp deploy/monitor-server.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now monitor-server    # chạy ngay + tự chạy khi khởi động
systemctl status monitor-server               # phải thấy "active (running)"
journalctl -u monitor-server -f               # xem log trực tiếp (Ctrl+C để thoát)
tail -f ~/IT4062/server.log                   # hoặc xem file log
```

Tuỳ chọn: chạy 1 agent ngay trên EC2 để kiểm tra CPU/RAM thật đọc từ `/proc`:

```bash
sudo cp deploy/monitor-agent.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now monitor-agent
```

Cập nhật code mới:

```bash
cd ~/IT4062 && git pull && make && sudo systemctl restart monitor-server monitor-agent
```

## 6. Kết nối từ máy lab và laptop

```bash
# Agent ở máy lab (dùng IP hoặc tên DNS public của EC2, đều được).
# Trước tiên lưu khoá (bước 4) vào file agent.key trong thư mục IT4062 của máy lab.
./bin/agent <PUBLIC_DNS_HOAC_IP> 5500
./bin/agent --allow-exec <PUBLIC_DNS_HOAC_IP> 5500 lab1-pc01   # nếu muốn demo EXEC

# Admin ở laptop
./bin/admin <PUBLIC_DNS_HOAC_IP> 5500
```

## 7. Kiểm thử trên AWS

| # | Kiểm tra | Kết quả mong đợi |
|---|----------|------------------|
| 1 | `systemctl status monitor-server` | `active (running)` |
| 2 | Agent ở laptop + máy lab + EC2 cùng kết nối | Admin xem danh sách thấy đủ, `online` |
| 3 | Admin kết nối từ mạng khác (4G), IP đã thêm vào Security Group | Đăng nhập, xem danh sách được |
| 4 | Kết nối từ IP **không** có trong Security Group | `connect` bị treo rồi báo timeout |
| 5 | Agent `aws-ec2`: so sánh CPU/RAM trong danh sách với `top` trên EC2 | Gần khớp (lệch vài %) |
| 6 | Gửi thông báo, xem tiến trình, POWER (giả lập), EXEC tới máy lab | `130 RESULT ...` như khi chạy local |
| 7 | `sudo reboot` instance, chờ 1–2 phút | Server tự chạy lại; agent máy lab cần chạy lại (agent thoát khi mất kết nối) |
| 8 | `grep EXEC ~/IT4062/server.log` | Ghi đủ admin nào gửi lệnh gì tới máy nào |

## 8. Chi phí và dọn dẹp

- `t3.micro`/`t2.micro` thuộc free tier với tài khoản mới (kiểm tra lại trong
  **Billing → Free tier** của tài khoản nhóm). IPv4 public bị tính phí theo giờ.
- **Stop instance khi không dùng** (EC2 → Instance state → Stop). Lưu ý: stop rồi start lại thì
  IP public **đổi**. Muốn giữ IP cố định thì gắn Elastic IP (nhớ release khi xong project).
- Xong môn: **Terminate** instance, xoá Security Group, key pair, Elastic IP (nếu có).

## 9. Lỗi thường gặp

| Hiện tượng | Nguyên nhân / cách sửa |
|------------|------------------------|
| `connect: Operation timed out` | IP của bạn chưa có trong Security Group, hoặc IP nhà mạng đã đổi |
| `connect: Connection refused` | Server không chạy: `systemctl status monitor-server`, `journalctl -u monitor-server` |
| `Khong tim thay dia chi ...` | Gõ sai tên DNS; thử dùng IP public |
| Service không chạy, log báo không mở được file tài khoản | Sai đường dẫn `~/monitor-accounts.txt` hoặc sai `User=` trong file `.service` |
| Agent EC2 báo CPU/RAM luôn bằng 0 | Không đọc được `/proc` (trên EC2 Ubuntu thì phải đọc được) |
