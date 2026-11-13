/**
 * @file main.c
 * @brief ESP-IDF Firmware for ESP32 Sensor Node (CE201 - Nhóm N06)
 *
 * Sinh viên phụ trách: Phan Xuân Hoàng (MSSV: 24520566)
 * Đề tài: Xây dựng mạng node thu thập dữ liệu môi trường trên nền tảng nhúng Linux i.MX6 (MYIR)
 *
 * Các thành phần:
 *  - Cảm biến SHT3x (I2C):  GPIO 21 (SDA), GPIO 22 (SCL), Địa chỉ 0x44, kiểm tra CRC-8.
 *  - Cảm biến PMS5003 (UART): GPIO 16 (RX2), GPIO 17 (TX2), Baud 9600, FSM Stream Parser & Checksum.
 *  - Chuẩn hóa gói tin JSON Schema M0/M1:
 *      {
 *        "schema_version": 1,
 *        "node_id": "esp32_01",
 *        "message_id": "esp32_01-000001",
 *        "timestamp": "2026-11-09T07:20:00Z",
 *        "sensors": {
 *          "temperature_c": 28.35,
 *          "humidity_pct": 65.20,
 *          "pm25_ug_m3": 19.0,
 *          "co2_ppm": null
 *        }
 *      }
 */

#include <stdio.h>
#include <string.h>
#include <time.h>
#include <sys/time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2c.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_err.h"
#include "cJSON.h"

static const char *TAG = "ESP32_NODE";

// ==========================================
// CẤU HÌNH ĐỊNH DANH VÀ GIAO THỨC (SCHEMA M0/M1)
// ==========================================
#define SCHEMA_VERSION          1
#define NODE_ID                 "esp32_01"
#define TELEMETRY_INTERVAL_MS   10000UL // Chu kỳ 10 giây

// ==========================================
// CẤU HÌNH PHẦN CỨNG (GPIO)
// ==========================================
// I2C cho SHT3x
#define I2C_MASTER_SDA_IO       21
#define I2C_MASTER_SCL_IO       22
#define I2C_MASTER_NUM          I2C_NUM_0
#define I2C_MASTER_FREQ_HZ      100000
#define SHT31_SENSOR_ADDR       0x44   // Địa chỉ I2C mặc định

// UART2 cho PMS5003
#define PMS_UART_NUM            UART_NUM_2
#define PMS_RX_PIN              16     // PMS5003 TX -> GPIO 16 (RX2)
#define PMS_TX_PIN              17     // PMS5003 RX -> GPIO 17 (TX2)
#define PMS_BAUD_RATE           9600
#define PMS_BUF_SIZE            1024

#ifndef UART_SCLK_DEFAULT
#define UART_SCLK_DEFAULT UART_SCLK_APB
#endif

// ==========================================
// CẤU TRÚC DỮ LIỆU CẢM BIẾN
// ==========================================
typedef struct {
    uint16_t pm1_0_atm;   // ug/m3
    uint16_t pm2_5_atm;   // ug/m3
    uint16_t pm10_atm;    // ug/m3
    bool is_valid;
} pms5003_data_t;

static pms5003_data_t g_pms_data = {0, 0, 0, false};
static uint32_t g_sequence_num = 1;

// ==========================================
// 1. DRIVER SHT3x (I2C & CRC-8)
// ==========================================

/**
 * @brief Tính CRC-8 chuẩn Sensirion SHT3x (P(x) = x^8 + x^5 + x^4 + 1, Init: 0xFF)
 */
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

/**
 * @brief Khởi tạo I2C Master
 */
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

/**
 * @brief Gửi lệnh đọc và tính nhiệt độ, độ ẩm SHT3x
 */
static bool sht3x_read(float *temperature, float *humidity) {
    uint8_t cmd[2] = {0x24, 0x00}; // Lệnh đo Single-shot High Repeatability
    esp_err_t ret = i2c_master_write_to_device(I2C_MASTER_NUM, SHT31_SENSOR_ADDR,
                                              cmd, sizeof(cmd), pdMS_TO_TICKS(50));
    if (ret != ESP_OK) {
        return false;
    }

    vTaskDelay(pdMS_TO_TICKS(20)); // Thời gian đo tối đa 15ms

    uint8_t raw[6];
    ret = i2c_master_read_from_device(I2C_MASTER_NUM, SHT31_SENSOR_ADDR,
                                     raw, sizeof(raw), pdMS_TO_TICKS(50));
    if (ret != ESP_OK) {
        return false;
    }

    // Kiểm tra CRC-8 độc lập cho nhiệt độ và độ ẩm
    if (sht3x_crc8(&raw[0], 2) != raw[2] || sht3x_crc8(&raw[3], 2) != raw[5]) {
        ESP_LOGW(TAG, "[SHT3x] Lỗi kiểm tra CRC-8!");
        return false;
    }

    uint16_t raw_t = ((uint16_t)raw[0] << 8) | raw[1];
    uint16_t raw_h = ((uint16_t)raw[3] << 8) | raw[4];

    *temperature = -45.0f + 175.0f * ((float)raw_t / 65535.0f);
    *humidity    = 100.0f * ((float)raw_h / 65535.0f);

    return true;
}

