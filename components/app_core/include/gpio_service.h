/**
 * @file gpio_service.h
 * @brief GPIO ISR 服务的唯一安装点（多个模块都要用中断时避免重复安装报错）。
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/** 幂等：只有第一次调用真正安装，重复调用直接返回。 */
void app_gpio_isr_service_install(void);

#ifdef __cplusplus
}
#endif
