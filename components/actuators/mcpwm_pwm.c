#include "mcpwm_pwm.h"

#include "esp_log.h"

static const char *kTag = "MCPWM";

esp_err_t mcpwm_pwm_init(mcpwm_pwm_t *pwm, int group_id, uint32_t resolution_hz,
                         uint32_t period_ticks) {
    if (pwm == NULL) return ESP_ERR_INVALID_ARG;
    pwm->group_id = group_id;
    pwm->resolution_hz = resolution_hz;
    pwm->period_ticks = period_ticks;
    pwm->ready = false;

    mcpwm_timer_config_t timer_config = {
        .group_id = group_id,
        .clk_src = MCPWM_TIMER_CLK_SRC_DEFAULT,
        .resolution_hz = resolution_hz,
        .count_mode = MCPWM_TIMER_COUNT_MODE_UP,
        .period_ticks = period_ticks,
    };
    esp_err_t result = mcpwm_new_timer(&timer_config, &pwm->timer);
    if (result != ESP_OK) {
        ESP_LOGE(kTag, "new timer failed (group %d): %s", group_id, esp_err_to_name(result));
        return result;
    }

    mcpwm_operator_config_t operator_config = {.group_id = group_id};
    result = mcpwm_new_operator(&operator_config, &pwm->oper);
    if (result != ESP_OK) {
        ESP_LOGE(kTag, "new operator failed (group %d): %s", group_id, esp_err_to_name(result));
        return result;
    }
    result = mcpwm_operator_connect_timer(pwm->oper, pwm->timer);
    if (result != ESP_OK) {
        ESP_LOGE(kTag, "connect timer failed: %s", esp_err_to_name(result));
        return result;
    }
    pwm->ready = true;
    return ESP_OK;
}

esp_err_t mcpwm_pwm_add_channel(mcpwm_pwm_t *pwm, int gpio, mcpwm_channel_t *channel) {
    if (pwm == NULL || channel == NULL || !pwm->ready) return ESP_ERR_INVALID_STATE;

    mcpwm_comparator_config_t comparator_config = {
        .flags.update_cmp_on_tez = true,
    };
    esp_err_t result = mcpwm_new_comparator(pwm->oper, &comparator_config, &channel->comparator);
    if (result != ESP_OK) {
        ESP_LOGE(kTag, "new comparator failed: %s", esp_err_to_name(result));
        return result;
    }

    mcpwm_generator_config_t generator_config = {.gen_gpio_num = gpio};
    result = mcpwm_new_generator(pwm->oper, &generator_config, &channel->generator);
    if (result != ESP_OK) {
        ESP_LOGE(kTag, "new generator for GPIO%d failed: %s", gpio, esp_err_to_name(result));
        return result;
    }

    // 定时器归零时拉高，计数到比较值时拉低，形成正占空比 PWM。
    result = mcpwm_generator_set_action_on_timer_event(
        channel->generator,
        MCPWM_GEN_TIMER_EVENT_ACTION(MCPWM_TIMER_DIRECTION_UP, MCPWM_TIMER_EVENT_EMPTY,
                                     MCPWM_GEN_ACTION_HIGH));
    if (result != ESP_OK) return result;
    result = mcpwm_generator_set_action_on_compare_event(
        channel->generator,
        MCPWM_GEN_COMPARE_EVENT_ACTION(MCPWM_TIMER_DIRECTION_UP, channel->comparator,
                                       MCPWM_GEN_ACTION_LOW));
    if (result != ESP_OK) return result;

    // 初始占空比为 0：强制低电平，避免上电瞬间输出高电平。
    mcpwm_generator_set_force_level(channel->generator, 0, true);
    mcpwm_comparator_set_compare_value(channel->comparator, 0);
    return ESP_OK;
}

esp_err_t mcpwm_pwm_set_ticks(const mcpwm_pwm_t *pwm, const mcpwm_channel_t *channel,
                             uint32_t ticks) {
    if (pwm == NULL || channel == NULL || !pwm->ready) return ESP_ERR_INVALID_STATE;
    if (ticks > pwm->period_ticks) ticks = pwm->period_ticks;
    if (ticks == 0) {
        // 0% 占空比用强制低电平表达，避免比较值 0 与定时器归零事件竞争。
        return mcpwm_generator_set_force_level(channel->generator, 0, true);
    }
    if (ticks >= pwm->period_ticks) {
        // 100%：比较值等于周期时定时器永远匹配不到，直接强制高电平更干净。
        return mcpwm_generator_set_force_level(channel->generator, 1, true);
    }
    esp_err_t result = mcpwm_generator_set_force_level(channel->generator, -1, true);
    if (result != ESP_OK) return result;
    return mcpwm_comparator_set_compare_value(channel->comparator, ticks);
}

void mcpwm_pwm_start(mcpwm_pwm_t *pwm) {
    if (pwm == NULL || !pwm->ready) return;
    mcpwm_timer_enable(pwm->timer);
    mcpwm_timer_start_stop(pwm->timer, MCPWM_TIMER_START_NO_STOP);
}
