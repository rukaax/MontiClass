#!/usr/bin/env python3
"""Run the ESP32 network portal WebUI against a stateful local demo API.

The HTML is extracted from src/network_portal.cpp at startup, so this demo follows
the firmware UI without maintaining a second copy of the pages.  Only Python's
standard library is required.
"""

from __future__ import annotations

import argparse
import json
import math
import re
import socket
import threading
import time
from dataclasses import dataclass, field
from datetime import datetime, timedelta, timezone
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from typing import Any
from urllib.parse import parse_qs, urlparse


ROOT = Path(__file__).resolve().parents[1]
PORTAL_SOURCE = ROOT / "src" / "network_portal.cpp"
SHANGHAI = timezone(timedelta(hours=8), "Asia/Shanghai")
BOOT_MONOTONIC = time.monotonic()


def uptime_ms() -> int:
    return int((time.monotonic() - BOOT_MONOTONIC) * 1000)


def extract_pages() -> dict[str, str]:
    source = PORTAL_SOURCE.read_text(encoding="utf-8")
    matches = re.findall(
        r'const\s+char\s+(k\w+)\[\]\s+PROGMEM\s*=\s*R"HTML\((.*?)\)HTML";',
        source,
        re.DOTALL,
    )
    pages = dict(matches)
    required = {
        "kWebPage",
        "kThresholdPage",
        "kNetworkPage",
        "kHomeTimeWidgetV2",
        "kPageNav",
        "kSystemPage",
        "kActuatorPageV5",
        "kWebUiFixes",
    }
    missing = sorted(required - pages.keys())
    if missing:
        raise RuntimeError(f"无法从 {PORTAL_SOURCE} 提取页面: {', '.join(missing)}")
    return pages


PAGES = extract_pages()


def render_page(path: str) -> str | None:
    nav = PAGES["kPageNav"]
    if path == "/":
        additions = PAGES["kHomeTimeWidgetV2"] + nav + PAGES["kWebUiFixes"]
        return PAGES["kWebPage"].replace("</body>", additions + "</body>")
    if path == "/thresholds":
        return PAGES["kThresholdPage"].replace("<body>", "<body>" + nav, 1)
    if path == "/network":
        return PAGES["kNetworkPage"].replace("<body>", "<body>" + nav, 1)
    if path == "/actuators":
        return PAGES["kActuatorPageV5"].replace("<body>", "<body>" + nav, 1)
    if path == "/system":
        return PAGES["kSystemPage"]
    return None


@dataclass
class DemoState:
    lock: threading.RLock = field(default_factory=threading.RLock)
    connected: bool = True
    ssid: str = "Classroom-Demo"
    ip: str = "192.168.1.88"
    thresholds: dict[str, Any] = field(
        default_factory=lambda: {
            "outdoor": 35.0,
            "hold": 62.0,
            "aqi": 100.0,
            "temperature": 28.0,
            "humidity": 70.0,
            "fanTimeout": 180,
            "lightingTimeout": 120,
            "start": "07:00",
            "end": "22:30",
        }
    )
    actuator: dict[str, Any] = field(
        default_factory=lambda: {
            "ready": True,
            "angle": 90,
            "manual": False,
            "fanReady": True,
            "fanRunning": True,
            "fanManual": False,
            "fanDirection": 1,
            "fanSpeed": 42,
            "lightingReady": True,
            "lightingManual": False,
            "led1Brightness": 64,
            "led2Brightness": 48,
            "led3Brightness": 56,
            "buzzerEnabled": True,
        }
    )
    report: dict[str, Any] = field(
        default_factory=lambda: {
            "deviceId": "ESP32S3-DEMO-01",
            "baseUrl": "https://api.example.com/api",
            "tokenConfigured": True,
            "reportIntervalSec": 30,
            "heartbeatIntervalSec": 60,
            "lastHttpCode": 201,
        }
    )
    report_logs: list[dict[str, Any]] = field(default_factory=list)
    system_logs: list[dict[str, str]] = field(
        default_factory=lambda: [
            {"line": "[BOOT] Classroom ESP32 demo started"},
            {"line": "[WiFi] connected to Classroom-Demo, IP=192.168.1.88"},
            {"line": "[SENSOR] DHT/MQ135/light/presence ready"},
            {"line": "[HTTP] network portal listening on port 80 (simulated)"},
        ]
    )
    ntp_server: str = "ntp.aliyun.com"
    clock_offset: timedelta = field(default_factory=timedelta)
    last_data_upload_ms: int = 1200
    last_heartbeat_upload_ms: int = 1600
    scan_ready_at: float = 0.0

    def now(self) -> datetime:
        return datetime.now(SHANGHAI) + self.clock_offset

    def sensor_status(self) -> dict[str, Any]:
        t = time.monotonic() - BOOT_MONOTONIC
        light1 = round(61 + 8 * math.sin(t / 7))
        light2 = round(33 + 10 * math.sin(t / 11 + 0.8))
        temperature = round(25.4 + 1.2 * math.sin(t / 17), 1)
        humidity = round(58 + 5 * math.sin(t / 19 + 1.1))
        air_raw = round(1180 + 45 * math.sin(t / 13))
        return {
            "light": light1,
            "light2": light2,
            "air": round(72 + 10 * math.sin(t / 23)),
            "airRaw": air_raw,
            "airMv": round(air_raw * 3300 / 4095),
            "airBaseline": 1128,
            "airReady": True,
            "temperature": temperature,
            "humidity": humidity,
            "presence": int(t / 18) % 4 != 3,
            "provisioning": not self.connected,
            "connected": self.connected,
            "rtcNow": self.now().strftime("%Y-%m-%dT%H:%M:%S"),
            "rtcValid": True,
            "ntpServer": self.ntp_server,
            "apSsid": "Classroom-Setup-DEMO",
            "ip": self.ip if self.connected else "192.168.4.1",
        }


