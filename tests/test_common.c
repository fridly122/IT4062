/*
 * tests/test_common.c - Unit test cho common/: log.c, net.c, keyfile.c, codec.c và các trường hợp
 * lỗi của stream.c
 * (các trường hợp chính của stream.c nằm ở tests/test_stream.c)
 *
 * Chạy: make test
 */

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>

#include "codec.h"
#include "keyfile.h"
#include "log.h"
#include "net.h"
#include "protocol.h"
#include "stream.h"
#include "test_util.h"

/* ==================== log.c ==================== */

static void test_log(void)
{
    char path[] = "/tmp/it4062_log_XXXXXX";
    close(mkstemp(path));

    log_close();                                /* Chưa mở: không làm gì */
    write_log("truoc khi mo file %d", 1);       /* Chỉ in ra stdout */
    log_open(path);
    write_log("agent %s online, cpu=%d", "pc01", 42);
    write_log("dong thu %d", 2);
    log_close();
    write_log("sau khi dong file");             /* Không ghi vào file nữa */

    char buf[512] = "";
    FILE *f = fopen(path, "r");
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    buf[n] = '\0';
    fclose(f);
    unlink(path);

    /* Dòng dạng "[2026-12-21 10:00:00] agent pc01 online, cpu=42" */
    CHECK("log: dinh dang [YYYY-MM-DD HH:MM:SS] noi dung",
          buf[0] == '[' && buf[5] == '-' && buf[8] == '-' && buf[11] == ' ' && buf[14] == ':' &&
          buf[20] == ']' && strncmp(buf + 21, " agent pc01 online, cpu=42\n", 27) == 0);
    int nl = 0;
    for (char *p = buf; *p; p++)
        nl += *p == '\n';
    CHECK("log: dung 2 dong, khong ghi khi chua mo / da dong",
          nl == 2 && strstr(buf, "dong thu 2\n") != NULL &&
          strstr(buf, "truoc khi") == NULL && strstr(buf, "sau khi") == NULL);

    log_open("/khong/ton/tai/thu/muc/server.log");  /* Mở lỗi: chỉ báo, không crash */
    write_log("van ghi ra stdout");
    CHECK("log: mo file loi -> khong crash, van ghi stdout", 1);
    log_close();
}

/* ==================== net.c ==================== */

/* Mở socket lắng nghe trên 127.0.0.1, port do hệ điều hành chọn */
static int listen_any(int *port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof(addr);
    bind(fd, (struct sockaddr *)&addr, sizeof(addr));
    listen(fd, 4);
    getsockname(fd, (struct sockaddr *)&addr, &len);
    *port = ntohs(addr.sin_port);
    return fd;
}

static void test_net(void)
{
    int port;
    int lfd = listen_any(&port);

    int fd = tcp_connect("127.0.0.1", port);
    CHECK("tcp_connect bang IP", fd >= 0);
    CHECK("socket co FD_CLOEXEC (lenh con cua agent khong giu ket noi)",
          fd >= 0 && (fcntl(fd, F_GETFD) & FD_CLOEXEC));
    if (fd >= 0) {
        int afd = accept(lfd, NULL, NULL);
        send_line(fd, "HELLO");
        Conn c;
        conn_init(&c, afd);
        char line[MAX_LINE];
        CHECK("tcp_connect: gui/nhan duoc qua ket noi", recv_line(&c, line, sizeof(line)) == 5 &&
              strcmp(line, "HELLO") == 0);
        close(afd);
        close(fd);
    }

    fd = tcp_connect("localhost", port);
    CHECK("tcp_connect bang ten mien (localhost, qua getaddrinfo)", fd >= 0);
    if (fd >= 0)
        close(fd);
    close(lfd);

    CHECK("tcp_connect: port khong co ai lang nghe -> -1", tcp_connect("127.0.0.1", port) == -1);
    CHECK("tcp_connect: ten mien khong ton tai -> -1", tcp_connect("khong-ton-tai.invalid", 5500) == -1);
}

/* ==================== stream.c: trường hợp lỗi ==================== */

static void test_stream_errors(void)
{
    int sv[2];
    socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    Conn c;
    conn_init(&c, sv[1]);
    char line[MAX_LINE];

    char longline[MAX_LINE + 10];
    memset(longline, 'a', sizeof(longline));
    longline[MAX_LINE - 1] = '\0';          /* MAX_LINE - 1 ký tự + "\r\n" > MAX_LINE */
    CHECK("send_line: dong qua MAX_LINE -> -1, khong gui gi", send_line(sv[0], longline) == -1 &&
          read_avail(sv[1], line, sizeof(line), 0) == 0);
    longline[MAX_LINE - 2] = '\0';          /* Vừa đúng MAX_LINE */
    CHECK("send_line: dong vua dung MAX_LINE -> 0", send_line(sv[0], longline) == 0 &&
          recv_line(&c, line, sizeof(line)) == MAX_LINE - 2);

    /* Gửi đầy buffer (4096 byte) mà không có "\r\n" */
    char junk[CONN_BUF_SIZE];
    memset(junk, 'x', sizeof(junk));
    send_all(sv[0], junk, sizeof(junk));
    CHECK("recv_line: buffer day ma khong co \\r\\n -> STREAM_ERR",
          recv_line(&c, line, sizeof(line)) == STREAM_ERR);
    CHECK("conn_read: buffer da day -> -1 (khong recv them)", conn_read(&c) == -1);

    close(sv[0]);
    close(sv[1]);
    CHECK("send_all vao socket da dong -> -1", send_all(sv[0], "x", 1) == -1);
    conn_init(&c, sv[1]);
    CHECK("conn_read tren socket da dong -> -1", conn_read(&c) == -1);
}

/* ==================== keyfile.c ==================== */

