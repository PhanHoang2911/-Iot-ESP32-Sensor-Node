/**
 * @file main.c
 * @brief ESP-IDF Firmware for ESP32 Sensor Node (CE201 - Nhóm N06)
 *
 * Sinh viên phụ trách: Phan Xuân Hoàng (MSSV: 24520566)
 * Đề tài: Xây dựng mạng node thu thập dữ liệu môi trường trên nền tảng nhúng Linux i.MX6 (MYIR)
 *
 * Hỗ trợ dùng chung 1 source code cho cả 2 Node:
 *  - NODE_PROFILE = 1 -> esp32_01 (SHT30 + PMS5003, co2_ppm = null)
 *  - NODE_PROFILE = 2 -> esp32_02 (SHT30 + CO2,     pm25_ug_m3 = null)
 *  - NODE_PROFILE = 3 -> esp32_01 (SHT30 thật + test giả lập cả PM2.5 & CO2 trên 1 ESP)
 */

#include <stdio.h>
#include <string.h>
#include <time.h>
#include <sys/time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "driver/i2c.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_err.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_sntp.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "mqtt_client.h"
#include "cJSON.h"

static const char *TAG = "ESP32_NODE";

// ==========================================
// CẤU HÌNH CHẾ ĐỘ NODE & GIẢ LẬP CẢM BIẾN TEST
// ==========================================
// 1 = Node 1 ("esp32_01": SHT30 + PMS5003)
// 2 = Node 2 ("esp32_02": SHT30 + CO2)
// 3 = Test luồng trên 1 ESP ("esp32_01": SHT30 thật + cả PM2.5 & CO2)
#define NODE_PROFILE            3

// 1 = Bật giả lập giá trị cho cảm biến chưa gắn phần cứng để test gửi sang EMQX/Gateway
// 0 = Cảm biến chưa có phần cứng sẽ gửi null đúng chuẩn báo cáo
#define ENABLE_MOCK_SENSORS     1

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

// ==========================================
// CẤU HÌNH MQTT BROKER (EMQX) & WI-FI
// ==========================================
#define SCHEMA_VERSION          1
#define MQTT_BROKER_URI         "mqtt://broker.emqx.io:1883"
#define MQTT_TOPIC_TELEMETRY    "UIT_N06/IoT/Linux/ESP/Gateway"
#define MQTT_QOS                0
#define TELEMETRY_INTERVAL_MS   5000UL       // Chu kỳ gửi 5 giây/lần

#define WIFI_SSID               "Home Cofee"
#define WIFI_PASS               "hihomies"

#define WIFI_CONNECTED_BIT      BIT0
#define MQTT_CONNECTED_BIT      BIT1
static EventGroupHandle_t s_net_event_group;
static int s_retry_count = 0;
static bool s_manual_disconnect_simulation = false;
static bool s_sntp_started = false;
static bool s_mqtt_started = false;
static esp_mqtt_client_handle_t s_mqtt_client = NULL;

#define BOOT_BUTTON_GPIO        GPIO_NUM_0

// ==========================================
// CẤU HÌNH PHẦN CỨNG (GPIO)
// ==========================================
#define I2C_MASTER_SDA_IO       21
#define I2C_MASTER_SCL_IO       22
#define I2C_MASTER_NUM          I2C_NUM_0
#define I2C_MASTER_FREQ_HZ      100000
#define SHT31_SENSOR_ADDR       0x44

typedef struct {
    double pm25_ug_m3;
    bool pm25_valid;
    double co2_ppm;
    bool co2_valid;
} extra_sensors_t;

static uint32_t g_sequence_num = 1;

// ==========================================
// 0. LƯU TRỮ SEQUENCE VÀO NVS (TRÁNH TRÙNG MESSAGE_ID)
// ==========================================

static void load_sequence_from_nvs(void) {
    nvs_handle_t handle;
    esp_err_t err = nvs_open("telemetry", NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        uint32_t saved_seq = 0;
        if (nvs_get_u32(handle, "seq_num", &saved_seq) == ESP_OK) {
            g_sequence_num = saved_seq + 1;
        }
        nvs_close(handle);
    }
    ESP_LOGI(TAG, "[NVS] Khởi tạo message sequence bắt đầu từ: %lu", (unsigned long)g_sequence_num);
}

static void save_sequence_to_nvs(uint32_t seq) {
    nvs_handle_t handle;
    if (nvs_open("telemetry", NVS_READWRITE, &handle) == ESP_OK) {
        nvs_set_u32(handle, "seq_num", seq);
        nvs_commit(handle);
        nvs_close(handle);
    }
}

