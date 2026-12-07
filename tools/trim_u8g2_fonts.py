#!/usr/bin/env python3
"""从 U8g2 的 u8g2_fonts.c 中只抽取工程实际使用的字体，生成精简字体源文件。

U8g2 官方的 u8g2_fonts.c 有 39MB，直接放进 ESP-IDF 工程会让每次全量编译都很慢。
本工程只用到两种字体：

    u8g2_font_wqy12_t_gb2312  —— OLED 中文界面
    u8g2_font_5x7_tf          —— OLED 小号英文

脚本按声明中的字节数精确解码 C 字符串转义，再用八进制转义重新输出，保证与
原始字模逐字节一致；同时去掉 U8G2_USE_LARGE_FONTS 的条件编译（Arduino 版由
U8g2lib.h 打开，ESP-IDF 版直接编译进来）。

用法：
    python3 tools/trim_u8g2_fonts.py \
        --source .pio/libdeps/esp32s3/U8g2/src/clib/u8g2_fonts.c \
        --output components/u8g2/u8g2_fonts_selected.c
"""

from __future__ import annotations

import argparse
import pathlib
import re
import sys

FONTS = (
    "u8g2_font_wqy12_t_gb2312",   # 中文标签
    "u8g2_font_5x7_tf",           # 小号英文
    "u8g2_font_logisoso38_tn",    # 大号数字（硬朗风格主数值）
    "u8g2_font_logisoso32_tn",    # 大号数字（窄屏/四位数时降级）
)
DECLARATION = re.compile(
    r"const\s+uint8_t\s+(?P<name>\w+)\[(?P<size>\d+)\]\s*U8G2_FONT_SECTION\(\"(?P=name)\"\)\s*=\s*"
)


def decode_c_string(text: str, index: int) -> tuple[bytes, int]:
    """解析从 index 开始的 C 字符串初始化列表，返回字节和结束位置。"""
    output = bytearray()
    while index < len(text):
        char = text[index]
        if char == '"':
            index += 1
            while index < len(text):
                char = text[index]
                if char == '"':
                    index += 1
                    break
                if char == "\\":
                    index += 1
                    escape = text[index]
                    if escape in "01234567":
                        digits = ""
                        while len(digits) < 3 and index < len(text) and text[index] in "01234567":
                            digits += text[index]
                            index += 1
                        output.append(int(digits, 8) & 0xFF)
                        continue
                    mapping = {"n": 10, "r": 13, "t": 9, "\\": 92, '"': 34, "'": 39, "0": 0}
                    if escape in mapping:
                        output.append(mapping[escape])
                    else:
                        output.append(ord(escape))
                    index += 1
                    continue
                output.append(ord(char) & 0xFF)
                index += 1
            continue
        if char == ";":
            return bytes(output), index + 1
        index += 1
    raise ValueError("字体数组没有找到结束分号")


def escape_bytes(data: bytes) -> str:
    lines = []
    for start in range(0, len(data), 32):
        chunk = data[start:start + 32]
        text = []
        for value in chunk:
            if 0x20 <= value < 0x7F and value not in (0x22, 0x5C):
                text.append(chr(value))
            else:
                text.append("\\%03o" % value)
        line = "".join(text)
        # 避免出现 "<数字> <转义>" 这种三元组后紧跟数字造成的歧义：
        # 八进制转义固定三位，故直接拼接是安全的。
        lines.append('  "%s"' % line)
    return "\n".join(lines)


def extract(source_text: str, name: str) -> tuple[int, bytes]:
    for match in DECLARATION.finditer(source_text):
        if match.group("name") != name:
            continue
        data, _ = decode_c_string(source_text, match.end())
        declared = int(match.group("size"))
        if len(data) < declared:
            # 个别字体末尾的填充字节在源码里省略，用 0 补齐到声明长度。
            print(f"note: {name} 补 {declared - len(data)} 个填充字节", file=sys.stderr)
            data = data + b"\x00" * (declared - len(data))
        return declared, data[:declared]
    raise ValueError(f"未找到字体 {name}")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--source", required=True, type=pathlib.Path)
    parser.add_argument("--output", required=True, type=pathlib.Path)
    args = parser.parse_args()

    # 字体文件含有非 UTF-8 的注释字节，用 latin-1 逐字节读取最安全。
    source_text = args.source.read_text(encoding="latin-1")

    parts = [
        "/* 由 tools/trim_u8g2_fonts.py 生成，请勿手工修改。",
        " * 只包含 OLED 界面实际使用的字体，来源：U8g2 (github.com/olikraus/u8g2)。",
        " */",
        '#include "u8g2.h"',
        "",
    ]
    for name in FONTS:
        size, data = extract(source_text, name)
        # 不写死长度：字符串字面量会自带结尾 NUL，若声明为精确长度，新版 GCC 会以
        # -Werror=unterminated-string-initialization 报错。多出的 1 个 0 字节不会被
        # U8g2 解析（字形数量来自字体头部），与头文件里的 extern 声明完全一致。
        parts.append(f'const uint8_t {name}[] U8G2_FONT_SECTION("{name}") = ')
        parts.append(escape_bytes(data) + ";\n")

    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text("\n".join(parts), encoding="utf-8")
    print(f"wrote {args.output} ({args.output.stat().st_size} bytes)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
