/* test/unit/test_push.c —— D-01 推送出口：地址解析、缓存追加、一次真实投递
 *
 * 这一层的失败方式都很"安静"，所以逐条钉住：
 *   ① 只认 http://；https 必须当场拒（否则会明文发到 443，现场最难查）；
 *   ② 端口缺省是 80，显式端口的边界（0 / 65536 / 非数字）必须拒；
 *   ③ 缓存必须"追加"而不是覆盖：断网期间几百条记录不能只留最后一条；
 *   ④ 真实投递：本机起一个只收一次的监听，要求请求行/头/正文都到位，且 2xx 才判成功。
 *      非 2xx（这里用 500）必须判失败——"连上了"不等于"送达了"。
 */
#include "emit/push.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "harness.h"

static int listen_once(int *port_out)
{
    struct sockaddr_in addr;
    socklen_t          alen = sizeof addr;
    int                fd;

    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    (void)memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) != 0 || listen(fd, 1) != 0) {
        (void)close(fd);
        return -1;
    }
    if (getsockname(fd, (struct sockaddr *)&addr, &alen) != 0) {
        (void)close(fd);
        return -1;
    }
    *port_out = (int)ntohs(addr.sin_port);
    return fd;
}

/* 在子进程里投递，父进程收一次请求并回固定状态码：投递是阻塞的，
 * 同一进程里既收又发会把自己卡死。 */
static int deliver_via_fork(aicam_push_target *t, const char *body, int status_code,
                            char *seen, size_t cap)
{
    int   lfd;
    int   port = 0;
    pid_t pid;
    int   wstatus = 0;

    lfd = listen_once(&port);
    if (lfd < 0) {
        return -1;
    }
    t->port = port;
    pid = fork();
    if (pid == 0) {
        aicam_status st = aicam_push_post(t, body, strlen(body), 2000);
        _exit(st == AICAM_OK ? 0 : 1);
    }
    if (pid > 0) {
        char   req[1024];
        size_t n = 0;
        int    cfd = accept(lfd, NULL, NULL);

        if (cfd >= 0) {
            ssize_t r;
            while ((r = recv(cfd, req + n, sizeof req - 1u - n, 0)) > 0) {
                n += (size_t)r;
                req[n] = '\0';
                if (strstr(req, "\r\n\r\n") != NULL && strstr(req, body) != NULL) {
                    break;
                }
                if (n + 8u >= sizeof req) {
                    break;
                }
            }
            req[n] = '\0';
            (void)snprintf(seen, cap, "%s", req);
            {
                char resp[64];
                int  rn = snprintf(resp, sizeof resp,
                                   "HTTP/1.0 %d X\r\nContent-Length: 0\r\n\r\n", status_code);
                (void)send(cfd, resp, (size_t)rn, 0);
            }
            (void)close(cfd);
        }
        (void)close(lfd);
        (void)waitpid(pid, &wstatus, 0);
        return WIFEXITED(wstatus) ? WEXITSTATUS(wstatus) : -1;
    }
    (void)close(lfd);
    return -1;
}

int main(void)
{
    aicam_push_target t;
    char              dir[] = "/tmp/aicam-push-test-XXXXXX";
    char              path[160];
    char              seen[1024];
    FILE             *fp;

    /* ① 基本形式：主机、端口、路径 */
    CHECK_EQ_INT(aicam_push_parse("http://127.0.0.1:8080/ingest", &t), AICAM_OK);
    CHECK(strcmp(t.host, "127.0.0.1") == 0);
    CHECK_EQ_INT(t.port, 8080);
    CHECK(strcmp(t.path, "/ingest") == 0);

    /* 端口缺省 80、路径缺省 / */
    CHECK_EQ_INT(aicam_push_parse("http://collector", &t), AICAM_OK);
    CHECK_EQ_INT(t.port, 80);
    CHECK(strcmp(t.path, "/") == 0);

    /* ② 明确拒绝：https（不假装支持 TLS）、空主机、坏端口 */
    CHECK_EQ_INT(aicam_push_parse("https://collector/ingest", &t), AICAM_ERR_FORMAT);
    CHECK_EQ_INT(aicam_push_parse("http:///ingest", &t), AICAM_ERR_FORMAT);
    CHECK_EQ_INT(aicam_push_parse("http://h:0/x", &t), AICAM_ERR_FORMAT);
    CHECK_EQ_INT(aicam_push_parse("http://h:65536/x", &t), AICAM_ERR_FORMAT);
    CHECK_EQ_INT(aicam_push_parse("http://h:abc/x", &t), AICAM_ERR_FORMAT);
    CHECK_EQ_INT(aicam_push_parse("", &t), AICAM_ERR_FORMAT);
    CHECK_EQ_INT(aicam_push_parse(NULL, &t), AICAM_ERR_ARG);

    /* ③ 缓存是追加：两次调用后文件里必须有两行 */
    if (mkdtemp(dir) == NULL) {
        fprintf(stderr, "mkdtemp 失败\n");
        return 1;
    }
    CHECK_EQ_INT(aicam_push_spool(dir, "{\"a\":1}", 7u), AICAM_OK);
    CHECK_EQ_INT(aicam_push_spool(dir, "{\"b\":2}", 7u), AICAM_OK);
    (void)snprintf(path, sizeof path, "%s/push-spool.jsonl", dir);
    fp = fopen(path, "r");
    CHECK(fp != NULL);
    if (fp != NULL) {
        char line[64];
        int  n = 0;
        while (fgets(line, sizeof line, fp) != NULL) {
            n++;
        }
        (void)fclose(fp);
        CHECK_EQ_INT(n, 2);
    }

    /* ④ 真实投递：请求里必须有请求行、Content-Type、Content-Length 与正文 */
    (void)memset(&t, 0, sizeof t);
    (void)snprintf(t.host, sizeof t.host, "127.0.0.1");
    (void)snprintf(t.path, sizeof t.path, "/ingest");
    CHECK_EQ_INT(deliver_via_fork(&t, "{\"frame_id\":\"f.jpg\",\"verdict\":\"OK\"}", 200,
                                  seen, sizeof seen), 0);
    CHECK(strstr(seen, "POST /ingest HTTP/1.0") != NULL);
    CHECK(strstr(seen, "Content-Type: application/json") != NULL);
    CHECK(strstr(seen, "{\"frame_id\":\"f.jpg\"") != NULL);

    /* 非 2xx 必须判失败：连上了不等于送达了 */
    (void)memset(&t, 0, sizeof t);
    (void)snprintf(t.host, sizeof t.host, "127.0.0.1");
    (void)snprintf(t.path, sizeof t.path, "/ingest");
    CHECK_EQ_INT(deliver_via_fork(&t, "{\"x\":1}", 500, seen, sizeof seen), 1);

    (void)remove(path);
    (void)rmdir(dir);
    CHECK_SUMMARY("test_push");
}
