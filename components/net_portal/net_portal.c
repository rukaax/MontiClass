#include "net_portal.h"

#include <string.h>

#include "app_util.h"
#include "config_store.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_ip_addr.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "oled.h"
#include "portal_internal.h"
#include "system_log.h"

#define AP_SSID "RX-Classroom-demo"
#define CONNECTION_TIMEOUT_MS 15000U
// 配网提示页显示 1 分钟，之后 OLED 回到监测页，但热点和 WebUI 保留。
#define PROVISIONING_SCREEN_TIMEOUT_MS 60000U
#define AP_HEALTH_CHECK_INTERVAL_MS 5000U
#define NETWORK_SCAN_MAX_ATTEMPTS 3
// scan 在射频被 AP/STA 抢占时可能长期没有结果，必须自己兜底。
#define NETWORK_SCAN_TIMEOUT_MS 12000U
#define DNS_PORT 53

static esp_netif_t *s_sta_netif = NULL;
static esp_netif_t *s_ap_netif = NULL;
static SemaphoreHandle_t s_scan_mutex = NULL;

static char s_ap_ssid[33] = AP_SSID;
static char s_pending_ssid[33];
static char s_pending_password[65];
static uint32_t s_connection_started_ms = 0;
static bool s_provisioning = false;
static bool s_provisioning_screen_visible = false;
static bool s_connecting = false;
static bool s_pending_station_start = false;
static bool s_connection_succeeded = false;
static bool s_station_connected = false;
static uint32_t s_station_ip = 0;
static uint32_t s_provisioning_started_ms = 0;
static uint32_t s_last_ap_health_check_ms = 0;
static bool s_network_scan_running = false;
static volatile bool s_scan_done = false;
static uint8_t s_network_scan_attempt = 0;
static uint32_t s_last_network_scan_ms = 0;
static bool s_dns_running = false;
static char s_network_list_json[1400] = "{\"networks\":[],\"scanning\":false,\"error\":\"\"}";
static TaskHandle_t s_dns_task = NULL;

// ---------------------------------------------------------------------------
// Captive DNS：把任意域名的 A 查询都解析到配网热点地址
// ---------------------------------------------------------------------------

