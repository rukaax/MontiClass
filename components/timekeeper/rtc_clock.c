#include "rtc_clock.h"

#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "board_pins.h"
#include "config_store.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "esp_sntp.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "system_log.h"

#define RTC_I2C_PORT I2C_NUM_1  // OLED 使用 I2C_NUM_0，两条总线互不干扰
#define RTC_TIME_REGISTER 0x02  // VL_seconds
#define MINIMUM_VALID_EPOCH 1704067200  // 2024-01-01 UTC，早于此时间视为无效
#define SHANGHAI_OFFSET_SECONDS (8 * 3600)

static i2c_master_bus_handle_t s_bus = NULL;
static i2c_master_dev_handle_t s_device = NULL;
static SemaphoreHandle_t s_mutex = NULL;
static bool s_initialized = false;
static volatile bool s_ntp_sync_received = false;

// 采样缓存：I2C 只按 1s 节奏读一次，其余调用（调度判断、HTTP、OLED）全部读 RAM，
// 避免 I2C 不在线时每个主循环都卡在 probe 超时上。
static RtcDateTime s_cache;
static bool s_cache_valid = false;
static bool s_device_ok = false;
static uint32_t s_next_attempt_ms = 0;
static bool s_missing_logged = false;

static char s_ntp_server[132] = "pool.ntp.org";
static bool s_ntp_pending = false;
static bool s_ntp_started = false;
static bool s_ntp_done = false;  // 已成功同步过，不再自动重启
static uint32_t s_ntp_started_ms = 0;
static uint32_t s_ntp_retry_at_ms = 0;

static uint8_t to_bcd(uint8_t value) { return (uint8_t)((value / 10U) * 16U + value % 10U); }

static uint8_t from_bcd(uint8_t value) {
    return (uint8_t)((value >> 4U) * 10U + (value & 0x0F));
}

static bool is_leap(uint16_t year) {
    return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
}

static void on_sntp_sync(struct timeval *tv) {
    (void)tv;
    // 回调在 lwIP 任务中执行，只置标志，真正的 I2C 写入留给主循环。
    s_ntp_sync_received = true;
}

/** 本地（东八区）时间 -> UTC 时间戳。 */
static time_t make_local_epoch(const RtcDateTime *value) {
    int64_t days = 0;
    for (uint16_t year = 1970; year < value->year; ++year) days += is_leap(year) ? 366 : 365;
    static const uint8_t month_days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    for (uint8_t month = 1; month < value->month; ++month) {
        days += month_days[month - 1];
        if (month == 2 && is_leap(value->year)) ++days;
    }
    days += value->day - 1;
    const int64_t local_seconds = days * 86400LL + value->hour * 3600L + value->minute * 60L +
                                  value->second;
    return (time_t)(local_seconds - SHANGHAI_OFFSET_SECONDS);
}

/** UTC 时间戳 -> 本地（东八区）时间。 */
static RtcDateTime from_local(time_t epoch) {
    struct tm tm_value = {0};
    const time_t shanghai_epoch = epoch + SHANGHAI_OFFSET_SECONDS;
    gmtime_r(&shanghai_epoch, &tm_value);
    RtcDateTime value;
    value.year = (uint16_t)(tm_value.tm_year + 1900);
    value.month = (uint8_t)(tm_value.tm_mon + 1);
    value.day = (uint8_t)tm_value.tm_mday;
    value.hour = (uint8_t)tm_value.tm_hour;
    value.minute = (uint8_t)tm_value.tm_min;
    value.second = (uint8_t)tm_value.tm_sec;
    return value;
}