/* Ghi nội dung vào file tạm, trả đường dẫn (buffer tĩnh) */
static const char *tmp_file(const char *content)
{
    static char path[64];
    snprintf(path, sizeof(path), "/tmp/it4062_key_XXXXXX");
    int fd = mkstemp(path);
    if (write(fd, content, strlen(content)) < 0)
        perror("write");
    close(fd);
    return path;
}

static void test_keyfile(void)
{
    CHECK("key_valid: 8 ky tu", key_valid("abcd1234"));
    CHECK("key_valid: 63 ky tu",
          key_valid("123456789012345678901234567890123456789012345678901234567890123"));
    CHECK("key_valid: 7 ky tu -> sai", !key_valid("abc1234"));
    CHECK("key_valid: 64 ky tu -> sai",
          !key_valid("1234567890123456789012345678901234567890123456789012345678901234"));
    CHECK("key_valid: co dau cach -> sai", !key_valid("abcd 1234"));
    CHECK("key_valid: ky tu dieu khien -> sai", !key_valid("abcd\t1234"));

    char key[MAX_AGENT_KEY];
    const char *p = tmp_file("s3cret-key-01\r\ndong thu 2 bo qua\n");
    CHECK("key_load: doc dong dau, bo CRLF", key_load(p, key, sizeof(key)) == KEY_OK &&
          strcmp(key, "s3cret-key-01") == 0);
    unlink(p);
    p = tmp_file("");
    CHECK("key_load: file rong -> KEY_INVALID", key_load(p, key, sizeof(key)) == KEY_INVALID);
    unlink(p);
    p = tmp_file("ngan\n");
    CHECK("key_load: khoa qua ngan -> KEY_INVALID", key_load(p, key, sizeof(key)) == KEY_INVALID);
    unlink(p);
    p = tmp_file("du-dai-nhung\n");
    CHECK("key_load: out qua nho -> KEY_INVALID", key_load(p, key, 8) == KEY_INVALID);
    unlink(p);
    CHECK("key_load: khong co file -> KEY_NO_FILE",
          key_load("/tmp/khong/ton/tai.key", key, sizeof(key)) == KEY_NO_FILE);

    CHECK("key_equal: giong nhau", key_equal("abcd1234", "abcd1234"));
    CHECK("key_equal: khac 1 ky tu", !key_equal("abcd1234", "abcd1235"));
    CHECK("key_equal: khac do dai", !key_equal("abcd1234", "abcd12345"));
    CHECK("key_equal: chuoi rong", key_equal("", "") && !key_equal("", "a"));
}

/* ==================== codec.c ==================== */

static void test_codec(void)
{
    /* Ví dụ chuẩn trong RFC 4648 */
    const char *plain[] = { "f", "fo", "foo", "foob", "fooba", "foobar" };
    const char *enc[]   = { "Zg==", "Zm8=", "Zm9v", "Zm9vYg==", "Zm9vYmE=", "Zm9vYmFy" };
    int ok = 1;
    for (int i = 0; i < 6; i++) {
        char out[16];
        unsigned char back[16];
        int n = b64_encode((const unsigned char *)plain[i], (int)strlen(plain[i]), out);
        int m = b64_decode(enc[i], back);
        ok = ok && n == (int)strlen(enc[i]) && strcmp(out, enc[i]) == 0 &&
             m == (int)strlen(plain[i]) && memcmp(back, plain[i], m) == 0 &&
             b64_decoded_len(enc[i]) == m;
    }
    CHECK("base64: 6 vi du RFC 4648 (ma hoa + giai ma, co '=' dem)", ok);

    unsigned char all[256], back[256];
    char text[B64_LEN(256) + 1];
    for (int i = 0; i < 256; i++)
        all[i] = (unsigned char)i;
    b64_encode(all, 256, text);
    CHECK("base64: du 256 gia tri byte (nhi phan) di ve nguyen ven",
          (int)strlen(text) == B64_LEN(256) && b64_decode(text, back) == 256 &&
          memcmp(all, back, 256) == 0 && strchr(text, ' ') == NULL);

    const char *bad[] = { "", "abc", "ab=c", "a=bc", "Zg=a", "Zm9v!A==", "Zm 9", "====" };
    ok = 1;
    for (int i = 0; i < 8; i++)
        ok = ok && b64_decoded_len(bad[i]) == -1 && b64_decode(bad[i], back) == -1;
    CHECK("base64: chuoi sai (rong, khong chia het 4, '=' sai cho, ky tu la) -> -1", ok);

    CHECK("crc32: \"123456789\" = cbf43926 (gia tri kiem tra chuan)",
          crc32_update(0, (const unsigned char *)"123456789", 9) == 0xCBF43926u);
    uint32_t c = crc32_update(0, (const unsigned char *)"12345", 5);
    CHECK("crc32: tinh tung phan = tinh 1 lan",
          crc32_update(c, (const unsigned char *)"6789", 4) == 0xCBF43926u &&
          crc32_update(0, NULL, 0) == 0);

    CHECK("valid_filename: ten hop le", valid_filename("bai-tap_01.zip") && valid_filename("a"));
    CHECK("valid_filename: '/', '..', bat dau '.', dau cach, rong, 64 ky tu -> sai",
          !valid_filename("../etc/passwd") && !valid_filename("a/b") && !valid_filename("..") &&
          !valid_filename(".bashrc") && !valid_filename("a b") && !valid_filename("") &&
          !valid_filename("1234567890123456789012345678901234567890123456789012345678901234") &&
          valid_filename("123456789012345678901234567890123456789012345678901234567890123"));
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    quiet_stdout();

    test_log();
    test_net();
    test_stream_errors();
    test_keyfile();
    test_codec();

    return test_summary("test_common");
}