static void dns_task(void *argument) {
    (void)argument;
    uint8_t buffer[512];
    struct sockaddr_in server_address = {
        .sin_family = AF_INET,
        .sin_port = htons(DNS_PORT),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };
    const int socket_fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (socket_fd < 0) {
        slog_write("[WiFi] ERROR: cannot create DNS socket");
        s_dns_task = NULL;
        vTaskDelete(NULL);
        return;
    }
    struct timeval timeout = {.tv_sec = 0, .tv_usec = 500000};
    setsockopt(socket_fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    if (bind(socket_fd, (struct sockaddr *)&server_address, sizeof(server_address)) < 0) {
        slog_write("[WiFi] ERROR: cannot bind DNS socket on port 53");
        close(socket_fd);
        s_dns_task = NULL;
        vTaskDelete(NULL);
        return;
    }

    while (s_dns_running) {
        struct sockaddr_in client;
        socklen_t client_length = sizeof(client);
        const int received = recvfrom(socket_fd, buffer, sizeof(buffer), 0,
                                      (struct sockaddr *)&client, &client_length);
        if (received < 12) continue;

        // 只处理标准查询（QR=0），保留原问题段，追加一条指向热点 IP 的 A 记录。
        if ((buffer[2] & 0x80) != 0) continue;
        size_t question_length = 12;
        while (question_length < (size_t)received && buffer[question_length] != 0) {
            question_length += (size_t)buffer[question_length] + 1;
        }
        question_length += 5;  // 结尾 0 + QTYPE(2) + QCLASS(2)
        if (question_length + 16 > sizeof(buffer)) continue;

        uint32_t ap_ip = 0;
        esp_netif_ip_info_t ip_info;
        if (s_ap_netif != NULL && esp_netif_get_ip_info(s_ap_netif, &ip_info) == ESP_OK) {
            ap_ip = ip_info.ip.addr;
        }
        if (ap_ip == 0) ap_ip = htonl(0xC0A80401);  // 192.168.4.1

        buffer[2] = 0x81;  // 标准响应，递归可用
        buffer[3] = 0x80;
        buffer[6] = 0;
        buffer[7] = 1;  // ANCOUNT = 1
        buffer[8] = 0;
        buffer[9] = 0;
        buffer[10] = 0;
        buffer[11] = 0;

        uint8_t *answer = buffer + question_length;
        answer[0] = 0xC0;
        answer[1] = 0x0C;  // 指向问题段中的域名
        answer[2] = 0x00;
        answer[3] = 0x01;  // TYPE A
        answer[4] = 0x00;
        answer[5] = 0x01;  // CLASS IN
        answer[6] = 0x00;
        answer[7] = 0x00;
        answer[8] = 0x00;
        answer[9] = 0x3C;  // TTL 60s
        answer[10] = 0x00;
        answer[11] = 0x04;  // RDLENGTH
        memcpy(answer + 12, &ap_ip, 4);

        sendto(socket_fd, buffer, question_length + 16, 0, (struct sockaddr *)&client,
               client_length);
    }

    close(socket_fd);
    s_dns_task = NULL;
    vTaskDelete(NULL);
}

static void dns_start(void) {
    if (s_dns_running) return;
    s_dns_running = true;
    xTaskCreate(dns_task, "captive_dns", 3072, NULL, 3, &s_dns_task);
}

static void dns_stop(void) {
    s_dns_running = false;  // 任务在 500ms 超时后自行退出
}

// ---------------------------------------------------------------------------
// Wi-Fi 事件
// ---------------------------------------------------------------------------

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg;
    (void)data;
    if (base != WIFI_EVENT) return;
    if (id == WIFI_EVENT_STA_DISCONNECTED) {
        s_station_connected = false;
        s_station_ip = 0;
        // 与原固件一致：运行中断线不自动反复重连，恢复网络后重启设备即可。
    } else if (id == WIFI_EVENT_SCAN_DONE) {
        s_scan_done = true;
    }
}

static void ip_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg;
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *event = (const ip_event_got_ip_t *)data;
        s_station_ip = event->ip_info.ip.addr;
        s_station_connected = true;
        if (s_connecting) {
            s_connecting = false;
            s_connection_succeeded = true;
            slog_printf("[WiFi] connected: http://" IPSTR, IP2STR(&event->ip_info.ip));
        }
    }
}

// ---------------------------------------------------------------------------
// 配网 / 连接流程
// ---------------------------------------------------------------------------

static void start_provisioning(void) {
    // AP+STA 允许配网页在不掉热点的情况下扫描附近路由器。
    esp_wifi_set_mode(WIFI_MODE_APSTA);
    esp_wifi_disconnect();
    esp_wifi_scan_stop();

    wifi_config_t ap_config = {0};
    // SSID 字段固定 32 字节，用有界拷贝避免 snprintf 的截断告警。
    strncpy((char *)ap_config.ap.ssid, s_ap_ssid, sizeof(ap_config.ap.ssid) - 1);
    ap_config.ap.ssid_len = (uint8_t)strlen(s_ap_ssid);
    ap_config.ap.channel = 1;
    ap_config.ap.max_connection = 4;
    ap_config.ap.authmode = WIFI_AUTH_OPEN;  // 首次配网不设密码

    const esp_err_t config_result = esp_wifi_set_config(WIFI_IF_AP, &ap_config);
    const esp_err_t start_result = esp_wifi_start();
    if (config_result != ESP_OK || (start_result != ESP_OK && start_result != ESP_ERR_WIFI_STATE)) {
        slog_printf("[WiFi] ERROR: could not start provisioning AP (%s / %s)",
                    esp_err_to_name(config_result), esp_err_to_name(start_result));
        return;
    }

    dns_start();
    s_provisioning = true;
    s_provisioning_screen_visible = true;
    s_connecting = false;
    s_connection_succeeded = false;
    s_provisioning_started_ms = app_millis();
    s_last_ap_health_check_ms = s_provisioning_started_ms;
    s_network_scan_running = false;
    snprintf(s_network_list_json, sizeof(s_network_list_json),
             "{\"networks\":[],\"scanning\":false,\"error\":\"\"}");

    draw_provisioning_screen(s_ap_ssid, "http://192.168.4.1/");
    slog_printf("[WiFi] provisioning AP: %s (open), portal: http://192.168.4.1", s_ap_ssid);
}

