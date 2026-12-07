#include "buzzer.h"

#include "actuator_lock.h"
#include "app_util.h"
#include "board_pins.h"
#include "config_store.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "system_log.h"

#define BUZZER_ON_MS 50U
#define BUZZER_FREQUENCY_HZ 2400
#define BUZZER_SPEED_MODE LEDC_LOW_SPEED_MODE
#define BUZZER_CHANNEL LEDC_CHANNEL_0
#define BUZZER_TIMER LEDC_TIMER_0
#define BUZZER_DUTY_TONE 512   // 10 位分辨率下的 50% 占空比 => 方波，音调由频率决定
#define BUZZER_DUTY_SILENT 1023 // 100% 占空比 = 输出恒高 = 低电平触发模块静音
#define BUZZER_PAUSE_MS 90U

static bool s_on = false;
static bool s_enabled = true;
static uint8_t s_previous_alert_mask = 0;
static uint32_t s_beep_started_ms = 0;
static uint8_t s_queued_alarm_beeps = 0;
static bool s_alarm_pause = false;
static uint32_t s_alarm_next_ms = 0;

/**
 * 低电平触发模块：静音需要引脚恒高。
 *
 * 早期实现用 ledc_stop + 重新 ledc_channel_config 切换，会先由 GPIO 驱动配置引脚，
 * 导致 LEDC 报 "GPIO 9 is not usable, maybe conflict with others"。改用占空比切换：
 * 100%（1023/1023）= 恒高静音，50% = 方波发声，通道自始至终只配置一次。
 */
static void set_buzzer(bool on) {
    s_on = on;
    ledc_set_duty(BUZZER_SPEED_MODE, BUZZER_CHANNEL,
                  on ? BUZZER_DUTY_TONE : BUZZER_DUTY_SILENT);
    ledc_update_duty(BUZZER_SPEED_MODE, BUZZER_CHANNEL);
}

void buzzer_init(void) {

    ledc_timer_config_t timer = {0};
    timer.speed_mode = BUZZER_SPEED_MODE;
    timer.duty_resolution = LEDC_TIMER_10_BIT;
    timer.timer_num = BUZZER_TIMER;
    timer.freq_hz = BUZZER_FREQUENCY_HZ;
    timer.clk_cfg = LEDC_AUTO_CLK;
    const esp_err_t timer_result = ledc_timer_config(&timer);

    ledc_channel_config_t channel = {0};
    channel.gpio_num = kBuzzer;
    channel.speed_mode = BUZZER_SPEED_MODE;
    channel.channel = BUZZER_CHANNEL;
    channel.timer_sel = BUZZER_TIMER;
    // 一开始就给 100% 占空比（恒高），低电平触发模块因此不会在上电时误响。
    channel.duty = BUZZER_DUTY_SILENT;
    channel.hpoint = 0;
    const esp_err_t channel_result = ledc_channel_config(&channel);

    s_on = false;
    s_enabled = config_store_load_buzzer_enabled();
    if (timer_result != ESP_OK || channel_result != ESP_OK) {
        slog_printf("[BUZZER] ERROR: LEDC init failed timer=%d channel=%d", (int)timer_result,
                    (int)channel_result);
    }
    slog_printf("[BUZZER] initialized gpio=%d type=passive trigger=active-low frequency=%uHz "
                "beep=%ums enabled=%u",
                kBuzzer, (unsigned)BUZZER_FREQUENCY_HZ, (unsigned)BUZZER_ON_MS,
                s_enabled ? 1 : 0);
}

void buzzer_update(uint8_t active_alert_mask) {
    actuators_lock();
    const uint32_t now = app_millis();

    // 两声报警的排队播放：响 50ms、停 90ms，直到队列清空。
    if (s_enabled && s_queued_alarm_beeps != 0) {
        if (s_on && now - s_beep_started_ms >= BUZZER_ON_MS) {
            set_buzzer(false);
            s_alarm_pause = true;
            s_alarm_next_ms = now + BUZZER_PAUSE_MS;
        } else if (!s_on && s_alarm_pause && (int32_t)(now - s_alarm_next_ms) >= 0) {
            s_alarm_pause = false;
            if (--s_queued_alarm_beeps != 0) {
                s_beep_started_ms = now;
                set_buzzer(true);
            }
        }
    }

    // 找出“这次有、上次没有”的告警位，持续超限不会反复鸣叫。
    const uint8_t newly_active = active_alert_mask & (uint8_t)(~s_previous_alert_mask);
    s_previous_alert_mask = active_alert_mask;

    if (!s_enabled) {
        if (s_on) set_buzzer(false);
        actuators_unlock();
        return;
    }

    if (newly_active != 0) {
        s_beep_started_ms = now;
        set_buzzer(true);
        slog_printf("[BUZZER] threshold crossed: new=0x%02X active=0x%02X", newly_active,
                    active_alert_mask);
    }

    if (s_on && now - s_beep_started_ms >= BUZZER_ON_MS && s_queued_alarm_beeps == 0) {
        set_buzzer(false);
        slog_write("[BUZZER] one-shot beep completed");
    }
    actuators_unlock();
}

void buzzer_alarm_two_beep(void) {
    actuators_lock();
    if (!s_enabled) {
        actuators_unlock();
        return;
    }
    s_queued_alarm_beeps = 2;
    s_alarm_pause = false;
    s_beep_started_ms = app_millis();
    set_buzzer(true);
    actuators_unlock();
    slog_write("[BUZZER] I2C timeout alarm: two beeps");
}

bool buzzer_enabled(void) {
    actuators_lock();
    const bool value = s_enabled;
    actuators_unlock();
    return value;
}

bool buzzer_set_enabled(bool enabled) {
    actuators_lock();
    if (enabled == s_enabled) {
        actuators_unlock();
        return true;
    }
    if (!config_store_save_buzzer_enabled(enabled)) {
        actuators_unlock();
        slog_write("[BUZZER] ERROR: failed to save enabled state");
        return false;
    }
    s_enabled = enabled;
    if (!s_enabled) {
        s_queued_alarm_beeps = 0;
        s_alarm_pause = false;
        set_buzzer(false);
    }
    actuators_unlock();
    slog_printf("[BUZZER] enabled=%u saved to NVS", enabled ? 1 : 0);
    return true;
}
