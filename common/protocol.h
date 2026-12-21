/*
 * common/protocol.h - Hằng số của giao thức ứng dụng (phiên bản 2)
 *
 * Dùng chung cho server, agent, admin.
 * Mô tả chi tiết: docs/protocol.md — hai file PHẢI luôn khớp nhau.
 */

/* Include guard: tránh lỗi định nghĩa lặp khi file bị #include nhiều lần */
#ifndef PROTOCOL_H
#define PROTOCOL_H

/* ==================== Giới hạn và cấu hình ==================== */

#define MAX_LINE            1024    /* Độ dài tối đa 1 dòng, tính cả "\r\n" */
#define MAX_HOSTNAME        64      /* Hostname tối đa 63 ký tự + '\0' */
#define MAX_USERNAME        32      /* Username tối đa 31 ký tự + '\0' */
#define MAX_PASSWORD        32      /* Password tối đa 31 ký tự + '\0' */
#define MIN_AGENT_KEY       8       /* Khoá agent (agent.key) tối thiểu 8 ký tự */
#define MAX_AGENT_KEY       64      /* Khoá agent tối đa 63 ký tự + '\0' */

#define DEFAULT_PORT        5500    /* Cổng mặc định của server */
#define HEARTBEAT_INTERVAL  5       /* Agent gửi HEARTBEAT mỗi 5 giây */
#define AGENT_TIMEOUT       15      /* Quá 15 giây không có heartbeat -> offline */

#define JOB_TIMEOUT         10      /* Server chờ kết quả 1 job tối đa 10 giây */
#define EXEC_TIMEOUT        5       /* Agent chạy lệnh EXEC/PS tối đa 5 giây */
#define KILL_WAIT_MS        2000    /* KILL: chờ tiến trình tự thoát sau SIGTERM, quá thì SIGKILL */

#define MAX_FILENAME        64      /* PUT: tên file tối đa 63 ký tự + '\0' */
#define MAX_FILE_SIZE       (10 * 1024 * 1024)  /* PUT: file tối đa 10 MB */
#define FILE_CHUNK          600     /* PUT: mỗi dòng DATA chở 600 byte = 800 ký tự Base64 */
#define MAX_JOB_LINES       200     /* Số dòng output tối đa của 1 job */

#define LINE_END            "\r\n"  /* Ký tự kết thúc mỗi dòng */

/* ==================== Lệnh client -> server ==================== */

/* Agent */
#define CMD_HELLO           "HELLO"         /* HELLO AGENT <hostname> <ip> [<khoá>] */
#define CMD_HEARTBEAT       "HEARTBEAT"     /* HEARTBEAT <hostname> cpu=<n> ram=<n> [mem=<u>/<t>] */
#define CMD_OUT             "OUT"           /* OUT <job_id> [<1 dòng output>] */
#define CMD_END             "END"           /* END <job_id> <mã> <TÊN_MÃ> */

/* Admin */
#define CMD_LOGIN           "LOGIN"         /* LOGIN <username> <password> */
#define CMD_LOGOUT          "LOGOUT"        /* LOGOUT */
#define CMD_LIST_AGENTS     "LIST_AGENTS"   /* LIST_AGENTS */
#define CMD_ALERTS          "ALERTS"        /* ALERTS - lịch sử cảnh báo vượt ngưỡng */
#define CMD_NOTIFY          "NOTIFY"        /* NOTIFY <hostname> <nội dung...> */
#define CMD_PS              "PS"            /* PS <hostname> */
#define CMD_POWER           "POWER"         /* POWER <hostname> shutdown|reboot */
#define CMD_EXEC            "EXEC"          /* EXEC <hostname> <câu lệnh...> */
#define CMD_KILL            "KILL"          /* KILL <hostname> <pid> */
#define CMD_PUT             "PUT"           /* PUT <hostname> <tên_file> <số_byte> */
#define CMD_DATA            "DATA"          /* DATA <base64> (sau 140 READY) */
#define CMD_EOF             "EOF"           /* EOF <crc32: 8 chữ số hex> (hết file) */