static void start_station(const char *ssid, const char *password) {
    esp_wifi_set_mode(WIFI_MODE_STA);
    dns_stop();
    esp_wifi_disconnect();

    wifi_config_t station_config = {0};
    strncpy((char *)station_config.sta.ssid, ssid, sizeof(station_config.sta.ssid) - 1);
    strncpy((char *)station_config.sta.password, password,
            sizeof(station_config.sta.password) - 1);
    station_config.sta.threshold.authmode = WIFI_AUTH_OPEN;
    esp_wifi_set_config(WIFI_IF_STA, &station_config);
    const esp_err_t result = esp_wifi_start();
    if (result != ESP_OK && result != ESP_ERR_WIFI_STATE) {
        slog_printf("[WiFi] ERROR: esp_wifi_start failed: %s", esp_err_to_name(result));
    }
    esp_wifi_connect();

    snprintf(s_pending_ssid, sizeof(s_pending_ssid), "%s", ssid);
    snprintf(s_pending_password, sizeof(s_pending_password), "%s", password);
    s_connection_started_ms = app_millis();
    s_provisioning = false;
    s_provisioning_screen_visible = false;
    s_connecting = true;
    s_connection_succeeded = false;
    draw_network_connecting_screen(ssid);
    slog_printf("[WiFi] connecting to saved SSID: %s", ssid);
}

void portal_begin(void) {
    if (s_scan_mutex == NULL) s_scan_mutex = xSemaphoreCreateMutex();

    esp_netif_init();
    esp_event_loop_create_default();
    s_sta_netif = esp_netif_create_default_wifi_sta();
    s_ap_netif = esp_netif_create_default_wifi_ap();

    wifi_init_config_t init_config = WIFI_INIT_CONFIG_DEFAULT();
    esp_wifi_init(&init_config);
    // 凭据只由本模块的 NVS 命名空间管理，不让 Wi-Fi 驱动另存一份。
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL, NULL);
    esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, ip_event_handler, NULL, NULL);
    esp_wifi_set_mode(WIFI_MODE_STA);
    esp_wifi_start();

    // HTTP 服务在 Wi-Fi 模式建立后启动，避免 lwIP 邮箱未初始化时的断言。
    web_server_start();

    char ssid[33] = {0};
    char password[65] = {0};
    if (config_store_load_wifi(ssid, sizeof(ssid), password, sizeof(password))) {
        start_station(ssid, password);
    } else {
        start_provisioning();
    }
}

bool portal_apply_wifi_credentials(const char *ssid, const char *password) {
    if (ssid == NULL || password == NULL) return false;
    if (!config_store_save_wifi(ssid, password)) return false;
    // 先让本次 HTTP 响应返回，再切换无线模式，否则手机会在收到确认前断连。
    snprintf(s_pending_ssid, sizeof(s_pending_ssid), "%s", ssid);
    snprintf(s_pending_password, sizeof(s_pending_password), "%s", password);
    s_pending_station_start = true;
    return true;
}

void portal_clear_credentials_and_reprovision(void) {
    config_store_clear_wifi();
    s_pending_ssid[0] = '\0';
    s_pending_password[0] = '\0';
    s_pending_station_start = false;
    start_provisioning();
}

// ---------------------------------------------------------------------------
// 网络扫描
// ---------------------------------------------------------------------------

