# WebUI 的 4 个静态页面在构建时编入固件（EMBED_FILES），部署只需烧写一个
# 应用镜像，与 PlatformIO 版本"页面内嵌在固件里"的行为一致。
idf_component_register(
    SRCS "net_portal.c" "web_server.c"
    INCLUDE_DIRS "include" "."
    REQUIRES app_core sensors actuators env_control timekeeper reporter ui
             esp_wifi esp_netif spi_flash app_update esp_app_format heap esp_hw_support esp_psram bootloader_support
             esp_http_client esp-tls espressif__cjson
    EMBED_FILES
        "web/index.html"
        "web/settings.html"
        "web/network.html"
        "web/system.html"
)