/* Cả hai */
#define CMD_QUIT            "QUIT"          /* QUIT */

/* ==================== Lệnh server -> agent ==================== */

#define CMD_JOB             "JOB"           /* JOB <job_id> <loại> [tham số...] */

/* Loại job (từ thứ 3 của dòng JOB) — trùng tên với lệnh admin tương ứng */
#define JOB_NOTIFY          CMD_NOTIFY      /* JOB <id> NOTIFY <nội dung...> */
#define JOB_PS              CMD_PS          /* JOB <id> PS */
#define JOB_POWER           CMD_POWER       /* JOB <id> POWER shutdown|reboot */
#define JOB_EXEC            CMD_EXEC        /* JOB <id> EXEC <câu lệnh...> */
#define JOB_KILL            CMD_KILL        /* JOB <id> KILL <pid> */
#define JOB_PUT             CMD_PUT         /* JOB <id> PUT <tên_file> <số_byte>,
                                               rồi server gửi DATA <id> <base64>... và EOF <id> <crc32> */

#define POWER_SHUTDOWN      "shutdown"
#define POWER_REBOOT        "reboot"

#define ROLE_AGENT          "AGENT"         /* Từ thứ hai của lệnh HELLO */

/* Trạng thái máy trong danh sách trả về của LIST_AGENTS */
#define STATUS_ONLINE       "online"
#define STATUS_OFFLINE      "offline"

/* ==================== Mã phản hồi ==================== */
/* Dạng 1 dòng:     "<MÃ_SỐ> <TÊN_MÃ> [dữ liệu]\r\n"
 * Dạng nhiều dòng: "<MÃ_SỐ> <TÊN_MÃ> <n>\r\n" rồi đúng n dòng dữ liệu (LIST, RESULT) */

/* 1xx - Thành công */
#define RES_OK                  100     /* OK */
#define RES_BYE                 101     /* BYE - trả lời QUIT */
#define RES_LOGIN_OK            110     /* LOGIN_OK <username> */
#define RES_LIST                120     /* LIST <n> + n dòng (máy, hoặc cảnh báo của ALERTS) */
#define RES_RESULT              130     /* RESULT <n> + n dòng output của job */
#define RES_READY               140     /* READY - PUT: server sẵn sàng nhận DATA */

/* 2xx - Lỗi cú pháp / lệnh không tồn tại */
#define RES_UNKNOWN_CMD         200     /* UNKNOWN_CMD */
#define RES_BAD_SYNTAX          201     /* BAD_SYNTAX */
#define RES_LINE_TOO_LONG       202     /* LINE_TOO_LONG */

/* 3xx - Lỗi xác thực / quyền / trạng thái */
#define RES_NOT_LOGGED_IN       300     /* NOT_LOGGED_IN */
#define RES_WRONG_PASS          301     /* WRONG_PASS */
#define RES_ALREADY_LOGGED_IN   302     /* ALREADY_LOGGED_IN */
#define RES_NOT_REGISTERED      303     /* NOT_REGISTERED */
#define RES_HOSTNAME_IN_USE     304     /* HOSTNAME_IN_USE */
#define RES_AGENT_NOT_FOUND     305     /* AGENT_NOT_FOUND */
#define RES_AGENT_OFFLINE       306     /* AGENT_OFFLINE */
#define RES_FORBIDDEN           307     /* FORBIDDEN - agent không cho phép lệnh này */
#define RES_BUSY                308     /* BUSY - admin đang chờ kết quả 1 job khác */
#define RES_NO_SUCH_PROCESS     309     /* NO_SUCH_PROCESS - KILL: không có tiến trình pid này */

/* 5xx - Lỗi server / agent */
#define RES_SERVER_ERR          500     /* SERVER_ERR */
#define RES_SERVER_FULL         501     /* SERVER_FULL */
#define RES_AGENT_TIMEOUT       502     /* AGENT_TIMEOUT - agent không trả kết quả kịp */

#endif /* PROTOCOL_H */