static bool start_network_scan_locked(void) {
    if (s_network_scan_running) return false;
    ++s_network_scan_attempt;
    s_scan_done = false;
    const wifi_scan_config_t scan_config = {
        .show_hidden = false,
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
    };
    // 异步扫描：同步扫全信道会阻塞 OLED、传感器和串口数秒。
    const esp_err_t result = esp_wifi_scan_start(&scan_config, false);
    if (result != ESP_OK) {
        slog_printf("[WiFi] scan start failed: attempt=%u/%u err=%s", s_network_scan_attempt,
                    NETWORK_SCAN_MAX_ATTEMPTS, esp_err_to_name(result));
        if (s_network_scan_attempt < NETWORK_SCAN_MAX_ATTEMPTS) {
            vTaskDelay(pdMS_TO_TICKS(200));
            return start_network_scan_locked();
        }
        snprintf(s_network_list_json, sizeof(s_network_list_json),
                 "{\"networks\":[],\"scanning\":false,\"error\":\"scan_start_failed\"}");
        return false;
    }
    s_network_scan_running = true;
    s_last_network_scan_ms = app_millis();
    slog_printf("[WiFi] network scan started: attempt=%u/%u", s_network_scan_attempt,
                NETWORK_SCAN_MAX_ATTEMPTS);
    return true;
}

void portal_start_scan(void) {
    if (s_scan_mutex == NULL) return;
    xSemaphoreTake(s_scan_mutex, portMAX_DELAY);
    if (!s_network_scan_running) {
        snprintf(s_network_list_json, sizeof(s_network_list_json),
                 "{\"networks\":[],\"scanning\":true}");
        s_network_scan_attempt = 0;
        start_network_scan_locked();
    }
    xSemaphoreGive(s_scan_mutex);
}

void portal_scan_json(sbuf *out) {
    if (out == NULL) return;
    if (s_scan_mutex != NULL) xSemaphoreTake(s_scan_mutex, portMAX_DELAY);
    sbuf_append(out, s_network_list_json);
    if (s_scan_mutex != NULL) xSemaphoreGive(s_scan_mutex);
}

/** 收割扫描结果：去重后写入 JSON。 */
static void harvest_scan_result(void) {
    uint16_t count = 0;
    if (esp_wifi_scan_get_ap_num(&count) != ESP_OK) count = 0;
    if (count > 32) count = 32;
    wifi_ap_record_t records[32];
    uint16_t fetched = count;
    if (fetched > 0 && esp_wifi_scan_get_ap_records(&fetched, records) != ESP_OK) fetched = 0;

    sbuf json;
    sbuf_init(&json);
    sbuf_append(&json, "{\"networks\":[");
    int appended = 0;
    for (uint16_t i = 0; i < fetched; ++i) {
        const char *ssid = (const char *)records[i].ssid;
        if (ssid[0] == '\0') continue;
        bool duplicate = false;
        for (uint16_t j = 0; j < i; ++j) {
            if (strcmp((const char *)records[j].ssid, ssid) == 0) {
                duplicate = true;
                break;
            }
        }
        if (duplicate) continue;
        if (appended++ != 0) sbuf_append(&json, ",");
        sbuf_append_json_string(&json, ssid);
    }
    sbuf_append(&json, "],\"scanning\":false,\"error\":\"\"}");
    if (s_scan_mutex != NULL) xSemaphoreTake(s_scan_mutex, portMAX_DELAY);
    snprintf(s_network_list_json, sizeof(s_network_list_json), "%s", sbuf_str(&json));
    if (s_scan_mutex != NULL) xSemaphoreGive(s_scan_mutex);
    sbuf_free(&json);
    esp_wifi_clear_ap_list();
    slog_printf("[WiFi] scan completed: %u AP records, %d unique SSIDs", fetched, appended);
}

// ---------------------------------------------------------------------------
// 主循环
// ---------------------------------------------------------------------------

