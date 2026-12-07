# WebUI 的 5 个静态页面在构建时编入固件（EMBED_FILES），部署只需烧写一个
# 应用镜像，与 PlatformIO 版本"页面内嵌在固件里"的行为一致。
idf_component_register(
    SRCS "net_portal.c" "web_server.c"
    INCLUDE_DIRS "include" "."
    REQUIRES app_core sensors actuators env_control timekeeper reporter ui
             esp_wifi esp_netif spi_flash app_update esp_app_format heap esp_hw_support esp_psram bootloader_support
    EMBED_FILES
        "web/index.html"
        "web/thresholds.html"
        "web/network.html"
        "web/actuators.html"
        "web/system.html"
)