static bool valid_date(const RtcDateTime *value) {
    if (value->year < 2024 || value->year > 2099 || value->month < 1 || value->month > 12 ||
        value->hour > 23 || value->minute > 59 || value->second > 59) {
        return false;
    }
    static const uint8_t days[] = {0, 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const uint8_t max_day =
        value->month == 2 && is_leap(value->year) ? 29 : days[value->month];
    return value->day >= 1 && value->day <= max_day;
}

static bool probe_device(void) {
    if (s_bus == NULL || s_device == NULL) return false;
    return i2c_master_probe(s_bus, kRtcAddress, 50) == ESP_OK;
}

/** 读 7 个时间寄存器；失败返回 false（不动缓存）。 */
static bool read_registers(RtcDateTime *out) {
    if (s_device == NULL) return false;
    uint8_t raw[7] = {0};
    const uint8_t reg = RTC_TIME_REGISTER;
    if (i2c_master_transmit(s_device, &reg, 1, 50) != ESP_OK) return false;
    if (i2c_master_receive(s_device, raw, sizeof(raw), 50) != ESP_OK) return false;
    if ((raw[0] & 0x80) != 0) return false;  // VL=1：低电压后时钟数据不可信

    RtcDateTime result;
    result.second = from_bcd(raw[0] & 0x7F);
    result.minute = from_bcd(raw[1] & 0x7F);
    result.hour = from_bcd(raw[2] & 0x3F);
    result.day = from_bcd(raw[3] & 0x3F);
    result.month = from_bcd(raw[5] & 0x1F);
    result.year = (uint16_t)(2000 + from_bcd(raw[6]));
    if (!valid_date(&result)) return false;
    *out = result;
    return true;
}

static bool set_epoch(time_t epoch) {
    if (epoch < MINIMUM_VALID_EPOCH) return false;
    struct timeval tv = {.tv_sec = epoch, .tv_usec = 0};
    return settimeofday(&tv, NULL) == 0;
}

void rtc_clock_begin(void) {
    if (s_mutex == NULL) s_mutex = xSemaphoreCreateMutex();

    i2c_master_bus_config_t bus_config = {
        .i2c_port = RTC_I2C_PORT,
        .sda_io_num = kRtcSda,
        .scl_io_num = kRtcScl,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        // 与 Arduino 核心的 i2cInit 保持一致：它无条件打开 sda/scl 内部上拉
        // （GPIO_PULLUP_ENABLE）。PCF8563T 裸模块常无板上电阻，关掉后总线浮空，
        // 就会出现"Arduino 能读、ESP-IDF 读不到"的现象。有外部 4.7k 时并联无副作用。
        .flags.enable_internal_pullup = true,
    };
    if (i2c_new_master_bus(&bus_config, &s_bus) != ESP_OK) {
        slog_printf("[RTC] ERROR: cannot create I2C bus SDA=%d SCL=%d", kRtcSda,
                    kRtcScl);
        return;
    }
    i2c_device_config_t device_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = kRtcAddress,
        .scl_speed_hz = 50000,  // 内部上拉较弱时降低速率提高稳定性
    };
    if (i2c_master_bus_add_device(s_bus, &device_config, &s_device) != ESP_OK) {
        slog_printf("[RTC] ERROR: cannot add PCF8563T device 0x%02X", kRtcAddress);
        return;
    }

    s_initialized = true;
    sntp_set_time_sync_notification_cb(on_sntp_sync);
    config_store_load_ntp(s_ntp_server, sizeof(s_ntp_server));

    if (!probe_device()) {
        s_device_ok = false;
        s_missing_logged = true;
        s_next_attempt_ms = app_millis() + 10000;
        slog_printf("[RTC] no I2C ACK at 0x%02X on SDA=%d SCL=%d; 将回退到 NTP/系统时间，每 10s 重试",
                    kRtcAddress, kRtcSda, kRtcScl);
        return;
    }

    s_device_ok = true;
    RtcDateTime value;
    if (read_registers(&value)) {
        s_cache = value;
        s_cache_valid = true;
        s_next_attempt_ms = app_millis() + 1000;
        set_epoch(make_local_epoch(&value));
        slog_printf("[RTC] PCF8563T ready SDA=%d SCL=%d: %04u-%02u-%02u %02u:%02u:%02u", kRtcSda,
                    kRtcScl, value.year, value.month, value.day, value.hour, value.minute,
                    value.second);
    } else {
        s_device_ok = false;
        s_cache_valid = false;
        s_next_attempt_ms = app_millis() + 10000;
        slog_write("[RTC] PCF8563T ACK but date invalid (VL=1?); keep retrying, use NTP meanwhile");
    }
}