void portal_update(void) {
    if (s_provisioning) {
        // 一分钟后只释放 OLED 给监测页，不能关闭热点。
        if (s_provisioning_screen_visible &&
            app_millis() - s_provisioning_started_ms >= PROVISIONING_SCREEN_TIMEOUT_MS) {
            s_provisioning_screen_visible = false;
            slog_write("[WiFi] provisioning screen hidden after 60s; AP and portal remain active");
        }
        // AP 看门狗：热点被外部关闭（例如射频冲突）时自动重开。
        if (app_millis() - s_last_ap_health_check_ms >= AP_HEALTH_CHECK_INTERVAL_MS) {
            s_last_ap_health_check_ms = app_millis();
            wifi_mode_t mode = WIFI_MODE_NULL;
            esp_wifi_get_mode(&mode);
            wifi_config_t ap_config;
            bool matches = false;
            if ((mode == WIFI_MODE_AP || mode == WIFI_MODE_APSTA) &&
                esp_wifi_get_config(WIFI_IF_AP, &ap_config) == ESP_OK) {
                matches = strcmp((const char *)ap_config.ap.ssid, s_ap_ssid) == 0 &&
                          ap_config.ap.ssid_len == strlen(s_ap_ssid);
            }
            if (!matches) {
                slog_printf("[WiFi] AP watchdog restoring hotspot: mode=%d", (int)mode);
                start_provisioning();
            }
        }
    }

    // 扫描收割必须在配网判断之外：联网后也要能重新扫描换网。
    if (s_network_scan_running) {
        const bool timed_out = app_millis() - s_last_network_scan_ms >= NETWORK_SCAN_TIMEOUT_MS;
        if (s_scan_done) {
            s_network_scan_running = false;
            s_scan_done = false;
            harvest_scan_result();
        } else if (timed_out) {
            s_network_scan_running = false;
            esp_wifi_clear_ap_list();
            slog_printf("[WiFi] scan timed out: attempt=%u/%u", s_network_scan_attempt,
                        NETWORK_SCAN_MAX_ATTEMPTS);
            if (s_scan_mutex != NULL) xSemaphoreTake(s_scan_mutex, portMAX_DELAY);
            if (s_network_scan_attempt < NETWORK_SCAN_MAX_ATTEMPTS) {
                snprintf(s_network_list_json, sizeof(s_network_list_json),
                         "{\"networks\":[],\"scanning\":true}");
                start_network_scan_locked();
            } else {
                snprintf(s_network_list_json, sizeof(s_network_list_json),
                         "{\"networks\":[],\"scanning\":false,\"error\":\"scan_timeout\"}");
            }
            if (s_scan_mutex != NULL) xSemaphoreGive(s_scan_mutex);
        }
    }

    // 先让 POST 请求完成响应，再切换无线模式。
    if (s_pending_station_start) {
        s_pending_station_start = false;
        start_station(s_pending_ssid, s_pending_password);
    }

    if (s_connecting) {
        if (s_station_connected) {
            s_connecting = false;
            s_connection_succeeded = true;
        } else if (app_millis() - s_connection_started_ms >= CONNECTION_TIMEOUT_MS) {
            slog_write("[WiFi] connection timed out; reopening provisioning AP");
            start_provisioning();
        }
    }
}

bool portal_station_connected(void) {
    return !s_provisioning && !s_connecting && s_station_connected;
}

void portal_station_ip(char *output, size_t output_size) {
    if (output == NULL || output_size == 0) return;
    output[0] = '\0';
    if (!portal_station_connected()) return;
    esp_ip4_addr_t address = {.addr = s_station_ip};
    snprintf(output, output_size, IPSTR, IP2STR(&address));
}

uint32_t portal_station_ip_value(void) { return portal_station_connected() ? s_station_ip : 0; }

bool portal_is_provisioning(void) { return s_provisioning; }

const char *portal_ap_ssid(void) { return s_ap_ssid; }

bool portal_showing_network_screen(void) {
    return (s_provisioning && s_provisioning_screen_visible) || s_connecting;
}

bool portal_take_connection_succeeded(void) {
    const bool succeeded = s_connection_succeeded;
    s_connection_succeeded = false;
    return succeeded;
}
