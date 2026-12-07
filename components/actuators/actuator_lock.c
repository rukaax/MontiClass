#include "actuator_lock.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static SemaphoreHandle_t s_mutex = NULL;

void actuators_lock_init(void) {
    if (s_mutex == NULL) {
        // 递归锁：公开接口会在内部加锁，而组合调用（例如 WebUI 一次设置
        // 三路 LED 后再读取亮度）可能在同一任务里重入。
        s_mutex = xSemaphoreCreateRecursiveMutex();
    }
}

void actuators_lock(void) {
    actuators_lock_init();
    xSemaphoreTakeRecursive(s_mutex, portMAX_DELAY);
}

void actuators_unlock(void) {
    if (s_mutex != NULL) xSemaphoreGiveRecursive(s_mutex);
}
