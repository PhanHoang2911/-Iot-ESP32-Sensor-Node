/**
 * @file main.c
 * @brief ESP-IDF Firmware for ESP32 Sensor Node (CE201 - Nhóm N06)
 *
 * Sinh viên phụ trách: Phan Xuân Hoàng (MSSV: 24520566)
 * Đề tài: Xây dựng mạng node thu thập dữ liệu môi trường trên nền tảng nhúng Linux i.MX6 (MYIR)
 *
 * Tính năng chính:
 *  1. Đọc cảm biến nhiệt độ & độ ẩm SHT3x qua I2C (GPIO 21, 22) có kiểm tra CRC-8.
 *  2. Hỗ trợ cảm biến bụi PMS5003 (khi chưa có phần cứng trả về null).
 *  3. Đóng gói JSON theo chuẩn Schema M0/M1 (cJSON).
 *  4. TÍNH NĂNG TỰ KẾT NỐI LẠI (AUTO-RECONNECT):
 *     - Tự động phát hiện mất mạng Wi-Fi và kết nối lại ngầm không chặn CPU.
 *     - Khi mất mạng, cảm biến SHT3x vẫn tiếp tục đọc bình thường.
 *     - Hỗ trợ nút BOOT (GPIO 0) trên board để giả lập ngắt/kết nối mạng tức thì!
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
#include "nvs_flash.h"
#include "cJSON.h"

static const char *TAG = "ESP32_NODE";

// ==========================================
// CẤU HÌNH WI-FI & AUTO-RECONNECT
// ==========================================
#define WIFI_SSID               "Home Cofee"
#define WIFI_PASS               "hihomies"

#define WIFI_CONNECTED_BIT      BIT0
static EventGroupHandle_t s_wifi_event_group;
static int s_retry_count = 0;
static bool s_manual_disconnect_simulation = false;

// Nút bấm BOOT (GPIO 0) trên ESP32 để giả lập ngắt kết nối
#define BOOT_BUTTON_GPIO        GPIO_NUM_0

// ==========================================
// CẤU HÌNH ĐỊNH DANH VÀ GIAO THỨC (SCHEMA M0/M1)
// ==========================================
#define SCHEMA_VERSION          1
#define NODE_ID                 "esp32_01"
#define TELEMETRY_INTERVAL_MS   5000UL // Cập nhật mỗi 5 giây

// ==========================================
// CẤU HÌNH PHẦN CỨNG (GPIO)
// ==========================================
// I2C cho SHT3x
#define I2C_MASTER_SDA_IO       21
#define I2C_MASTER_SCL_IO       22
#define I2C_MASTER_NUM          I2C_NUM_0
#define I2C_MASTER_FREQ_HZ      100000
#define SHT31_SENSOR_ADDR       0x44

// UART2 cho PMS5003
#define PMS_UART_NUM            UART_NUM_2
#define PMS_RX_PIN              16
#define PMS_TX_PIN              17
#define PMS_BAUD_RATE           9600
#define PMS_BUF_SIZE            1024

#ifndef UART_SCLK_DEFAULT
#define UART_SCLK_DEFAULT UART_SCLK_APB
#endif

// Dữ liệu cảm biến
typedef struct {
    uint16_t pm1_0_atm;
    uint16_t pm2_5_atm;
    uint16_t pm10_atm;
    bool is_valid;
} pms5003_data_t;

static pms5003_data_t g_pms_data = {0, 0, 0, false};
static uint32_t g_sequence_num = 1;

// ==========================================
// 1. TẦNG WI-FI VÀ CƠ CHẾ AUTO-RECONNECT
// ==========================================

static void wifi_event_handler(void* arg, esp_event_base_t event_base,
                               int32_t event_id, void* event_data) {
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        ESP_LOGI(TAG, "[WiFi] Đang bắt đầu kết nối tới AP '%s'...", WIFI_SSID);
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_CONNECTED) {
        ESP_LOGI(TAG, "[WiFi] Đã bắt được sóng AP '%s', đang xin cấp địa chỉ IP...", WIFI_SSID);
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
        s_retry_count++;
        ESP_LOGW(TAG, "--------------------------------------------------------");
        ESP_LOGW(TAG, "[WiFi] ⚠️ MẤT KẾT NỐI WI-FI! (Sự kiện: STA_DISCONNECTED)");
        ESP_LOGW(TAG, "[WiFi] 🔄 ĐANG TỰ ĐỘNG THỬ KẾT NỐI LẠI NGẦM (Lần thử: %d)...", s_retry_count);
        ESP_LOGW(TAG, "--------------------------------------------------------");

        if (!s_manual_disconnect_simulation) {
            vTaskDelay(pdMS_TO_TICKS(2000)); // Nghỉ 2 giây rồi thử kết nối lại
            esp_wifi_connect();
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t* event = (ip_event_got_ip_t*) event_data;
        ESP_LOGI(TAG, "========================================================");
        ESP_LOGI(TAG, "[WiFi] ✅ ĐÃ KẾT NỐI THÀNH CÔNG! IP: " IPSTR, IP2STR(&event->ip_info.ip));
        ESP_LOGI(TAG, "========================================================");
        s_retry_count = 0;
        xEventGroupSetBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
    }
}

static void wifi_init_sta(void) {
    s_wifi_event_group = xEventGroupCreate();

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

    ESP_LOGI(TAG, "[WiFi] Khởi tạo trạm Wi-Fi hoàn tất.");
}

// Task lắng nghe nút BOOT (GPIO 0) để người dùng giả lập ngắt/kết nối mạng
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
        // Nút BOOT tích cực mức thấp (nhấn = 0)
        if (gpio_get_level(BOOT_BUTTON_GPIO) == 0) {
            vTaskDelay(pdMS_TO_TICKS(50)); // Chống rung phím
            if (gpio_get_level(BOOT_BUTTON_GPIO) == 0) {
                s_manual_disconnect_simulation = !s_manual_disconnect_simulation;
                if (s_manual_disconnect_simulation) {
                    printf("\n>>> [DEMO] BẠN VỪA NHẤN NÚT BOOT: GIẢ LẬP NGẮT KẾT NỐI WI-FI! <<<\n");
                    esp_wifi_disconnect();
                } else {
                    printf("\n>>> [DEMO] BẠN VỪA NHẤN NÚT BOOT: KÍCH HOẠT PHỤC HỒI KẾT NỐI WI-FI! <<<\n");
                    esp_wifi_connect();
                }
                // Đợi nhả nút
                while (gpio_get_level(BOOT_BUTTON_GPIO) == 0) {
                    vTaskDelay(pdMS_TO_TICKS(100));
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

// ==========================================
// 2. DRIVER SHT3x (I2C)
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

// ==========================================
// 3. ĐÓNG GÓI BẢN TIN JSON CHUẨN M0/M1
// ==========================================

static void get_iso8601_timestamp(char *buffer, size_t max_len) {
    time_t now;
    time(&now);
    struct tm timeinfo;
    gmtime_r(&now, &timeinfo);

    if (now > 100000) {
        strftime(buffer, max_len, "%Y-%m-%dT%H:%M:%SZ", &timeinfo);
    } else {
        uint32_t sec = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS / 1000);
        snprintf(buffer, max_len, "2026-11-13T11:%02lu:%02luZ", (sec / 60) % 60, sec % 60);
    }
}

static char* build_telemetry_json(float temp, float humi, bool sht_ok, pms5003_data_t *pms) {
    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "schema_version", SCHEMA_VERSION);
    cJSON_AddStringToObject(root, "node_id", NODE_ID);

    char msg_id[32];
    snprintf(msg_id, sizeof(msg_id), "%s-%06lu", NODE_ID, g_sequence_num++);
    cJSON_AddStringToObject(root, "message_id", msg_id);

    char ts[32];
    get_iso8601_timestamp(ts, sizeof(ts));
    cJSON_AddStringToObject(root, "timestamp", ts);

    cJSON *sensors = cJSON_CreateObject();
    if (sht_ok) {
        cJSON_AddNumberToObject(sensors, "temperature_c", (double)((int)(temp * 100 + 0.5)) / 100.0);
        cJSON_AddNumberToObject(sensors, "humidity_pct", (double)((int)(humi * 100 + 0.5)) / 100.0);
    } else {
        cJSON_AddNullToObject(sensors, "temperature_c");
        cJSON_AddNullToObject(sensors, "humidity_pct");
    }

    if (pms->is_valid) {
        cJSON_AddNumberToObject(sensors, "pm25_ug_m3", (double)pms->pm2_5_atm);
    } else {
        cJSON_AddNullToObject(sensors, "pm25_ug_m3");
    }

    cJSON_AddNullToObject(sensors, "co2_ppm");
    cJSON_AddItemToObject(root, "sensors", sensors);

    char *json_str = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return json_str;
}

// ==========================================
// 4. TASK GIÁM SÁT CẢM BIẾN & TRUYỀN DỮ LIỆU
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

            EventBits_t bits = xEventGroupGetBits(s_wifi_event_group);
            bool is_wifi_connected = (bits & WIFI_CONNECTED_BIT) != 0;

            printf("\n==================================================\n");
            printf("  CE201 - NODE TELEMETRY & AUTO-RECONNECT DEMO\n");
            printf("==================================================\n");
            if (sht_ok) {
                printf("[SHT3x]   Nhiệt độ : %.2f °C | Độ ẩm : %.2f %%\n", temperature, humidity);
            } else {
                printf("[SHT3x]   [CẢNH BÁO] Không đọc được cảm biến SHT3x!\n");
            }

            printf("[PMS5003] Chưa lắp đặt phần cứng (pm25_ug_m3: null)\n");

            // Kiểm tra trạng thái mạng
            if (is_wifi_connected) {
                printf("[STATUS]  ✅ MẠNG WI-FI: ĐÃ KẾT NỐI (Sẵn sàng truyền tới Gateway)\n");
            } else {
                printf("[STATUS]  ⚠️ MẠNG WI-FI: MẤT KẾT NỐI! (Đang tự kết nối lại ngầm, CPU không bị treo)\n");
            }

            char *json_payload = build_telemetry_json(temperature, humidity, sht_ok, &g_pms_data);
            if (json_payload != NULL) {
                printf("[JSON]    Payload (%d bytes): %s\n", (int)strlen(json_payload), json_payload);
                free(json_payload);
            }
            printf("==================================================\n");
        }

        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

// ==========================================
// 5. MAIN ENTRY POINT
// ==========================================

void app_main(void) {
    ESP_LOGI(TAG, "Khởi động Node ESP32 - Phan Xuân Hoàng (MSSV: 24520566) - Nhóm N06");

    // 1. Khởi tạo NVS Flash (bắt buộc để lưu cấu hình Wi-Fi trong ESP-IDF)
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    // 2. Khởi tạo I2C cho SHT3x
    ESP_ERROR_CHECK(i2c_master_init());
    ESP_LOGI(TAG, "[I2C] Đã mở cổng I2C cho SHT3x (GPIO 21, 22)");

    // 3. Khởi tạo Wi-Fi với cơ chế Auto-Reconnect
    wifi_init_sta();

    // 4. Tạo task giám sát nút BOOT (GPIO 0) để hỗ trợ giả lập ngắt kết nối
    xTaskCreate(button_monitor_task, "button_task", 2048, NULL, 4, NULL);

    // 5. Tạo task đọc cảm biến và đóng gói JSON định kỳ
    xTaskCreate(sensor_telemetry_task, "telemetry_task", 4096, NULL, 5, NULL);
}
