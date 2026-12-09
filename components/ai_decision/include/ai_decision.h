#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 启动 AI 决策后台任务（读取 ai_mode 的开关/间隔）。 */
void ai_decision_begin(void);
/** 立即执行一次云端大模型决策并应用执行器。 */
bool ai_decision_run(char *reason, size_t reason_size, char *error, size_t error_size);
bool ai_decision_last_success(void);
void ai_decision_last_run_iso(char *out, size_t out_size);
void ai_decision_last_reason(char *out, size_t out_size);
void ai_decision_last_error(char *out, size_t out_size);

#ifdef __cplusplus
}
#endif