STATE = DemoState()


class DemoHandler(BaseHTTPRequestHandler):
    server_version = "ClassroomPortalDemo/1.0"

    def log_message(self, fmt: str, *args: Any) -> None:
        print(f"[{self.log_date_time_string()}] {self.address_string()} {fmt % args}")

    def send_bytes(self, body: bytes, content_type: str, status: int = 200) -> None:
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("Access-Control-Allow-Origin", "*")
        self.end_headers()
        self.wfile.write(body)

    def send_json(self, value: Any, status: int = 200) -> None:
        body = json.dumps(value, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
        self.send_bytes(body, "application/json; charset=utf-8", status)

    def send_html(self, html: str, status: int = 200) -> None:
        self.send_bytes(html.encode("utf-8"), "text/html; charset=utf-8", status)

    def redirect(self, location: str) -> None:
        self.send_response(HTTPStatus.SEE_OTHER)
        self.send_header("Location", location)
        self.send_header("Content-Length", "0")
        self.end_headers()

    def form(self) -> dict[str, str]:
        length = int(self.headers.get("Content-Length", "0") or 0)
        raw = self.rfile.read(length).decode("utf-8", errors="replace")
        values = parse_qs(raw, keep_blank_values=True)
        return {key: items[-1] for key, items in values.items()}

    def do_OPTIONS(self) -> None:
        self.send_response(204)
        self.send_header("Access-Control-Allow-Origin", "*")
        self.send_header("Access-Control-Allow-Methods", "GET, POST, OPTIONS")
        self.send_header("Access-Control-Allow-Headers", "Content-Type")
        self.end_headers()

    def do_GET(self) -> None:
        parsed = urlparse(self.path)
        path = parsed.path
        query = parse_qs(parsed.query)
        page = render_page(path)
        if page is not None:
            self.send_html(page)
            return
        if path in {"/generate_204", "/hotspot-detect.html"}:
            self.redirect("/")
            return
        if path == "/favicon.ico":
            self.send_bytes(b"", "image/x-icon", 204)
            return
        with STATE.lock:
            if path == "/api/status":
                self.send_json(STATE.sensor_status())
            elif path == "/api/thresholds":
                self.send_json(STATE.thresholds)
            elif path == "/api/lighting-config":
                status = STATE.sensor_status()
                now_minutes = STATE.now().hour * 60 + STATE.now().minute
                start_h, start_m = map(int, STATE.thresholds["start"].split(":"))
                end_h, end_m = map(int, STATE.thresholds["end"].split(":"))
                start, end = start_h * 60 + start_m, end_h * 60 + end_m
                active = start <= now_minutes < end if start <= end else now_minutes >= start or now_minutes < end
                self.send_json({
                    "light1": status["light"], "light2": status["light2"],
                    "threshold": STATE.thresholds["outdoor"], "hold": STATE.thresholds["hold"],
                    "start": STATE.thresholds["start"], "end": STATE.thresholds["end"],
                    "fanTimeout": STATE.thresholds["fanTimeout"],
                    "lightingTimeout": STATE.thresholds["lightingTimeout"],
                    "automatic": not STATE.actuator["lightingManual"], "rtcValid": True,
                    "scheduleActive": active, "outdoorDark": status["light2"] < STATE.thresholds["outdoor"],
                    "presenceRecent": status["presence"],
                })
            elif path == "/api/actuator":
                self.send_json(STATE.actuator)
            elif path == "/api/time":
                now = STATE.now()
                self.send_json({
                    "now": now.strftime("%Y-%m-%dT%H:%M:%S"),
                    "date": now.strftime("%Y-%m-%d"),
                    "time": now.strftime("%H:%M:%S"),
                    "valid": True, "ntpServer": STATE.ntp_server, "ntpPending": False,
                })
            elif path == "/api/networks":
                if query.get("start") == ["1"]:
                    STATE.scan_ready_at = time.monotonic() + 0.65
                scanning = time.monotonic() < STATE.scan_ready_at
                self.send_json({
                    "networks": [] if scanning else ["Classroom-Demo", "Campus-WiFi", "Teacher-Office", "ESP32-Lab"],
                    "scanning": scanning,
                })
            elif path == "/api/system-log":
                self.send_json(STATE.system_logs)
            elif path == "/api/system-info":
                wave = int(160000 * (1 + math.sin(time.monotonic() / 5)))
                self.send_json({
                    "chip": "ESP32-S3 (Python demo)", "cpuMHz": 240, "cpuId": "DEMO20261019",
                    "flashBytes": 16777216, "appBytes": 1179648, "appPartitionBytes": 2097152,
                    "heapBytes": 524288, "heapFree": 327680 - wave // 4,
                    "heapUsed": 196608 + wave // 4, "psramFound": True,
                    "psramBytes": 8388608, "psramFree": 7340032, "psramUsed": 1048576,
                    "temperature": 42.3, "oledI2c": ["0x3C"], "rtcI2c": ["0x51"],
                })
            elif path == "/api/reporting":
                configured = bool(STATE.report["baseUrl"])
                self.send_json({
                    **STATE.report, "configured": configured,
                    "secure": STATE.report["baseUrl"].startswith("https://"),
                    "tlsTimeReady": True, "wifiConnected": STATE.connected, "uptimeMs": uptime_ms(),
                    "hasDataUpload": bool(STATE.last_data_upload_ms),
                    "lastDataUploadMs": STATE.last_data_upload_ms,
                    "hasHeartbeatUpload": bool(STATE.last_heartbeat_upload_ms),
                    "lastHeartbeatUploadMs": STATE.last_heartbeat_upload_ms,
                    "apiConnectivity": "reachable" if configured and STATE.connected else "not_configured",
                })
            elif path == "/api/reporting/logs":
                self.send_json(STATE.report_logs)
            else:
                self.redirect("/")

    def do_POST(self) -> None:
        path = urlparse(self.path).path
        data = self.form()
        with STATE.lock:
            if path == "/api/thresholds":
                try:
                    STATE.thresholds.update({
                        "outdoor": float(data["outdoor"]), "hold": float(data["hold"]),
                        "aqi": float(data["aqi"]), "temperature": float(data["temperature"]),
                        "humidity": float(data["humidity"]), "fanTimeout": int(data["fan_timeout"]),
                        "lightingTimeout": int(data["lighting_timeout"]),
                        "start": data["start"], "end": data["end"],
                    })
                except (KeyError, ValueError):
                    self.send_json({"ok": False, "message": "阈值参数不完整"}, 400)
                    return
                self.send_json({"ok": True, "message": "全部阈值已保存（Demo）"})
            elif path == "/api/lighting-config":
                try:
                    STATE.thresholds.update({
                        "outdoor": float(data["threshold"]), "hold": float(data["hold"]),
                        "start": data["start"], "end": data["end"],
                        "fanTimeout": int(data["fan_timeout"]),
                        "lightingTimeout": int(data["lighting_timeout"]),
                    })
                except (KeyError, ValueError):
                    self.send_json({"ok": False, "message": "参数不完整"}, 400)
                    return
                self.send_json({"ok": True, "message": "自动控制设置已保存（Demo）"})
            elif path == "/api/actuator":
                message = []
                mode = data.get("mode")
                if mode:
                    if mode in {"auto", "servo_auto"}:
                        STATE.actuator["manual"] = False
                    if mode in {"auto", "fan_auto"}:
                        STATE.actuator["fanManual"] = False
                    if mode in {"auto", "lighting_auto"}:
                        STATE.actuator["lightingManual"] = False
                    self.send_json({"ok": True, "message": "已恢复自动控制"})
                    return
                if "servo_angle" in data or "angle" in data:
                    angle = max(0, min(180, int(data.get("servo_angle", data.get("angle", "0")))))
                    STATE.actuator.update(angle=angle, manual=True)
                    message.append(f"舵机已转到 {angle} 度")
                if "fan_direction" in data or "fan_speed" in data:
                    direction = int(data.get("fan_direction", STATE.actuator["fanDirection"]))
                    speed = max(0, min(100, int(data.get("fan_speed", STATE.actuator["fanSpeed"]))))
                    STATE.actuator.update(fanDirection=direction or STATE.actuator["fanDirection"], fanSpeed=speed, fanRunning=speed > 0, fanManual=True)
                    message.append("风扇已停止" if speed == 0 else f"风扇{'正转' if direction > 0 else '反转'} {speed}%")
                led_keys = ["led1_brightness", "led2_brightness", "led3_brightness"]
                if any(key in data for key in led_keys):
                    values = [max(0, min(100, int(data.get(key, STATE.actuator[f"led{i}Brightness"])))) for i, key in enumerate(led_keys, 1)]
                    for i, value in enumerate(values, 1):
                        STATE.actuator[f"led{i}Brightness"] = value
                    STATE.actuator["lightingManual"] = True
                    message.append("LED 亮度 " + "/".join(map(str, values)) + "%")
                if "buzzer_enabled" in data:
                    enabled = data["buzzer_enabled"] in {"1", "true"}
                    STATE.actuator["buzzerEnabled"] = enabled
                    message.append("蜂鸣器已启用" if enabled else "蜂鸣器已停用")
                if not message:
                    self.send_json({"ok": False, "message": "没有可执行的调试参数"}, 400)
                else:
                    self.send_json({"ok": True, "message": "；".join(message)})
            elif path == "/api/time":
                if data.get("ntp_server"):
                    STATE.ntp_server = data["ntp_server"]
                if data.get("date") and data.get("time"):
                    requested = datetime.fromisoformat(data["date"] + "T" + data["time"]).replace(tzinfo=SHANGHAI)
                    STATE.clock_offset = requested - datetime.now(SHANGHAI)
                    message = "手动校时完成（Demo）"
                elif data.get("sync") == "1":
                    STATE.clock_offset = timedelta()
                    message = "NTP 校时请求已完成（Demo）"
                else:
                    message = "NTP 配置已保存（Demo）"
                self.send_json({"ok": True, "message": message})
            elif path == "/api/wifi":
                ssid = data.get("ssid", "").strip()
                if not ssid:
                    self.send_html("<p>SSID 不能为空。<a href='/network'>返回</a></p>", 400)
                    return
                STATE.ssid, STATE.connected = ssid, True
                STATE.system_logs.append({"line": f"[WiFi] demo connected to {ssid}"})
                self.redirect("/network")
            elif path == "/api/wifi/reset":
                STATE.connected = False
                STATE.ssid = ""
                STATE.system_logs.append({"line": "[WiFi] saved credentials cleared; provisioning AP active"})
                self.redirect("/network")
            elif path == "/api/system-log/clear":
                STATE.system_logs.clear()
                self.send_json({"ok": True})
            elif path == "/api/reporting":
                base_url = data.get("base_url", "").rstrip("/")
                if not base_url.startswith(("http://", "https://")):
                    self.send_json({"ok": False, "error": "invalid reporting configuration"}, 400)
                    return
                STATE.report["baseUrl"] = base_url
                STATE.report["reportIntervalSec"] = int(data.get("report_interval", 30))
                STATE.report["heartbeatIntervalSec"] = int(data.get("heartbeat_interval", 60))
                if data.get("token"):
                    STATE.report["tokenConfigured"] = True
                STATE.report["lastHttpCode"] = 0
                self.send_json({"ok": True})
            elif path == "/api/reporting/send":
                now_ms = uptime_ms()
                STATE.last_data_upload_ms = now_ms
                STATE.report["lastHttpCode"] = 201
                STATE.report_logs.append({
                    "timeMs": now_ms, "kind": "data", "code": 201,
                    "requestBytes": 286, "response": '{"ok":true,"demo":true}',
                })
                self.send_json({"ok": True, "queued": True})
            elif path == "/api/reporting/logs/clear":
                STATE.report_logs.clear()
                self.send_json({"ok": True})
            else:
                self.redirect("/")


def local_addresses(port: int) -> list[str]:
    addresses = {"127.0.0.1"}
    try:
        host = socket.gethostname()
        addresses.update(info[4][0] for info in socket.getaddrinfo(host, None, socket.AF_INET))
    except OSError:
        pass
    return [f"http://{address}:{port}/" for address in sorted(addresses)]


def main() -> None:
    parser = argparse.ArgumentParser(description="Classroom ESP32 network portal demo server")
    parser.add_argument("--host", default="0.0.0.0", help="监听地址，默认 0.0.0.0")
    parser.add_argument("--port", type=int, default=8000, help="HTTP 端口，默认 8000")
    args = parser.parse_args()
    server = ThreadingHTTPServer((args.host, args.port), DemoHandler)
    print("Classroom ESP32 Network Portal Demo")
    print("页面直接读取 src/network_portal.cpp，Ctrl+C 停止。")
    for address in local_addresses(args.port):
        print(f"  {address}")
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\nDemo server stopped.")
    finally:
        server.server_close()


if __name__ == "__main__":
    main()
