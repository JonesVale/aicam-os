/* emit/push.c —— HTTP 投递与本地缓存（D-01）
 *
 * 只支持 `http://`：TLS 没有在手写 socket 里实现，遇到 https 直接拒绝并说明，
 * 而不是"连上 443 发明文"——那种失败在现场最难查。
 *
 * 连接与收发都设超时：客户内网的网关假死时，一条记录不能把整批卡住。
 * 不做重试：重试策略属于上层（批次/网关），这里只如实返回成功或失败，
 * 失败记录由调用方落到 spool。重复投递比漏投更难排查，所以宁可让上层决定。
 */
#include "emit/push.h"

#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

#define PUSH_RESP_CAP 256

aicam_status aicam_push_parse(const char *url, aicam_push_target *t)
{
    const char *p;
    const char *host_end;
    size_t      n;
    long        port;

    if (url == NULL || t == NULL) {
        return AICAM_ERR_ARG;
    }
    if (strncmp(url, "http://", 7u) != 0) {
        /* https 也走这一支：明确拒绝，不给"明文发到 443"留后门 */
        return AICAM_ERR_FORMAT;
    }
    p = url + 7;
    host_end = p;
    while (*host_end != '\0' && *host_end != ':' && *host_end != '/') {
        host_end++;
    }
    n = (size_t)(host_end - p);
    if (n == 0u || n >= AICAM_PUSH_HOST_CAP) {
        return AICAM_ERR_FORMAT;
    }
    (void)memcpy(t->host, p, n);
    t->host[n] = '\0';

    t->port = AICAM_PUSH_DEFAULT_PORT;
    if (*host_end == ':') {
        const char *num = host_end + 1;
        char       *end = NULL;

        port = strtol(num, &end, 10);
        if (end == num || port <= 0 || port > 65535) {
            return AICAM_ERR_FORMAT;
        }
        t->port = (int)port;
        host_end = end;
    }
    if (*host_end == '\0') {
        (void)snprintf(t->path, sizeof t->path, "/");
    } else if (*host_end == '/') {
        if (strlen(host_end) >= AICAM_PUSH_PATH_CAP) {
            return AICAM_ERR_FORMAT;
        }
        (void)snprintf(t->path, sizeof t->path, "%s", host_end);
    } else {
        return AICAM_ERR_FORMAT;
    }
    return AICAM_OK;
}

static int connect_with_timeout(const aicam_push_target *t, int timeout_ms)
{
    struct addrinfo  hints;
    struct addrinfo *res = NULL;
    struct addrinfo *it;
    struct timeval   tv;
    char             port[8];
    int              fd = -1;

    (void)snprintf(port, sizeof port, "%d", t->port);
    (void)memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(t->host, port, &hints, &res) != 0) {
        return -1;
    }
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    for (it = res; it != NULL; it = it->ai_next) {
        fd = socket(it->ai_family, it->ai_socktype, it->ai_protocol);
        if (fd < 0) {
            continue;
        }
        (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
        if (connect(fd, it->ai_addr, it->ai_addrlen) == 0) {
            break;
        }
        (void)close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    return fd;
}

aicam_status aicam_push_post(const aicam_push_target *t, const char *body, size_t len,
                             int timeout_ms)
{
    char  req[AICAM_PUSH_PATH_CAP + 512];
    char  resp[PUSH_RESP_CAP];
    int   fd;
    int   req_n;
    int   rc;
    long  status = 0;
    size_t off;
    size_t want;

    if (t == NULL || body == NULL) {
        return AICAM_ERR_ARG;
    }
    fd = connect_with_timeout(t, timeout_ms);
    if (fd < 0) {
        return AICAM_ERR_IO;
    }
    req_n = snprintf(req, sizeof req,
                     "POST %s HTTP/1.0\r\n"
                     "Host: %s:%d\r\n"
                     "Content-Type: application/json; charset=utf-8\r\n"
                     "Content-Length: %u\r\n"
                     "Connection: close\r\n"
                     "\r\n",
                     t->path, t->host, t->port, (unsigned)len);
    if (req_n <= 0 || (size_t)req_n >= sizeof req) {
        (void)close(fd);
        return AICAM_ERR_ARG;
    }
    off = 0;
    while (off < (size_t)req_n) {
        ssize_t w = send(fd, req + off, (size_t)req_n - off, 0);
        if (w <= 0) {
            (void)close(fd);
            return AICAM_ERR_IO;
        }
        off += (size_t)w;
    }
    off = 0;
    while (off < len) {
        ssize_t w = send(fd, body + off, len - off, 0);
        if (w <= 0) {
            (void)close(fd);
            return AICAM_ERR_IO;
        }
        off += (size_t)w;
    }
    /* 只读状态行：响应体我们不解释，也不要求对方回什么 */
    want = 0;
    while (want + 1u < sizeof resp) {
        ssize_t r = recv(fd, resp + want, sizeof resp - 1u - want, 0);
        if (r <= 0) {
            break;
        }
        want += (size_t)r;
        resp[want] = '\0';
        if (strstr(resp, "\r\n") != NULL) {
            break;
        }
    }
    (void)close(fd);
    rc = sscanf(resp, "HTTP/%*d.%*d %ld", &status);
    if (rc != 1) {
        return AICAM_ERR_IO;
    }
    if (status < 200 || status > 299) {
        return AICAM_ERR_IO;
    }
    return AICAM_OK;
}

aicam_status aicam_push_spool(const char *dir, const char *body, size_t len)
{
    char  path[AICAM_PUSH_PATH_CAP + 96];
    FILE *fp;

    if (dir == NULL || body == NULL) {
        return AICAM_ERR_ARG;
    }
    if (mkdir(dir, 0755) != 0 && errno != EEXIST) {
        return AICAM_ERR_IO;
    }
    if (snprintf(path, sizeof path, "%s/push-spool.jsonl", dir) >= (int)sizeof path) {
        return AICAM_ERR_ARG;
    }
    fp = fopen(path, "a");
    if (fp == NULL) {
        return AICAM_ERR_IO;
    }
    if (fwrite(body, 1u, len, fp) != len || fputc('\n', fp) == EOF) {
        (void)fclose(fp);
        return AICAM_ERR_IO;
    }
    if (fclose(fp) != 0) {
        return AICAM_ERR_IO;
    }
    return AICAM_OK;
}