// ==========================================
// 1. ĐỒNG BỘ THỜI GIAN THỰC SNTP (ISO UTC ...Z)
// ==========================================

static void init_sntp_once(void) {
    if (s_sntp_started) {
        return;
    }
    s_sntp_started = true;
    ESP_LOGI(TAG, "[SNTP] Đang đồng bộ thời gian thực UTC...");
    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "pool.ntp.org");
    esp_sntp_setservername(1, "time.google.com");
    esp_sntp_init();
}

static bool get_iso8601_utc_timestamp(char *buffer, size_t max_len) {
    time_t now = 0;
    time(&now);
    if (now < 1700000000) {
        return false;
    }
    struct tm timeinfo;
    gmtime_r(&now, &timeinfo);
    strftime(buffer, max_len, "%Y-%m-%dT%H:%M:%SZ", &timeinfo);
    return true;
}

// ==========================================
// 2. TẦNG MQTT CLIENT (EMQX AUTO-RECONNECT)
// ==========================================

static void mqtt_event_handler(void *handler_args, esp_event_base_t base,
                               int32_t event_id, void *event_data) {
    esp_mqtt_event_handle_t event = (esp_mqtt_event_handle_t)event_data;
    switch ((esp_mqtt_event_id_t)event_id) {
        case MQTT_EVENT_CONNECTED:
            ESP_LOGI(TAG, "[MQTT] ✅ ĐÃ KẾT NỐI EMQX BROKER (%s)!", MQTT_BROKER_URI);
            xEventGroupSetBits(s_net_event_group, MQTT_CONNECTED_BIT);
            break;

        case MQTT_EVENT_DISCONNECTED:
            ESP_LOGW(TAG, "[MQTT] ⚠️ MẤT KẾT NỐI EMQX BROKER! (Tự động kết nối lại...)");
            xEventGroupClearBits(s_net_event_group, MQTT_CONNECTED_BIT);
            break;

        case MQTT_EVENT_PUBLISHED:
            ESP_LOGI(TAG, "[MQTT] 📤 Broker đã xác nhận nhận gói tin (msg_id=%d)", event->msg_id);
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
    };

    s_mqtt_client = esp_mqtt_client_init(&mqtt_cfg);
    ESP_ERROR_CHECK(esp_mqtt_client_register_event(s_mqtt_client, ESP_EVENT_ANY_ID,
                                                   mqtt_event_handler, NULL));
    ESP_LOGI(TAG, "[MQTT] client_id=%s -> topic=%s", client_id, MQTT_TOPIC_TELEMETRY);
}

