/**
 * @file actuator_lock.h
 * @brief 执行器状态的互斥锁。
 *
 * 主循环和 HTTP 处理任务会同时访问执行器状态（Arduino 版只有单个 loop，
 * 移植到 ESP-IDF 后 esp_http_server 在独立任务里运行，因此需要加锁）。
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

void actuators_lock_init(void);
void actuators_lock(void);
void actuators_unlock(void);

#ifdef __cplusplus
}
#endif
