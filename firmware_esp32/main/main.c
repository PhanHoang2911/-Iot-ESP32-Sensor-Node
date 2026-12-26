/**
 * @file main.c
 * @brief ESP-IDF Firmware for ESP32 Sensor Node (CE201 - Nhóm N06)
 *
 * Sinh viên phụ trách: Phan Xuân Hoàng (MSSV: 24520566)
 * Đề tài: Xây dựng mạng node thu thập dữ liệu môi trường trên nền tảng nhúng Linux i.MX6 (MYIR)
 *
 * Hỗ trợ dùng chung 1 source code cho cả 2 Node:
 *  - NODE_PROFILE = 1 -> esp32_01 (SHT30 + Sharp GP2Y1010AU0F / PMS5003, co2_ppm = null)
 *  - NODE_PROFILE = 2 -> esp32_02 (SHT30 + EZO-CO2, pm25_ug_m3 = null)
 *  - NODE_PROFILE = 3 -> esp32_01 (Test gộp SHT30 thật + mock PM2.5 & CO2 trên 1 ESP)
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <time.h>
#include <sys/time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/timers.h"
#include "freertos/event_groups.h"
#include "driver/i2c.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_rom_sys.h"
#include "esp_log.h"
#include "esp_err.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_sntp.h"
#include "esp_http_client.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "mqtt_client.h"
#include "cJSON.h"

static const char *TAG = "ESP32_NODE";

// ==========================================
// CẤU HÌNH CHẾ ĐỘ NODE & CẢM BIẾN
// ==========================================
// 1 = Node 1 ("esp32_01": SHT30 + PMS5003)
// 2 = Node 2 ("esp32_02": SHT30 + EZO-CO2)
// 3 = Test luồng trên 1 ESP ("esp32_01": SHT30 thật + mock PM2.5 & CO2)
#define NODE_PROFILE            1

// 1 = Giả lập cảm biến khi chưa lắp phần cứng (hoặc chưa nhận được dữ liệu thật)
// 0 = Cảm biến chưa lắp phần cứng sẽ gửi null đúng chuẩn báo cáo M0/M1
#define ENABLE_MOCK_SENSORS     0

// 1 = Đọc cảm biến bụi Sharp GP2Y1010AU0F thật qua ADC1 + LED pulse (GPIO 35 / GPIO 25)
// 0 = Không dùng Sharp
#define USE_REAL_SHARP          1

// 1 = Đọc PMS5003 thật qua UART2 (GPIO 16/17); 0 = chưa lắp PMS5003
#define USE_REAL_PMS5003        0

// 1 = Đọc Atlas Scientific EZO-CO2 thật qua UART2 (GPIO 16/17); 0 = chưa lắp EZO-CO2
#define USE_REAL_CO2            1

#if NODE_PROFILE == 1
    #define NODE_ID             "esp32_01"
    #define USE_PMS5003         1
    #define USE_CO2             0
#elif NODE_PROFILE == 2
    #define NODE_ID             "esp32_02"
    #define USE_PMS5003         0
    #define USE_CO2             1
#else
    #define NODE_ID             "esp32_01"
    #define USE_PMS5003         1
    #define USE_CO2             1
#endif

#if (USE_PMS5003 && USE_REAL_PMS5003) && (USE_CO2 && USE_REAL_CO2)
    #error "PMS5003 và EZO-CO2 dùng chung UART_NUM_2 (GPIO 16/17), không thể bật thật cả hai trên cùng 1 ESP!"
#endif

#if (USE_PMS5003 && USE_REAL_SHARP && USE_REAL_PMS5003)
    #error "Chỉ chọn 1 cảm biến bụi thật: USE_REAL_SHARP hoặc USE_REAL_PMS5003!"
#endif

// ==========================================
// CẤU HÌNH MQTT BROKER (EMQX) & WI-FI
// ==========================================
#define SCHEMA_VERSION          1
#define MQTT_BROKER_URI         "mqtt://broker.emqx.io:1883"
#define MQTT_TOPIC_TELEMETRY    "UIT_N06/IoT/Linux/ESP/Gateway"
#define MQTT_TOPIC_CONFIG       "UIT_N06/IoT/Linux/ESP/Config"
#define MQTT_QOS                1            // QoS 1 (PUBACK) đảm bảo tỉ lệ nhận >= 99% cho M4
#define DEFAULT_INTERVAL_MS     5000UL       // Chu kỳ gửi mặc định 5 giây/lần (đổi được qua NVS/MQTT)
#define MIN_INTERVAL_MS         1000UL
#define MAX_INTERVAL_MS         3600000UL

#define WIFI_SSID               "AE37"
#define WIFI_PASS               "29112006"

#define WIFI_CONNECTED_BIT      BIT0
#define MQTT_CONNECTED_BIT      BIT1
static EventGroupHandle_t s_net_event_group;
static TimerHandle_t s_wifi_reconnect_timer = NULL;
static int s_retry_count = 0;
static volatile bool s_manual_disconnect_simulation = false;
static bool s_sntp_started = false;
static bool s_mqtt_started = false;
static esp_mqtt_client_handle_t s_mqtt_client = NULL;

#define BOOT_BUTTON_GPIO        GPIO_NUM_0

// ==========================================
// CẤU HÌNH PHẦN CỨNG (GPIO)
// ==========================================
// I2C cho SHT3x
#define I2C_MASTER_SDA_IO       21
#define I2C_MASTER_SCL_IO       22
#define I2C_MASTER_NUM          I2C_NUM_0
#define I2C_MASTER_FREQ_HZ      100000
#define SHT31_SENSOR_ADDR       0x44

// UART2 cho PMS5003 hoặc EZO-CO2 (9600 baud)
#if (USE_PMS5003 && USE_REAL_PMS5003) || (USE_CO2 && USE_REAL_CO2)
    #define SENSOR_UART_NUM     UART_NUM_2
    #define SENSOR_RX_PIN       16           // Nối chân TX của cảm biến vào GPIO 16 (RX2)
    #define SENSOR_TX_PIN       17           // Nối chân RX của cảm biến vào GPIO 17 (TX2)
    #define SENSOR_BAUD_RATE    9600
    #define SENSOR_UART_BUF     1024
    #ifndef UART_SCLK_DEFAULT
        #define UART_SCLK_DEFAULT UART_SCLK_APB
    #endif
#endif

// ADC1 + GPIO cho cảm biến bụi Sharp GP2Y1010AU0F
#if USE_PMS5003 && USE_REAL_SHARP
    #define SHARP_LED_GPIO          GPIO_NUM_25  // Pin 3 (LED) của Sharp
    #define SHARP_ADC_UNIT          ADC_UNIT_1
    #define SHARP_ADC_CHANNEL       ADC_CHANNEL_7 // GPIO 35 (ADC1_CH7) <- cầu phân áp Vo
    #define SHARP_LED_ACTIVE_LEVEL  0            // Kích xung mức LOW (0) theo datasheet Sharp
    #define SHARP_DIV_R1_KOHM       10.0         // R1 từ Vo -> GPIO 35
    #define SHARP_DIV_R2_KOHM       10.0         // R2 từ GPIO 35 -> GND
    #define SHARP_VOC_VOLTS         0.45         // Điện áp nền hiệu chỉnh theo cảm biến thực tế (~0.51V-0.56V)
    #define SHARP_SAMPLE_COUNT      10
#endif

typedef struct {
    double pm25_ug_m3;
    bool pm25_valid;
    double co2_ppm;
    bool co2_valid;
} extra_sensors_t;

static uint32_t g_sequence_num = 1;
static volatile uint32_t g_telemetry_interval_ms = DEFAULT_INTERVAL_MS;

// ==========================================
// 0. LƯU TRỮ SEQUENCE & CẤU HÌNH CHU KỲ VÀO NVS
// ==========================================

static void load_config_from_nvs(void) {
    nvs_handle_t handle;
    esp_err_t err = nvs_open("telemetry", NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        uint32_t saved_seq = 0;
        if (nvs_get_u32(handle, "seq_num", &saved_seq) == ESP_OK) {
            g_sequence_num = saved_seq + 1;
        }
        uint32_t saved_iv = 0;
        if (nvs_get_u32(handle, "interval_ms", &saved_iv) == ESP_OK &&
            saved_iv >= MIN_INTERVAL_MS && saved_iv <= MAX_INTERVAL_MS) {
            g_telemetry_interval_ms = saved_iv;
        }
        nvs_close(handle);
    }
    ESP_LOGI(TAG, "[NVS] seq_num=%lu, interval_ms=%lu",
             (unsigned long)g_sequence_num, (unsigned long)g_telemetry_interval_ms);
}

static void save_sequence_to_nvs(uint32_t seq) {
    nvs_handle_t handle;
    if (nvs_open("telemetry", NVS_READWRITE, &handle) == ESP_OK) {
        nvs_set_u32(handle, "seq_num", seq);
        nvs_commit(handle);
        nvs_close(handle);
    }
}

static void save_interval_to_nvs(uint32_t interval_ms) {
    nvs_handle_t handle;
    if (nvs_open("telemetry", NVS_READWRITE, &handle) == ESP_OK) {
        nvs_set_u32(handle, "interval_ms", interval_ms);
        nvs_commit(handle);
        nvs_close(handle);
    }
}

// ==========================================
// 1. ĐỒNG BỘ THỜI GIAN THỰC SNTP + HTTP FALLBACK (ISO UTC ...Z)
// ==========================================

static time_t utc_to_epoch(int y, int m, int d, int hh, int mm, int ss) {
    y -= (m <= 2);
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const long days = era * 146097L + (long)doe - 719468L;
    return (time_t)days * 86400L + hh * 3600L + mm * 60L + ss;
}

static bool parse_http_date_header(const char *date_str, time_t *epoch_out) {
    static const char *months[] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
    };
    char dow[8] = {0}, mon_str[8] = {0};
    int day = 0, year = 0, hh = 0, mm = 0, ss = 0;

    if (sscanf(date_str, "%7[^,], %d %7s %d %d:%d:%d",
               dow, &day, mon_str, &year, &hh, &mm, &ss) != 7) {
        return false;
    }
    int month = 0;
    for (int i = 0; i < 12; i++) {
        if (strncasecmp(mon_str, months[i], 3) == 0) {
            month = i + 1;
            break;
        }
    }
    if (month == 0 || year < 2024) {
        return false;
    }
    *epoch_out = utc_to_epoch(year, month, day, hh, mm, ss);
    return true;
}

static esp_err_t http_time_event_handler(esp_http_client_event_t *evt) {
    if (evt->event_id == HTTP_EVENT_ON_HEADER && evt->header_key && evt->header_value) {
        if (strcasecmp(evt->header_key, "Date") == 0) {
            time_t epoch = 0;
            if (parse_http_date_header(evt->header_value, &epoch)) {
                struct timeval tv = { .tv_sec = epoch, .tv_usec = 0 };
                settimeofday(&tv, NULL);
                ESP_LOGI(TAG, "[TIME] Đồng bộ giờ UTC qua HTTP thành công: %s", evt->header_value);
            }
        }
    }
    return ESP_OK;
}

static void sync_time_via_http_fallback(void) {
    ESP_LOGW(TAG, "[TIME] SNTP chậm/bị chặn UDP 123 -> Thử đồng bộ giờ UTC qua HTTP...");
    esp_http_client_config_t config = {
        .url = "http://clients3.google.com/generate_204",
        .method = HTTP_METHOD_HEAD,
        .timeout_ms = 4000,
        .event_handler = http_time_event_handler,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client != NULL) {
        esp_err_t err = esp_http_client_perform(client);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "[TIME] HTTP fallback lỗi: %s", esp_err_to_name(err));
        }
        esp_http_client_cleanup(client);
    }
}

static void init_sntp_once(void) {
    if (s_sntp_started) {
        return;
    }
    s_sntp_started = true;
    ESP_LOGI(TAG, "[SNTP] Đang đồng bộ thời gian thực UTC...");
    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "time.google.com");
    esp_sntp_init();
}

static bool get_iso8601_utc_timestamp(char *buffer, size_t max_len, time_t *out_epoch) {
    time_t now = 0;
    time(&now);
    if (now < 1700000000) {
        return false;
    }
    if (out_epoch) {
        *out_epoch = now;
    }
    struct tm timeinfo;
    gmtime_r(&now, &timeinfo);
    strftime(buffer, max_len, "%Y-%m-%dT%H:%M:%SZ", &timeinfo);
    return true;
}

// ==========================================
// 2. TẦNG MQTT CLIENT (EMQX AUTO-RECONNECT + CẤU HÌNH ĐỘNG)
// ==========================================

static void handle_mqtt_config_message(const char *data, int data_len) {
    if (!data || data_len <= 0 || data_len >= 256) {
        return;
    }
    char buf[256];
    memcpy(buf, data, (size_t)data_len);
    buf[data_len] = '\0';

    cJSON *root = cJSON_Parse(buf);
    if (!root) {
        ESP_LOGW(TAG, "[CONFIG] JSON cấu hình không hợp lệ: %s", buf);
        return;
    }

    cJSON *target = cJSON_GetObjectItem(root, "node_id");
    if (target && cJSON_IsString(target) && strcmp(target->valuestring, NODE_ID) != 0) {
        cJSON_Delete(root);
        return; // Gói cấu hình dành cho node khác
    }

    uint32_t new_iv = 0;
    cJSON *iv_ms = cJSON_GetObjectItem(root, "interval_ms");
    cJSON *iv_s  = cJSON_GetObjectItem(root, "interval_sec");
    if (iv_ms && cJSON_IsNumber(iv_ms)) {
        new_iv = (uint32_t)iv_ms->valuedouble;
    } else if (iv_s && cJSON_IsNumber(iv_s)) {
        new_iv = (uint32_t)(iv_s->valuedouble * 1000.0);
    }

    if (new_iv >= MIN_INTERVAL_MS && new_iv <= MAX_INTERVAL_MS) {
        g_telemetry_interval_ms = new_iv;
        save_interval_to_nvs(new_iv);
        ESP_LOGI(TAG, "[CONFIG] Đã cập nhật chu kỳ gửi mới: %lu ms", (unsigned long)new_iv);
    } else {
        ESP_LOGW(TAG, "[CONFIG] interval ngoài khoảng cho phép (%lu..%lu ms)",
                 (unsigned long)MIN_INTERVAL_MS, (unsigned long)MAX_INTERVAL_MS);
    }
    cJSON_Delete(root);
}

static void mqtt_event_handler(void *handler_args, esp_event_base_t base,
                               int32_t event_id, void *event_data) {
    (void)handler_args;
    (void)base;
    esp_mqtt_event_handle_t event = (esp_mqtt_event_handle_t)event_data;
    switch ((esp_mqtt_event_id_t)event_id) {
        case MQTT_EVENT_CONNECTED:
            ESP_LOGI(TAG, "[MQTT] ĐÃ KẾT NỐI EMQX BROKER (%s)!", MQTT_BROKER_URI);
            xEventGroupSetBits(s_net_event_group, MQTT_CONNECTED_BIT);
            esp_mqtt_client_subscribe(s_mqtt_client, MQTT_TOPIC_CONFIG, 1);
            ESP_LOGI(TAG, "[MQTT] Đã subscribe topic cấu hình: %s", MQTT_TOPIC_CONFIG);
            break;

        case MQTT_EVENT_DISCONNECTED:
            ESP_LOGW(TAG, "[MQTT] MẤT KẾT NỐI EMQX BROKER! (Tự động kết nối lại...)");
            xEventGroupClearBits(s_net_event_group, MQTT_CONNECTED_BIT);
            break;

        case MQTT_EVENT_PUBLISHED:
            ESP_LOGI(TAG, "[MQTT] Broker đã xác nhận PUBACK (msg_id=%d)", event->msg_id);
            break;

        case MQTT_EVENT_DATA:
            if (event->topic && event->topic_len == (int)strlen(MQTT_TOPIC_CONFIG) &&
                strncmp(event->topic, MQTT_TOPIC_CONFIG, (size_t)event->topic_len) == 0) {
                handle_mqtt_config_message(event->data, event->data_len);
            }
            break;

        case MQTT_EVENT_ERROR:
            ESP_LOGE(TAG, "[MQTT] Lỗi giao tiếp MQTT (type=%d)", event->error_handle->error_type);
            break;

        default:
            break;
    }
}

static void mqtt_app_init(void) {
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);

    static char client_id[48];
    snprintf(client_id, sizeof(client_id), "uit_n06_%s_%02x%02x%02x",
             NODE_ID, mac[3], mac[4], mac[5]);

    esp_mqtt_client_config_t mqtt_cfg = {
        .broker.address.uri = MQTT_BROKER_URI,
        .credentials.client_id = client_id,
        .session.keepalive = 30,
        .network.reconnect_timeout_ms = 5000,
        .buffer.size = 1024,
        .buffer.out_size = 1024,
    };

    s_mqtt_client = esp_mqtt_client_init(&mqtt_cfg);
    ESP_ERROR_CHECK(esp_mqtt_client_register_event(s_mqtt_client, ESP_EVENT_ANY_ID,
                                                   mqtt_event_handler, NULL));
    ESP_LOGI(TAG, "[MQTT] client_id=%s -> topic=%s", client_id, MQTT_TOPIC_TELEMETRY);
}

// ==========================================
// 3. TẦNG WI-FI VÀ CƠ CHẾ AUTO-RECONNECT (NON-BLOCKING)
// ==========================================

static void wifi_reconnect_timer_cb(TimerHandle_t xTimer) {
    (void)xTimer;
    if (!s_manual_disconnect_simulation) {
        esp_wifi_connect();
    }
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data) {
    (void)arg;
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        ESP_LOGI(TAG, "[WiFi] Đang bắt đầu kết nối tới AP '%s'...", WIFI_SSID);
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_CONNECTED) {
        ESP_LOGI(TAG, "[WiFi] Đã bắt được sóng AP '%s', đang xin cấp IP...", WIFI_SSID);
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(s_net_event_group, WIFI_CONNECTED_BIT | MQTT_CONNECTED_BIT);
        s_retry_count++;
        ESP_LOGW(TAG, "[WiFi] MẤT KẾT NỐI WI-FI! Hẹn thử lại sau 2s (Lần thử: %d)...", s_retry_count);

        if (!s_manual_disconnect_simulation && s_wifi_reconnect_timer != NULL) {
            xTimerStart(s_wifi_reconnect_timer, 0);
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        ESP_LOGI(TAG, "[WiFi] ĐÃ KẾT NỐI THÀNH CÔNG! IP: " IPSTR, IP2STR(&event->ip_info.ip));
        s_retry_count = 0;
        xEventGroupSetBits(s_net_event_group, WIFI_CONNECTED_BIT);

        init_sntp_once();
        if (s_mqtt_client != NULL) {
            if (!s_mqtt_started) {
                s_mqtt_started = true;
                esp_mqtt_client_start(s_mqtt_client);
            } else {
                esp_mqtt_client_reconnect(s_mqtt_client);
            }
        }
    }
}

static void wifi_init_sta(void) {
    s_wifi_reconnect_timer = xTimerCreate("wifi_reconn", pdMS_TO_TICKS(2000),
                                          pdFALSE, NULL, wifi_reconnect_timer_cb);

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    esp_event_handler_instance_t instance_any_id;
    esp_event_handler_instance_t instance_got_ip;
    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT,
                                                        ESP_EVENT_ANY_ID,
                                                        &wifi_event_handler,
                                                        NULL,
                                                        &instance_any_id));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT,
                                                        IP_EVENT_STA_GOT_IP,
                                                        &wifi_event_handler,
                                                        NULL,
                                                        &instance_got_ip));

    wifi_config_t wifi_config = {
        .sta = {
            .ssid = WIFI_SSID,
            .password = WIFI_PASS,
            .threshold.authmode = WIFI_AUTH_WPA2_PSK,
        },
    };
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());
}

static void button_monitor_task(void *pvParameters) {
    (void)pvParameters;
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << BOOT_BUTTON_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io_conf);

    while (1) {
        if (gpio_get_level(BOOT_BUTTON_GPIO) == 0) {
            vTaskDelay(pdMS_TO_TICKS(50));
            if (gpio_get_level(BOOT_BUTTON_GPIO) == 0) {
                s_manual_disconnect_simulation = !s_manual_disconnect_simulation;
                if (s_wifi_reconnect_timer != NULL) {
                    xTimerStop(s_wifi_reconnect_timer, 0);
                }
                if (s_manual_disconnect_simulation) {
                    printf("\n>>> [DEMO] NHẤN NÚT BOOT: GIẢ LẬP NGẮT KẾT NỐI WI-FI! <<<\n");
                    esp_wifi_disconnect();
                } else {
                    printf("\n>>> [DEMO] NHẤN NÚT BOOT: PHỤC HỒI KẾT NỐI WI-FI & MQTT! <<<\n");
                    esp_wifi_connect();
                }
                while (gpio_get_level(BOOT_BUTTON_GPIO) == 0) {
                    vTaskDelay(pdMS_TO_TICKS(100));
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

// ==========================================
// 4. DRIVER SHT3x (I2C & CRC-8) + PMS5003 + EZO-CO2 (UART2)
// ==========================================

static uint8_t sht3x_crc8(const uint8_t *data, size_t len) {
    uint8_t crc = 0xFF;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (uint8_t bit = 8; bit > 0; --bit) {
            if (crc & 0x80) {
                crc = (crc << 1) ^ 0x31;
            } else {
                crc = (crc << 1);
            }
        }
    }
    return crc;
}

static esp_err_t i2c_master_init(void) {
    i2c_config_t conf = {
        .mode = I2C_MODE_MASTER,
        .sda_io_num = I2C_MASTER_SDA_IO,
        .sda_pullup_en = GPIO_PULLUP_ENABLE,
        .scl_io_num = I2C_MASTER_SCL_IO,
        .scl_pullup_en = GPIO_PULLUP_ENABLE,
        .master.clk_speed = I2C_MASTER_FREQ_HZ,
    };
    esp_err_t err = i2c_param_config(I2C_MASTER_NUM, &conf);
    if (err != ESP_OK) return err;
    return i2c_driver_install(I2C_MASTER_NUM, conf.mode, 0, 0, 0);
}

static bool sht3x_read(float *temperature, float *humidity) {
    uint8_t cmd[2] = {0x24, 0x00};
    esp_err_t ret = i2c_master_write_to_device(I2C_MASTER_NUM, SHT31_SENSOR_ADDR,
                                              cmd, sizeof(cmd), pdMS_TO_TICKS(50));
    if (ret != ESP_OK) return false;

    vTaskDelay(pdMS_TO_TICKS(20));

    uint8_t raw[6];
    ret = i2c_master_read_from_device(I2C_MASTER_NUM, SHT31_SENSOR_ADDR,
                                      raw, sizeof(raw), pdMS_TO_TICKS(50));
    if (ret != ESP_OK) return false;

    if (sht3x_crc8(&raw[0], 2) != raw[2] || sht3x_crc8(&raw[3], 2) != raw[5]) {
        ESP_LOGW(TAG, "[SHT3x] Lỗi CRC-8!");
        return false;
    }

    uint16_t raw_t = ((uint16_t)raw[0] << 8) | raw[1];
    uint16_t raw_h = ((uint16_t)raw[3] << 8) | raw[4];

    *temperature = -45.0f + 175.0f * ((float)raw_t / 65535.0f);
    *humidity    = 100.0f * ((float)raw_h / 65535.0f);

    return true;
}

#if (USE_PMS5003 && USE_REAL_PMS5003) || (USE_CO2 && USE_REAL_CO2)
static void sensor_uart2_init(void) {
    uart_config_t uart_config = {
        .baud_rate = SENSOR_BAUD_RATE,
        .data_bits = UART_DATA_8_BITS,
        .parity    = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_ERROR_CHECK(uart_param_config(SENSOR_UART_NUM, &uart_config));
    ESP_ERROR_CHECK(uart_set_pin(SENSOR_UART_NUM, SENSOR_TX_PIN, SENSOR_RX_PIN,
                                 UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(uart_driver_install(SENSOR_UART_NUM, SENSOR_UART_BUF, 0, 0, NULL, 0));
}
#endif

#if USE_PMS5003 && USE_REAL_PMS5003
typedef struct {
    uint16_t pm2_5_atm;
    bool is_valid;
    TickType_t last_update_tick;
} pms5003_data_t;

static pms5003_data_t g_pms_data = {0, false, 0};

static void pms5003_process_stream(void) {
    static uint8_t buf[32];
    static uint8_t state = 0;
    static uint8_t count = 0;
    uint8_t byte_in;

    while (uart_read_bytes(SENSOR_UART_NUM, &byte_in, 1, 0) > 0) {
        switch (state) {
            case 0:
                if (byte_in == 0x42) {
                    buf[0] = byte_in;
                    state = 1;
                }
                break;
            case 1:
                if (byte_in == 0x4D) {
                    buf[1] = byte_in;
                    count = 2;
                    state = 2;
                } else {
                    state = 0;
                }
                break;
            case 2:
                buf[count++] = byte_in;
                if (count >= 32) {
                    uint16_t sum = 0;
                    for (int i = 0; i < 30; i++) sum += buf[i];
                    uint16_t checksum = ((uint16_t)buf[30] << 8) | buf[31];
                    if (sum == checksum) {
                        g_pms_data.pm2_5_atm = ((uint16_t)buf[12] << 8) | buf[13];
                        g_pms_data.last_update_tick = xTaskGetTickCount();
                        g_pms_data.is_valid  = true;
                    }
                    state = 0;
                    count = 0;
                }
                break;
        }
    }

    if (g_pms_data.is_valid &&
        (xTaskGetTickCount() - g_pms_data.last_update_tick) > pdMS_TO_TICKS(15000)) {
        g_pms_data.is_valid = false;
    }
}
#endif

#if USE_CO2 && USE_REAL_CO2
typedef struct {
    double co2_ppm;
    bool is_valid;
    TickType_t last_update_tick;
    TickType_t last_poll_tick;
} ezo_co2_data_t;

static ezo_co2_data_t g_ezo_data = {0.0, false, 0, 0};

static void ezo_co2_init(void) {
    sensor_uart2_init();
    vTaskDelay(pdMS_TO_TICKS(100));
    uart_flush_input(SENSOR_UART_NUM);
    // Đảm bảo bật continuous mode (1s/lần) và gửi lệnh đọc ngay lần đầu
    const char *init_cmds = "C,1\rR\r";
    uart_write_bytes(SENSOR_UART_NUM, init_cmds, strlen(init_cmds));
    g_ezo_data.last_poll_tick = xTaskGetTickCount();
    ESP_LOGI(TAG, "[UART2] Đã mở UART2 cho EZO-CO2 (RX=%d <- TX cảm biến, TX=%d -> RX cảm biến)",
             SENSOR_RX_PIN, SENSOR_TX_PIN);
}

static void ezo_co2_process_stream(void) {
    static char line[64];
    static size_t idx = 0;
    uint8_t byte_in;

    while (uart_read_bytes(SENSOR_UART_NUM, &byte_in, 1, 0) > 0) {
        if (byte_in == '\r' || byte_in == '\n') {
            if (idx > 0) {
                line[idx] = '\0';
                idx = 0;

                // Bỏ qua khoảng trắng đầu/cuối và các dòng trạng thái (*OK, *ER, ?...)
                char *p = line;
                while (*p && isspace((unsigned char)*p)) p++;
                size_t len = strlen(p);
                while (len > 0 && isspace((unsigned char)p[len - 1])) {
                    p[--len] = '\0';
                }

                if (len > 0 && p[0] != '*' && p[0] != '?') {
                    char *endptr = NULL;
                    double val = strtod(p, &endptr);
                    if (endptr != p && *endptr == '\0' && val > 0.0 && val <= 50000.0) {
                        g_ezo_data.co2_ppm = val;
                        g_ezo_data.last_update_tick = xTaskGetTickCount();
                        g_ezo_data.is_valid = true;
                    } else {
                        ESP_LOGD(TAG, "[EZO-CO2] Phản hồi bỏ qua: '%s'", p);
                    }
                }
            }
        } else if (idx < sizeof(line) - 1) {
            line[idx++] = (char)byte_in;
        } else {
            idx = 0; // Tránh tràn buffer nếu nhiễu UART
        }
    }

    TickType_t now = xTaskGetTickCount();
    // Nếu quá 3.5s chưa thấy EZO-CO2 tự đẩy dữ liệu (do tắt C,1), chủ động hỏi lệnh R\r
    if ((!g_ezo_data.is_valid || (now - g_ezo_data.last_update_tick) > pdMS_TO_TICKS(3500)) &&
        (now - g_ezo_data.last_poll_tick) > pdMS_TO_TICKS(3500)) {
        uart_write_bytes(SENSOR_UART_NUM, "R\r", 2);
        g_ezo_data.last_poll_tick = now;
    }

    // Nếu mất kết nối cảm biến > 15s thì đánh dấu invalid để xuất null đúng chuẩn M0/M1
    if (g_ezo_data.is_valid && (now - g_ezo_data.last_update_tick) > pdMS_TO_TICKS(15000)) {
        g_ezo_data.is_valid = false;
    }
}
#endif

#if USE_PMS5003 && USE_REAL_SHARP
static adc_oneshot_unit_handle_t s_sharp_adc_handle = NULL;
static adc_cali_handle_t s_sharp_cali_handle = NULL;
static bool s_sharp_cali_ok = false;
static double g_sharp_last_vo = 0.0;
static int g_sharp_last_mv = 0;
static int g_sharp_last_off_mv = 0;

static void sharp_dust_init(void) {
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << SHARP_LED_GPIO),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&io_conf));
    gpio_set_level(SHARP_LED_GPIO, !SHARP_LED_ACTIVE_LEVEL);

    adc_oneshot_unit_init_cfg_t init_cfg = {
        .unit_id = SHARP_ADC_UNIT,
    };
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&init_cfg, &s_sharp_adc_handle));

    adc_oneshot_chan_cfg_t chan_cfg = {
        .bitwidth = ADC_BITWIDTH_12,
        .atten = ADC_ATTEN_DB_12,
    };
    ESP_ERROR_CHECK(adc_oneshot_config_channel(s_sharp_adc_handle, SHARP_ADC_CHANNEL, &chan_cfg));

#if ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
    adc_cali_line_fitting_config_t cali_cfg = {
        .unit_id = SHARP_ADC_UNIT,
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_12,
    };
    if (adc_cali_create_scheme_line_fitting(&cali_cfg, &s_sharp_cali_handle) == ESP_OK) {
        s_sharp_cali_ok = true;
    }
#endif

    ESP_LOGI(TAG, "[SHARP] Đã mở GPIO %d (LED) & GPIO 35 ADC1_CH7 (R1=%.1fk, R2=%.1fk)",
             (int)SHARP_LED_GPIO, SHARP_DIV_R1_KOHM, SHARP_DIV_R2_KOHM);
}

static bool sharp_dust_read(double *pm25_out) {
    if (s_sharp_adc_handle == NULL) {
        return false;
    }

    long mv_on_sum = 0;
    long mv_off_sum = 0;
    int valid_on = 0;
    int valid_off = 0;

    // 2 xung làm nóng ổn định tụ 220uF trước khi đo
    for (int i = 0; i < 2; i++) {
        gpio_set_level(SHARP_LED_GPIO, SHARP_LED_ACTIVE_LEVEL);
        esp_rom_delay_us(320);
        gpio_set_level(SHARP_LED_GPIO, !SHARP_LED_ACTIVE_LEVEL);
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    for (int i = 0; i < SHARP_SAMPLE_COUNT; i++) {
        int raw_off = 0;
        if (adc_oneshot_read(s_sharp_adc_handle, SHARP_ADC_CHANNEL, &raw_off) == ESP_OK) {
            int mv_off = 0;
            if (s_sharp_cali_ok && adc_cali_raw_to_voltage(s_sharp_cali_handle, raw_off, &mv_off) == ESP_OK) {
                mv_off_sum += mv_off;
            } else {
                mv_off_sum += (int)((double)raw_off * 3300.0 / 4095.0);
            }
            valid_off++;
        }

        gpio_set_level(SHARP_LED_GPIO, SHARP_LED_ACTIVE_LEVEL);
        esp_rom_delay_us(280);

        int raw = 0;
        esp_err_t err = adc_oneshot_read(s_sharp_adc_handle, SHARP_ADC_CHANNEL, &raw);

        esp_rom_delay_us(40);
        gpio_set_level(SHARP_LED_GPIO, !SHARP_LED_ACTIVE_LEVEL);

        if (err == ESP_OK) {
            int mv = 0;
            if (s_sharp_cali_ok && adc_cali_raw_to_voltage(s_sharp_cali_handle, raw, &mv) == ESP_OK) {
                mv_on_sum += mv;
            } else {
                mv_on_sum += (int)((double)raw * 3300.0 / 4095.0);
            }
            valid_on++;
        }

        vTaskDelay(pdMS_TO_TICKS(10));
    }

    if (valid_on == 0) {
        return false;
    }

    int avg_mv = (int)(mv_on_sum / valid_on);
    int avg_off_mv = (valid_off > 0) ? (int)(mv_off_sum / valid_off) : 0;
    double v_adc = (double)avg_mv / 1000.0;
    double vo = v_adc * ((SHARP_DIV_R1_KOHM + SHARP_DIV_R2_KOHM) / SHARP_DIV_R2_KOHM);

    g_sharp_last_mv = avg_mv;
    g_sharp_last_off_mv = avg_off_mv;
    g_sharp_last_vo = vo;

    // Sharp khi có nguồn luôn có điện áp nền >= ~0.35V; dưới 0.15V nghĩa là chưa gắn/chưa có nguồn
    if (vo < 0.15) {
        return false;
    }

    double density_ug_m3 = (vo - SHARP_VOC_VOLTS) * 200.0;
    if (density_ug_m3 < 0.0) {
        density_ug_m3 = 0.0;
    } else if (density_ug_m3 > 1000.0) {
        density_ug_m3 = 1000.0;
    }

    *pm25_out = (double)((int)(density_ug_m3 * 10.0 + 0.5)) / 10.0;
    return true;
}
#endif

static void collect_extra_sensors(extra_sensors_t *out, bool *pm25_is_real, bool *co2_is_real) {
    out->pm25_valid = false;
    out->co2_valid = false;
    *pm25_is_real = false;
    *co2_is_real = false;

#if USE_PMS5003
    #if USE_REAL_SHARP
    {
        double sharp_pm25 = 0.0;
        if (sharp_dust_read(&sharp_pm25)) {
            out->pm25_ug_m3 = sharp_pm25;
            out->pm25_valid = true;
            *pm25_is_real = true;
        }
    }
    #elif USE_REAL_PMS5003
    if (g_pms_data.is_valid) {
        out->pm25_ug_m3 = (double)g_pms_data.pm2_5_atm;
        out->pm25_valid = true;
        *pm25_is_real = true;
    }
    #endif
    #if ENABLE_MOCK_SENSORS
    if (!out->pm25_valid) {
        out->pm25_ug_m3 = 18.0 + (double)(esp_random() % 70) / 10.0; // 18.0 - 24.9 ug/m3
        out->pm25_valid = true;
    }
    #endif
#endif

#if USE_CO2
    #if USE_REAL_CO2
    if (g_ezo_data.is_valid) {
        out->co2_ppm = g_ezo_data.co2_ppm;
        out->co2_valid = true;
        *co2_is_real = true;
    }
    #endif
    #if ENABLE_MOCK_SENSORS
    if (!out->co2_valid) {
        out->co2_ppm = 480.0 + (double)(esp_random() % 140);         // 480 - 619 ppm
        out->co2_valid = true;
    }
    #endif
#endif
}

// ==========================================
// 5. ĐÓNG GÓI BẢN TIN JSON CHUẨN M0/M1
// ==========================================

static char* build_telemetry_json(float temp, float humi, bool sht_ok,
                                  const extra_sensors_t *extra,
                                  const char *utc_ts, time_t epoch_sec, uint32_t seq) {
    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "schema_version", SCHEMA_VERSION);
    cJSON_AddStringToObject(root, "node_id", NODE_ID);

    // Gắn cả epoch UTC + seq để không bao giờ trùng message_id kể cả khi xóa NVS/nạp lại
    char msg_id[48];
    snprintf(msg_id, sizeof(msg_id), "%s-%lld-%06lu",
             NODE_ID, (long long)epoch_sec, (unsigned long)seq);
    cJSON_AddStringToObject(root, "message_id", msg_id);
    cJSON_AddStringToObject(root, "timestamp", utc_ts);

    cJSON *sensors = cJSON_CreateObject();
    if (sht_ok) {
        cJSON_AddNumberToObject(sensors, "temperature_c", (double)((int)(temp * 100 + 0.5)) / 100.0);
        cJSON_AddNumberToObject(sensors, "humidity_pct", (double)((int)(humi * 100 + 0.5)) / 100.0);
    } else {
        cJSON_AddNullToObject(sensors, "temperature_c");
        cJSON_AddNullToObject(sensors, "humidity_pct");
    }

    if (extra->pm25_valid) {
        cJSON_AddNumberToObject(sensors, "pm25_ug_m3", extra->pm25_ug_m3);
    } else {
        cJSON_AddNullToObject(sensors, "pm25_ug_m3");
    }

    if (extra->co2_valid) {
        cJSON_AddNumberToObject(sensors, "co2_ppm", extra->co2_ppm);
    } else {
        cJSON_AddNullToObject(sensors, "co2_ppm");
    }

    cJSON_AddItemToObject(root, "sensors", sensors);

    char *json_str = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return json_str;
}

// ==========================================
// 6. TASK ĐỌC CẢM BIẾN & PUBLISH LÊN EMQX
// ==========================================

static void sensor_telemetry_task(void *pvParameters) {
    (void)pvParameters;
    TickType_t last_cycle = xTaskGetTickCount();

    while (1) {
#if USE_PMS5003 && USE_REAL_PMS5003
        pms5003_process_stream();
#endif
#if USE_CO2 && USE_REAL_CO2
        ezo_co2_process_stream();
#endif

        TickType_t now = xTaskGetTickCount();
        uint32_t interval_ms = g_telemetry_interval_ms;
        if ((now - last_cycle) >= pdMS_TO_TICKS(interval_ms)) {
            last_cycle = now;

            float temperature = 0.0f;
            float humidity = 0.0f;
            bool sht_ok = sht3x_read(&temperature, &humidity);

            extra_sensors_t extra;
            bool pm25_is_real = false;
            bool co2_is_real = false;
            collect_extra_sensors(&extra, &pm25_is_real, &co2_is_real);

            EventBits_t bits = xEventGroupGetBits(s_net_event_group);
            bool wifi_ok = (bits & WIFI_CONNECTED_BIT) != 0;
            bool mqtt_ok = (bits & MQTT_CONNECTED_BIT) != 0;

            char utc_ts[32] = {0};
            time_t epoch_sec = 0;
            bool time_ok = get_iso8601_utc_timestamp(utc_ts, sizeof(utc_ts), &epoch_sec);
            if (wifi_ok && !time_ok) {
                sync_time_via_http_fallback();
                time_ok = get_iso8601_utc_timestamp(utc_ts, sizeof(utc_ts), &epoch_sec);
            }

            printf("\n==================================================\n");
            printf("  CE201 - NODE %s (PROFILE %d, %lums) -> EMQX\n",
                   NODE_ID, NODE_PROFILE, (unsigned long)interval_ms);
            printf("==================================================\n");
            if (sht_ok) {
                printf("[SHT3x]   Nhiệt độ : %.2f °C | Độ ẩm : %.2f %%\n", temperature, humidity);
            } else {
                printf("[SHT3x]   [CẢNH BÁO] Không đọc được cảm biến SHT3x!\n");
            }

#if USE_PMS5003
            if (extra.pm25_valid) {
    #if USE_REAL_SHARP
                printf("[%s] PM2.5 = %.1f ug/m3 (%s, Vo=%.2fV, ON=%dmV, OFF=%dmV)\n",
                       pm25_is_real ? "SHARP  " : "MOCK   ",
                       extra.pm25_ug_m3,
                       pm25_is_real ? "thật" : "giả lập",
                       g_sharp_last_vo, g_sharp_last_mv, g_sharp_last_off_mv);
    #else
                printf("[%s] PM2.5 = %.1f ug/m3 (%s)\n",
                       pm25_is_real ? "PMS5003" : "MOCK   ",
                       extra.pm25_ug_m3,
                       pm25_is_real ? "thật" : "giả lập");
    #endif
            } else {
                printf("[DUST   ] Chưa lắp phần cứng (pm25_ug_m3 = null)\n");
            }
#endif

#if USE_CO2
            if (extra.co2_valid) {
                printf("[%s] CO2   = %.0f ppm (%s)\n",
                       co2_is_real ? "EZO-CO2" : "MOCK   ",
                       extra.co2_ppm,
                       co2_is_real ? "thật" : "giả lập");
            } else {
                printf("[EZO-CO2] Chưa lắp phần cứng (co2_ppm = null)\n");
            }
#endif

            printf("[NET]     Wi-Fi: %s | MQTT EMQX: %s | UTC: %s\n",
                   wifi_ok ? "OK" : "OFFLINE",
                   mqtt_ok ? "OK" : "OFFLINE",
                   time_ok ? utc_ts : "Đang đồng bộ...");

            if (wifi_ok && mqtt_ok && time_ok) {
                uint32_t current_seq = g_sequence_num;
                char *json_payload = build_telemetry_json(temperature, humidity, sht_ok,
                                                          &extra, utc_ts, epoch_sec, current_seq);
                if (json_payload != NULL) {
                    printf("[JSON]    %s\n", json_payload);
                    int pub_id = esp_mqtt_client_publish(s_mqtt_client, MQTT_TOPIC_TELEMETRY,
                                                         json_payload, 0, MQTT_QOS, 0);
                    if (pub_id >= 0) {
                        g_sequence_num++;
                        save_sequence_to_nvs(current_seq);
                        printf("[MQTT]    -> Đã gửi (QoS %d, msg_id=%d) lên '%s'\n",
                               MQTT_QOS, pub_id, MQTT_TOPIC_TELEMETRY);
                    } else {
                        ESP_LOGW(TAG, "[MQTT] Gửi bản tin thất bại!");
                    }
                    free(json_payload);
                }
            } else {
                printf("[MQTT]    Bỏ qua publish (chờ đủ Wi-Fi + MQTT + đồng bộ giờ UTC).\n");
            }
            printf("==================================================\n");
        }

        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

// ==========================================
// 7. MAIN ENTRY POINT
// ==========================================

void app_main(void) {
    ESP_LOGI(TAG, "Khởi động Node %s (Profile=%d, Mock=%d) - Phan Xuân Hoàng (24520566)",
             NODE_ID, NODE_PROFILE, ENABLE_MOCK_SENSORS);

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);
    load_config_from_nvs();

    s_net_event_group = xEventGroupCreate();

    ESP_ERROR_CHECK(i2c_master_init());
    ESP_LOGI(TAG, "[I2C] Đã mở cổng I2C cho SHT3x (GPIO 21, 22)");

#if USE_PMS5003 && USE_REAL_SHARP
    sharp_dust_init();
#elif USE_PMS5003 && USE_REAL_PMS5003
    sensor_uart2_init();
    ESP_LOGI(TAG, "[UART2] Đã mở UART2 cho PMS5003 (RX=%d, TX=%d)", SENSOR_RX_PIN, SENSOR_TX_PIN);
#elif USE_CO2 && USE_REAL_CO2
    ezo_co2_init();
#endif

    mqtt_app_init();
    wifi_init_sta();

    xTaskCreate(button_monitor_task, "button_task", 2048, NULL, 4, NULL);
    xTaskCreate(sensor_telemetry_task, "telemetry_task", 6144, NULL, 5, NULL);
}