bool rtc_read(RtcDateTime *value) {
    if (value == NULL) return false;
    if (s_mutex != NULL) xSemaphoreTake(s_mutex, portMAX_DELAY);
    const bool valid = s_cache_valid;
    if (valid) *value = s_cache;
    if (s_mutex != NULL) xSemaphoreGive(s_mutex);
    return valid;
}

/** 主循环调用（内部限速 1s）：读一次 RTC 并刷新缓存，设备不在线时 10s 重试。 */
void rtc_tick(void) {
    if (!s_initialized) return;
    const uint32_t now = app_millis();
    if ((int32_t)(now - s_next_attempt_ms) < 0) return;

    if (!s_device_ok) {
        if (!probe_device()) {
            s_next_attempt_ms = now + 10000;
            s_cache_valid = false;
            if (!s_missing_logged) {
                s_missing_logged = true;
                slog_write("[RTC] PCF8563T still not responding; schedule uses NTP time, retry in 10s");
            }
            return;
        }
        s_device_ok = true;
        s_missing_logged = false;
        slog_printf("[RTC] PCF8563T came online on SDA=%d SCL=%d", kRtcSda, kRtcScl);
    }

    RtcDateTime value;
    if (read_registers(&value)) {
        if (s_mutex != NULL) xSemaphoreTake(s_mutex, portMAX_DELAY);
        s_cache = value;
        s_cache_valid = true;
        if (s_mutex != NULL) xSemaphoreGive(s_mutex);
        // 只在系统时间还不可用时用 RTC 播种，避免每秒回写导致系统时钟倒退。
        if (time(NULL) < MINIMUM_VALID_EPOCH) set_epoch(make_local_epoch(&value));
        s_next_attempt_ms = now + 1000;
    } else {
        s_device_ok = false;
        s_cache_valid = false;
        s_next_attempt_ms = now + 10000;
    }
}

bool rtc_set(const RtcDateTime *value) {
    if (value == NULL || !s_initialized || !valid_date(value)) return false;
    const uint8_t raw[] = {to_bcd(value->second), to_bcd(value->minute), to_bcd(value->hour),
                           to_bcd(value->day), 1, to_bcd(value->month),
                           to_bcd((uint8_t)(value->year - 2000))};
    uint8_t buffer[1 + sizeof(raw)];
    buffer[0] = RTC_TIME_REGISTER;
    memcpy(buffer + 1, raw, sizeof(raw));

    bool written = false;
    if (s_mutex != NULL) xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (probe_device()) {
        written = i2c_master_transmit(s_device, buffer, sizeof(buffer), 100) == ESP_OK;
    }
    s_device_ok = written;
    s_cache = *value;
    s_cache_valid = true;
    if (s_mutex != NULL) xSemaphoreGive(s_mutex);

    // 即使 RTC 芯片不在，也把时间写进系统时钟：NTP 校时、HTTPS 证书校验都依赖它。
    set_epoch(make_local_epoch(value));
    return written;
}

bool rtc_is_valid(void) {
    RtcDateTime value;
    if (rtc_read(&value) && make_local_epoch(&value) >= MINIMUM_VALID_EPOCH) return true;
    // RTC 芯片缺失时，NTP 写入后的系统时间同样可用。
    return time(NULL) >= MINIMUM_VALID_EPOCH;
}

void rtc_iso_string(char *output, size_t output_size) {
    if (output == NULL || output_size == 0) return;
    output[0] = '\0';
    RtcDateTime value;
    if (!rtc_read(&value)) {
        const time_t epoch = time(NULL);
        if (epoch < MINIMUM_VALID_EPOCH) return;
        value = from_local(epoch);
    }
    snprintf(output, output_size, "%04u-%02u-%02uT%02u:%02u:%02u+08:00", value.year, value.month,
             value.day, value.hour, value.minute, value.second);
}

