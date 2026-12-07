#!/usr/bin/env bash
#
# 单独启动 OpenOCD（S3 内置 USB-JTAG），供外部 GDB / 调试工具连接。
#
# 用途：VS Code 调试会话会独占 OpenOCD 的 GDB 端口；如果想让别的终端里的 GDB
#       （或让 AI 助手通过 127.0.0.1:3333）连上来，就先停掉 IDE 调试，再单独跑本脚本。
#
# 用法：
#   tools/openocd_s3.sh            # 前台运行，Ctrl+C 结束
#   tools/openocd_s3.sh --daemon   # 后台运行，日志写 /tmp/openocd-s3.log
#
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
TOOLS_ROOT="${IDF_TOOLS_PATH:-$HOME/.espressif/tools}"

OPENOCD="$(ls -1 "$TOOLS_ROOT"/openocd-esp32/*/openocd-esp32/bin/openocd 2>/dev/null | sort -V | tail -1)"
SCRIPTS_DIR="$(dirname "$(dirname "$OPENOCD")")/share/openocd/scripts"

if [[ -z "${OPENOCD}" || ! -x "${OPENOCD}" ]]; then
    echo "错误：找不到 openocd，请确认 IDF 工具已安装（$TOOLS_ROOT/openocd-esp32）" >&2
    exit 1
fi

if (ss -ltn 2>/dev/null || netstat -ltn 2>/dev/null) | grep -qE ':3333\b'; then
    echo "错误：3333 已被占用——多半是 VS Code 调试会话还连着。"
    echo "      请先在 VS Code 里 Shift+F5 停止调试，再运行本脚本。" >&2
    exit 1
fi

CMD=(
    "${OPENOCD}"
    -f "board/esp32s3-builtin.cfg"
    -c "gdb_port 3333"
    -c "telnet_port 4444"
    -c "tcl_port 6666"
    -s "${SCRIPTS_DIR}"
)

echo "OpenOCD: ${OPENOCD}"
echo "配置:    board/esp32s3-builtin.cfg   GDB: 127.0.0.1:3333"

if [[ "${1:-}" == "--daemon" ]]; then
    nohup "${CMD[@]}" >/tmp/openocd-s3.log 2>&1 &
    echo $! >/tmp/openocd-s3.pid
    for _ in $(seq 1 30); do
        if (ss -ltn 2>/dev/null || netstat -ltn 2>/dev/null) | grep -qE ':3333\b'; then
            echo "已后台启动（pid $(cat /tmp/openocd-s3.pid)），日志 /tmp/openocd-s3.log"
            echo "停止：kill \$(cat /tmp/openocd-s3.pid)"
            exit 0
        fi
        sleep 0.2
    done
    echo "错误：30 次轮询内未监听 3333，查看 /tmp/openocd-s3.log" >&2
    exit 1
fi

exec "${CMD[@]}"
