#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** AI 决策模式状态：开关、间隔和一次性触发序号，持久化到 NVS。 */
void ai_mode_begin(void);
bool ai_mode_enabled(void);
uint32_t ai_mode_interval_seconds(void);
void ai_mode_set_enabled(bool enabled);
void ai_mode_set_interval(uint32_t seconds);
/** 请求 AI 任务尽快执行一次（不改变开关）。 */
void ai_mode_request_run(void);
uint32_t ai_mode_trigger_seq(void);

#ifdef __cplusplus
}
#endif