// ==========================================
// 2. DRIVER PMS5003 (UART & CHECKSUM)
// ==========================================

static void pms5003_uart_init(void) {
    uart_config_t uart_config = {
        .baud_rate = PMS_BAUD_RATE,
        .data_bits = UART_DATA_8_BITS,
        .parity    = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_ERROR_CHECK(uart_param_config(PMS_UART_NUM, &uart_config));
    ESP_ERROR_CHECK(uart_set_pin(PMS_UART_NUM, PMS_TX_PIN, PMS_RX_PIN,
                                 UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(uart_driver_install(PMS_UART_NUM, PMS_BUF_SIZE, 0, 0, NULL, 0));
}

static void pms5003_process_stream(void) {
    static uint8_t buf[32];
    static uint8_t state = 0;
    static uint8_t count = 0;
    uint8_t byte_in;

    while (uart_read_bytes(PMS_UART_NUM, &byte_in, 1, 0) > 0) {
        switch (state) {
            case 0:
                if (byte_in == 0x42) { // 'B'
                    buf[0] = byte_in;
                    state = 1;
                }
                break;
            case 1:
                if (byte_in == 0x4D) { // 'M'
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
                        g_pms_data.pm1_0_atm = ((uint16_t)buf[10] << 8) | buf[11];
                        g_pms_data.pm2_5_atm = ((uint16_t)buf[12] << 8) | buf[13];
                        g_pms_data.pm10_atm  = ((uint16_t)buf[14] << 8) | buf[15];
                        g_pms_data.is_valid  = true;
                    }
                    state = 0;
                    count = 0;
                }
                break;
        }
    }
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
        // Fallback định dạng giả lập nếu chưa sync SNTP
        uint32_t sec = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS / 1000);
        snprintf(buffer, max_len, "2026-11-09T07:%02lu:%02luZ", (sec / 60) % 60, sec % 60);
    }
}

static char* build_telemetry_json(float temp, float humi, bool sht_ok, pms5003_data_t *pms) {
    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "schema_version", SCHEMA_VERSION);
    cJSON_AddStringToObject(root, "node_id", NODE_ID);

    // message_id phục vụ cơ chế Idempotency & Deduplication trên Gateway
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

    // CO2 đang ở trạng thái null (sẽ được tích hợp ở Mốc M3)
    cJSON_AddNullToObject(sensors, "co2_ppm");

    cJSON_AddItemToObject(root, "sensors", sensors);

    char *json_str = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return json_str;
}

// ==========================================
// 4. FREERTOS TASK QUẢN LÝ NODE
// ==========================================

static void sensor_telemetry_task(void *pvParameters) {
    TickType_t last_cycle = xTaskGetTickCount();

    while (1) {
        // Luôn luôn nhận byte từ PMS5003 vào bộ đệm ngắt
        pms5003_process_stream();

        TickType_t now = xTaskGetTickCount();
        if ((now - last_cycle) >= pdMS_TO_TICKS(TELEMETRY_INTERVAL_MS)) {
            last_cycle = now;

            float temperature = 0.0f;
            float humidity = 0.0f;
            bool sht_ok = sht3x_read(&temperature, &humidity);

            printf("\n==================================================\n");
            printf("  CE201 - NODE TELEMETRY ACQUISITION (MỐC M2)\n");
            printf("==================================================\n");
            if (sht_ok) {
                printf("[SHT3x]   Nhiệt độ : %.2f °C | Độ ẩm : %.2f %%\n", temperature, humidity);
            } else {
                printf("[SHT3x]   [CẢNH BÁO] Không đọc được cảm biến SHT3x!\n");
            }

            if (g_pms_data.is_valid) {
                printf("[PMS5003] PM1.0    : %u ug/m3 | PM2.5: %u ug/m3 | PM10: %u ug/m3\n",
                       g_pms_data.pm1_0_atm, g_pms_data.pm2_5_atm, g_pms_data.pm10_atm);
            } else {
                printf("[PMS5003] Chưa lắp đặt phần cứng (pm25_ug_m3: null)\n");
            }

            // Đóng gói bản tin JSON chuẩn M0/M1
            char *json_payload = build_telemetry_json(temperature, humidity, sht_ok, &g_pms_data);
            if (json_payload != NULL) {
                printf("[JSON]    Payload chuẩn M0/M1 (%d bytes):\n%s\n", (int)strlen(json_payload), json_payload);
                printf("[STATUS]  Sẵn sàng truyền tới Gateway i.MX6 (Topic: devices/%s/telemetry)\n", NODE_ID);
                free(json_payload);
            }
            printf("==================================================\n");
        }

        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

// ==========================================
// 5. MAIN ENTRY POINT
// ==========================================

void app_main(void) {
    ESP_LOGI(TAG, "Khởi động Node ESP32 - Phan Xuân Hoàng (MSSV: 24520566) - Nhóm N06");

    ESP_ERROR_CHECK(i2c_master_init());
    pms5003_uart_init();

    xTaskCreate(sensor_telemetry_task, "sensor_telemetry_task", 4096, NULL, 5, NULL);
}
