# U8g2 官方图形库（github.com/olikraus/u8g2）的 ESP-IDF 组件封装。
# 只保留 SSD1306 128x64 驱动与实际用到的字体，字体数据由
# tools/trim_u8g2_fonts.py 从官方 u8g2_fonts.c 精确抽取。
file(GLOB U8G2_CORE_SOURCES "src/*.c")

idf_component_register(
    SRCS ${U8G2_CORE_SOURCES} "u8g2_fonts_selected.c"
    INCLUDE_DIRS "include"
)