// ==========================================
// 3. TẦNG WI-FI VÀ CƠ CHẾ AUTO-RECONNECT
// ==========================================

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data) {
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        ESP_LOGI(TAG, "[WiFi] Đang bắt đầu kết nối tới AP '%s'...", WIFI_SSID);
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_CONNECTED) {
        ESP_LOGI(TAG, "[WiFi] Đã bắt được sóng AP '%s', đang xin cấp IP...", WIFI_SSID);
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(s_net_event_group, WIFI_CONNECTED_BIT | MQTT_CONNECTED_BIT);
        s_retry_count++;
        ESP_LOGW(TAG, "--------------------------------------------------------");
        ESP_LOGW(TAG, "[WiFi] ⚠️ MẤT KẾT NỐI WI-FI! (STA_DISCONNECTED)");
        ESP_LOGW(TAG, "[WiFi] 🔄 Tự động thử kết nối lại ngầm (Lần thử: %d)...", s_retry_count);
        ESP_LOGW(TAG, "--------------------------------------------------------");

        if (!s_manual_disconnect_simulation) {
            vTaskDelay(pdMS_TO_TICKS(2000));
            esp_wifi_connect();
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        ESP_LOGI(TAG, "========================================================");
        ESP_LOGI(TAG, "[WiFi] ✅ ĐÃ KẾT NỐI THÀNH CÔNG! IP: " IPSTR, IP2STR(&event->ip_info.ip));
        ESP_LOGI(TAG, "========================================================");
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
// 4. DRIVER SHT3x (I2C & CRC-8) + GIẢ LẬP TEST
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

static void collect_extra_sensors(extra_sensors_t *out) {
    out->pm25_valid = false;
    out->co2_valid = false;

#if ENABLE_MOCK_SENSORS
    // Giá trị giả lập nằm trong ngưỡng vật lý của validator.py (PM2.5: 0..1000, CO2: 300..10000)
    #if USE_PMS5003
        out->pm25_ug_m3 = 18.0 + (double)(esp_random() % 70) / 10.0; // 18.0 - 24.9 ug/m3
        out->pm25_valid = true;
    #endif
    #if USE_CO2
        out->co2_ppm = 480.0 + (double)(esp_random() % 140);         // 480 - 619 ppm
        out->co2_valid = true;
    #endif
#endif
}

// ==========================================
// 5. ĐÓNG GÓI BẢN TIN JSON CHUẨN M2/M3
// ==========================================

static char* build_telemetry_json(float temp, float humi, bool sht_ok,
                                  const extra_sensors_t *extra, const char *utc_ts, uint32_t seq) {
    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "schema_version", SCHEMA_VERSION);
    cJSON_AddStringToObject(root, "node_id", NODE_ID);

    char msg_id[32];
    snprintf(msg_id, sizeof(msg_id), "%s-%06lu", NODE_ID, (unsigned long)seq);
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
    TickType_t last_cycle = xTaskGetTickCount();

    while (1) {
        TickType_t now = xTaskGetTickCount();
        if ((now - last_cycle) >= pdMS_TO_TICKS(TELEMETRY_INTERVAL_MS)) {
            last_cycle = now;

            float temperature = 0.0f;
            float humidity = 0.0f;
            bool sht_ok = sht3x_read(&temperature, &humidity);

            extra_sensors_t extra;
            collect_extra_sensors(&extra);

            EventBits_t bits = xEventGroupGetBits(s_net_event_group);
            bool wifi_ok = (bits & WIFI_CONNECTED_BIT) != 0;
            bool mqtt_ok = (bits & MQTT_CONNECTED_BIT) != 0;

            char utc_ts[32] = {0};
            bool time_ok = get_iso8601_utc_timestamp(utc_ts, sizeof(utc_ts));

            printf("\n==================================================\n");
            printf("  CE201 - NODE %s (PROFILE %d) -> EMQX\n", NODE_ID, NODE_PROFILE);
            printf("==================================================\n");
            if (sht_ok) {
                printf("[SHT3x]   Nhiệt độ : %.2f °C | Độ ẩm : %.2f %%\n", temperature, humidity);
            } else {
                printf("[SHT3x]   [CẢNH BÁO] Không đọc được cảm biến SHT3x!\n");
            }

#if ENABLE_MOCK_SENSORS
            printf("[TEST]    Đang GIẢ LẬP dữ liệu cảm biến chưa lắp để test luồng:\n");
            if (extra.pm25_valid) printf("          PM2.5 = %.1f ug/m3\n", extra.pm25_ug_m3);
            if (extra.co2_valid)  printf("          CO2   = %.0f ppm\n", extra.co2_ppm);
#else
            printf("[EXTRA]   Chưa lắp PMS5003/CO2 (giá trị gửi = null)\n");
#endif

            printf("[NET]     Wi-Fi: %s | MQTT EMQX: %s | SNTP: %s\n",
                   wifi_ok ? "OK" : "OFFLINE",
                   mqtt_ok ? "OK" : "OFFLINE",
                   time_ok ? utc_ts : "Đang đồng bộ...");

            if (wifi_ok && mqtt_ok && time_ok) {
                uint32_t current_seq = g_sequence_num++;
                char *json_payload = build_telemetry_json(temperature, humidity, sht_ok,
                                                          &extra, utc_ts, current_seq);
                if (json_payload != NULL) {
                    printf("[JSON]    %s\n", json_payload);
                    int pub_id = esp_mqtt_client_publish(s_mqtt_client, MQTT_TOPIC_TELEMETRY,
                                                         json_payload, 0, MQTT_QOS, 0);
                    if (pub_id >= 0) {
                        save_sequence_to_nvs(current_seq);
                        printf("[MQTT]    -> Đã gửi (QoS %d) lên '%s'\n",
                               MQTT_QOS, MQTT_TOPIC_TELEMETRY);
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
    load_sequence_from_nvs();

    s_net_event_group = xEventGroupCreate();

    ESP_ERROR_CHECK(i2c_master_init());
    ESP_LOGI(TAG, "[I2C] Đã mở cổng I2C cho SHT3x (GPIO 21, 22)");

    mqtt_app_init();
    wifi_init_sta();

    xTaskCreate(button_monitor_task, "button_task", 2048, NULL, 4, NULL);
    xTaskCreate(sensor_telemetry_task, "telemetry_task", 4096, NULL, 5, NULL);
}
