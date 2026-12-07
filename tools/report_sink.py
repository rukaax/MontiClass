#!/usr/bin/env python3
"""本地接收端：模拟外部 API，接收设备 POST 到 <Base URL>/reports 的数据。

验收"数据上报"一节时用它代替真实服务器，只用 Python 标准库，无需联网。

用法：
    python3 tools/report_sink.py                    # 监听 0.0.0.0:8080，全部接受（返回 201）
    python3 tools/report_sink.py --port 9000
    python3 tools/report_sink.py --token secret     # 要求 Authorization: Bearer secret
    python3 tools/report_sink.py --status 500       # 故意返回错误，用于验证上报失败日志

设备侧把 "API Base URL" 配成 http://<本机局域网IP>:8080/api 即可，
固件会自动在末尾补上 /reports。
"""

from __future__ import annotations

import argparse
import json
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer


class SinkHandler(BaseHTTPRequestHandler):
    server_version = "MontiClassSink/1.0"
    expected_token: str | None = None
    response_status: int = 201

    def do_POST(self) -> None:  # noqa: N802 - 标准库要求的方法名
        if not self.path.rstrip("/").endswith("/reports"):
            self.send_response(404)
            self.send_header("Content-Type", "application/json")
            self.end_headers()
            self.wfile.write(b'{"error":"unknown path"}')
            return

        length = int(self.headers.get("Content-Length", "0"))
        raw = self.rfile.read(length) if length else b""
        authorization = self.headers.get("Authorization", "")

        if self.expected_token is not None:
            if authorization != f"Bearer {self.expected_token}":
                print(f"!! 鉴权失败: Authorization={authorization!r}", flush=True)
                self.send_response(401)
                self.end_headers()
                self.wfile.write(b'{"error":"unauthorized"}')
                return

        try:
            payload = json.loads(raw.decode("utf-8"))
            pretty = json.dumps(payload, ensure_ascii=False, indent=2, sort_keys=True)
        except json.JSONDecodeError:
            pretty = raw.decode("utf-8", "replace")

        print("=" * 72, flush=True)
        print(
            f"[{self.log_date_time_string()}] POST {self.path} bytes={length} "
            f"auth={'yes' if authorization else 'no'} -> {self.response_status}",
            flush=True,
        )
        print(pretty, flush=True)

        self.send_response(self.response_status)
        self.send_header("Content-Type", "application/json")
        self.end_headers()
        self.wfile.write(b'{"ok":true}' if self.response_status < 400 else b'{"error":"injected"}')

    def log_message(self, fmt: str, *args: object) -> None:
        # 静默标准访问日志，只保留上面结构化的请求体输出。
        return


def main() -> int:
    parser = argparse.ArgumentParser(description="MontiClass 上报接收端（测试用）")
    parser.add_argument("--host", default="0.0.0.0")
    parser.add_argument("--port", type=int, default=8080)
    parser.add_argument("--token", default=None, help="要求设备携带同一 Bearer Token")
    parser.add_argument("--status", type=int, default=201, help="返回的 HTTP 状态码")
    args = parser.parse_args()

    SinkHandler.expected_token = args.token
    SinkHandler.response_status = args.status

    server = ThreadingHTTPServer((args.host, args.port), SinkHandler)
    print(f"监听 http://{args.host}:{args.port}/api/reports  返回状态 {args.status}")
    if args.token:
        print(f"要求 Authorization: Bearer {args.token}")
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\n已退出")
    finally:
        server.server_close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
