#include "gpio_service.h"

#include "driver/gpio.h"

static bool s_installed = false;

void app_gpio_isr_service_install(void) {
    if (s_installed) return;
    s_installed = true;
    // 返回 ESP_ERR_INVALID_STATE 说明服务已存在（例如别的组件抢先安装），同样可用。
    gpio_install_isr_service(0);
}