bool rtc_minute_of_day(uint16_t *minute_of_day) {
    if (minute_of_day == NULL) return false;
    RtcDateTime value;
    if (!rtc_read(&value)) {
        const time_t epoch = time(NULL);
        if (epoch < MINIMUM_VALID_EPOCH) return false;
        value = from_local(epoch);
    }
    *minute_of_day = (uint16_t)(value.hour * 60U + value.minute);
    return true;
}

bool rtc_set_ntp_server(const char *server) {
    if (server == NULL) return false;
    char trimmed[132];
    snprintf(trimmed, sizeof(trimmed), "%s", server);
    // 去掉首尾空白
    char *start = trimmed;
    while (*start == ' ' || *start == '\t') ++start;
    size_t length = strlen(start);
    while (length > 0 && (start[length - 1] == ' ' || start[length - 1] == '\t')) {
        start[--length] = '\0';
    }
    if (length == 0 || length > 128) return false;
    for (size_t i = 0; i < length; ++i) {
        const char c = start[i];
        const bool allowed = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                             (c >= '0' && c <= '9') || c == '.' || c == '-' || c == ':';
        if (!allowed) return false;
    }
    if (!config_store_save_ntp(start)) return false;
    snprintf(s_ntp_server, sizeof(s_ntp_server), "%s", start);
    s_ntp_started = false;
    s_ntp_pending = false;
    s_ntp_done = false;
    s_ntp_retry_at_ms = 0;
    s_ntp_sync_received = false;
    return true;
}

const char *rtc_ntp_server(void) { return s_ntp_server; }

void rtc_request_ntp_sync(void) {
    s_ntp_done = false;
    s_ntp_started = false;
    s_ntp_pending = false;
    s_ntp_retry_at_ms = 0;
}

bool rtc_ntp_pending(void) { return s_ntp_pending; }

void rtc_update_ntp(bool network_connected) {
    if (!s_initialized || !network_connected) return;
    // 成功后保持静默；需要重新校时时用 rtc_request_ntp_sync() 复位。
    if (s_ntp_done) return;
    if (!s_ntp_started && s_ntp_retry_at_ms != 0 &&
        (int32_t)(app_millis() - s_ntp_retry_at_ms) < 0) {
        return;
    }

    if (!s_ntp_started) {
        s_ntp_sync_received = false;
        esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
        esp_sntp_setservername(0, s_ntp_server);
        esp_sntp_set_sync_status(SNTP_SYNC_STATUS_RESET);
        esp_sntp_init();
        s_ntp_started = true;
        s_ntp_pending = true;
        s_ntp_started_ms = app_millis();
        slog_printf("[RTC] NTP sync started: %s", s_ntp_server);
        return;
    }

    const time_t epoch = time(NULL);
    if (s_ntp_sync_received && epoch >= MINIMUM_VALID_EPOCH) {
        s_ntp_sync_received = false;
        s_ntp_done = true;
        const RtcDateTime value = from_local(epoch);
        if (rtc_set(&value)) {
            char iso[32];
            rtc_iso_string(iso, sizeof(iso));
            slog_printf("[RTC] NTP synchronized: %s", iso);
        } else {
            slog_write("[RTC] NTP response received, but PCF8563T write failed");
        }
        s_ntp_pending = false;
        return;
    }

    if (app_millis() - s_ntp_started_ms > 30000) {
        if (s_ntp_pending) slog_printf("[RTC] NTP sync timeout: %s", s_ntp_server);
        s_ntp_pending = false;
        s_ntp_started = false;
        s_ntp_retry_at_ms = app_millis() + 10000;
        esp_sntp_stop();
    }
}

void rtc_i2c_devices_json(sbuf *out) {
    if (out == NULL) return;
    sbuf_append(out, "[");
    bool first = true;
    if (s_bus != NULL) {
        for (uint8_t address = 0x08; address < 0x78; ++address) {
            if (i2c_master_probe(s_bus, address, 10) != ESP_OK) continue;
            if (!first) sbuf_append(out, ",");
            sbuf_appendf(out, "\"0x%02X (%s)\"", address,
                         address == kRtcAddress ? "PCF8563T RTC" : "未知模块");
            first = false;
        }
    }
    sbuf_append(out, "]");
}
