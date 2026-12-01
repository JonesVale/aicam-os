#!/usr/bin/env python3
"""tools/http_sink.py —— D-01 推送出口的接收端（调试与回归用）

客户现场接的是他们自己的网关，这个脚本只干三件事：
   1) 收 --count 条 POST，把正文按行写进 --out（一行一条判定记录）；
   2) 收到就回 2xx（--status 可改成 4xx/5xx，用来验证"连上了≠送达了"）；
   3) 打印 READY <port> 并 flush，供脚本判断"真的起来了"而不是靠 sleep 猜。

它不收包、不校验摘要、不落业务库——把接收端当成"能收 HTTP 就行"的最小实现，
是为了让"我们发得对不对"这件事能被独立验证，而不是靠客户网关的日志。

用法：
    python3 tools/http_sink.py --port 18080 --count 2 --out /tmp/got.jsonl
    python3 tools/http_sink.py --port 18080 --count 1 --status 500 --out /tmp/got.jsonl
"""
import argparse
import http.server
import json
import socket
import sys
import threading


class Sink(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.0"
    count = 0
    target = 0
    status = 200
    out_path = None
    done = None

    def log_message(self, fmt, *args):   # 不打访问日志，输出只留 READY 与结果
        return

    def do_POST(self):
        n = int(self.headers.get("Content-Length") or 0)
        body = self.rfile.read(n) if n > 0 else b""
        with open(self.out_path, "a", encoding="utf-8") as fp:
            fp.write(json.dumps({"path": self.path,
                                 "ctype": self.headers.get("Content-Type"),
                                 "length": n,
                                 "body": body.decode("utf-8", "replace")},
                                ensure_ascii=False) + "\n")
        type(self).count += 1
        self.send_response(self.status)
        self.send_header("Content-Length", "0")
        self.end_headers()
        if type(self).count >= type(self).target:
            type(self).done.set()

    def do_GET(self):   # 现场排障常先拿浏览器点一下，回个 405 说明"通路在、只收 POST"
        self.send_response(405)
        self.send_header("Content-Length", "0")
        self.end_headers()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=18080)
    ap.add_argument("--count", type=int, default=1)
    ap.add_argument("--status", type=int, default=200)
    ap.add_argument("--out", required=True)
    ap.add_argument("--wait", type=float, default=20.0, help="最长等待秒数，超时退出码 2")
    a = ap.parse_args()

    Sink.target = a.count
    Sink.status = a.status
    Sink.out_path = a.out
    Sink.done = threading.Event()
    open(a.out, "w", encoding="utf-8").close()

    srv = http.server.HTTPServer(("127.0.0.1", a.port), Sink)
    real_port = srv.server_address[1]
    print("READY %d" % real_port, flush=True)

    t = threading.Thread(target=srv.serve_forever, daemon=True)
    t.start()
    got = Sink.done.wait(a.wait)
    srv.shutdown()
    srv.server_close()
    print("GOT %d" % Sink.count, flush=True)
    return 0 if got else 2


if __name__ == "__main__":
    sys.exit(main())
