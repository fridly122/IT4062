# Makefile cho Hệ thống giám sát phòng máy (IT4062)
# Dùng được trên cả macOS và Linux.
#
#   make          -> build cả 4 chương trình (server, agent, admin, web)
#   make server   -> chỉ build server (tương tự cho agent, admin)
#   make test     -> build và chạy các unit test (tests/test_*.c)
#   make itest    -> kiểm thử tích hợp server + agent + admin + web (cần python3)
#   make coverage -> đo độ phủ code (unit test + tích hợp), yêu cầu >= 90%
#   make loadtest -> kiểm thử chịu tải server (cần python3)
#   make clean    -> xoá thư mục bin/

# ---- Trình biên dịch và cờ biên dịch ----
CC      = gcc
CFLAGS  = -Wall -Wextra -g -Icommon

# ---- Thư mục chứa file chạy ----
BIN_DIR = bin

# ---- Mã nguồn ----
# wildcard: tự tìm mọi file khớp mẫu. Thêm file .c mới vào common/
# là nó tự được link vào cả 3 chương trình, không cần sửa Makefile.
COMMON_SRC = $(wildcard common/*.c)
COMMON_HDR = $(wildcard common/*.h)

SERVER_SRC = $(wildcard server/*.c)
AGENT_SRC  = $(wildcard agent/*.c)
ADMIN_SRC  = $(wildcard admin/*.c)
WEB_SRC    = $(wildcard web/*.c)

# Header riêng của từng chương trình: sửa .h thì build lại
SERVER_HDR = $(wildcard server/*.h)
AGENT_HDR  = $(wildcard agent/*.h)
ADMIN_HDR  = $(wildcard admin/*.h)
WEB_HDR    = $(wildcard web/*.h)

# Code test nằm riêng trong tests/, chỉ dùng cho "make test",
# không bao giờ được link vào server/agent/admin.
#   test_stream: common/stream.c        test_common: log.c, net.c, lỗi của stream.c
#   test_server: handler, jobs, agents, accounts (không có main.c: test tự tạo clients[])
#   test_agent : agent/jobs.c, agent/sysinfo.c (test #include thẳng 2 file .c này)
#   test_web   : web/http.c (HTTP tối giản), web/upstream.c
UNIT_TESTS = test_stream test_common test_server test_agent test_web
SERVER_LIB = $(filter-out server/main.c, $(SERVER_SRC))
WEB_LIB    = $(filter-out web/main.c, $(WEB_SRC))
TEST_HDR   = tests/test_util.h

# ---- Target ----
# .PHONY: các target này là "tên lệnh", không phải tên file.
# Bắt buộc với server/agent/admin vì đã có thư mục trùng tên,
# nếu không make sẽ tưởng "server" đã tồn tại và không build nữa.
.PHONY: all server agent admin web test itest coverage loadtest clean

# Target đầu tiên là mặc định khi gõ "make"
all: server agent admin web

server: $(BIN_DIR)/server
agent:  $(BIN_DIR)/agent
admin:  $(BIN_DIR)/admin
web:    $(BIN_DIR)/web

# Quy tắc build từng binary:
#   - Phía trước dấu "|": nếu các file này thay đổi thì build lại.
#   - Sau dấu "|" (order-only): chỉ cần thư mục bin/ tồn tại trước.
#   - $@ là tên target (vd: bin/server).
$(BIN_DIR)/server: $(SERVER_SRC) $(SERVER_HDR) $(COMMON_SRC) $(COMMON_HDR) | $(BIN_DIR)
	$(CC) $(CFLAGS) -o $@ $(SERVER_SRC) $(COMMON_SRC)

$(BIN_DIR)/agent: $(AGENT_SRC) $(AGENT_HDR) $(COMMON_SRC) $(COMMON_HDR) | $(BIN_DIR)
	$(CC) $(CFLAGS) -o $@ $(AGENT_SRC) $(COMMON_SRC)

$(BIN_DIR)/admin: $(ADMIN_SRC) $(ADMIN_HDR) $(COMMON_SRC) $(COMMON_HDR) | $(BIN_DIR)
	$(CC) $(CFLAGS) -o $@ $(ADMIN_SRC) $(COMMON_SRC)

# Giao diện web (bin/web): dùng thread (pthread) nên thêm cờ -pthread.
# Trang web/index.html được đọc lúc chạy (không cần build lại khi sửa giao diện).
$(BIN_DIR)/web: $(WEB_SRC) $(WEB_HDR) $(COMMON_SRC) $(COMMON_HDR) | $(BIN_DIR)
	$(CC) $(CFLAGS) -pthread -o $@ $(WEB_SRC) $(COMMON_SRC)

# Build các chương trình test rồi chạy lần lượt.
# Nếu có test FAIL, chương trình trả mã khác 0 và make dừng, báo lỗi.
test: $(addprefix $(BIN_DIR)/, $(UNIT_TESTS))
	@for t in $(UNIT_TESTS); do ./$(BIN_DIR)/$$t || exit 1; done

$(BIN_DIR)/test_stream: tests/test_stream.c $(COMMON_SRC) $(COMMON_HDR) | $(BIN_DIR)
	$(CC) $(CFLAGS) -o $@ tests/test_stream.c $(COMMON_SRC)

$(BIN_DIR)/test_common: tests/test_common.c $(TEST_HDR) $(COMMON_SRC) $(COMMON_HDR) | $(BIN_DIR)
	$(CC) $(CFLAGS) -Itests -o $@ tests/test_common.c $(COMMON_SRC)

$(BIN_DIR)/test_server: tests/test_server.c $(TEST_HDR) $(SERVER_LIB) $(SERVER_HDR) $(COMMON_SRC) $(COMMON_HDR) | $(BIN_DIR)
	$(CC) $(CFLAGS) -Iserver -Itests -o $@ tests/test_server.c $(SERVER_LIB) $(COMMON_SRC)

$(BIN_DIR)/test_web: tests/test_web.c $(TEST_HDR) $(WEB_LIB) $(WEB_HDR) $(COMMON_SRC) $(COMMON_HDR) | $(BIN_DIR)
	$(CC) $(CFLAGS) -Iweb -Itests -o $@ tests/test_web.c $(WEB_LIB) $(COMMON_SRC)

$(BIN_DIR)/test_agent: tests/test_agent.c $(TEST_HDR) $(AGENT_SRC) $(AGENT_HDR) $(COMMON_SRC) $(COMMON_HDR) | $(BIN_DIR)
	$(CC) $(CFLAGS) -Iagent -Itests -o $@ tests/test_agent.c $(COMMON_SRC)

# Kiểm thử tích hợp (giao thức server + agent thật) và kiểm thử hệ thống (3 chương trình
# chính: tham số, lỗi kết nối, menu admin...). Mất khoảng 1 phút vì có test timeout.
itest: $(BIN_DIR)/server $(BIN_DIR)/agent $(BIN_DIR)/admin $(BIN_DIR)/web
	python3 tests/integration_test.py
	python3 tests/system_test.py
	python3 tests/web_test.py

# Đo coverage: build lại mọi thứ với --coverage vào build/coverage/ (không đụng bin/),
# chạy unit test + kiểm thử tích hợp, rồi in % dòng đã chạy của từng file.
coverage:
	python3 tests/coverage.py

# Kiểm thử chịu tải: bật server, mở nhiều agent/admin giả cùng lúc, đo độ trễ
loadtest: $(BIN_DIR)/server
	python3 tests/load_test.py

# Tạo thư mục bin/ nếu chưa có (-p: không báo lỗi nếu đã tồn tại)
$(BIN_DIR):
	mkdir -p $(BIN_DIR)

# Xoá toàn bộ file build
clean:
	rm -rf $(BIN_DIR) build
