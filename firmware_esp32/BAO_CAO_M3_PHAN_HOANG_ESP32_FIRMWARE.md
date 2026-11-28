# BÁO CÁO TIẾN ĐỘ THỰC HIỆN MỐC M3 – PHẦN FIRMWARE NODE CẢM BIẾN ESP32
**Đề tài**: Xây dựng mạng node thu thập dữ liệu môi trường trên nền tảng nhúng Linux i.MX6 (MYIR) truyền về nền tảng IoT  
**Môn học**: Đồ án 1 (CE201) – Khoa Kỹ thuật Máy tính, Trường ĐH Công nghệ Thông tin (ĐHQG-HCM)  
**Sinh viên thực hiện**: **Phan Xuân Hoàng** – MSSV: **24520566**  
**Nhóm**: N06  
**Mốc báo cáo**: Mốc M3 (Hạn nộp: 30/11/2026)  

---

## 1. MỤC TIÊU TRIỂN KHAI PHẦN FIRMWARE ESP32 TẠI MỐC M3

Trong giai đoạn Mốc M3, phần Firmware Node ESP32 tập trung hoàn thiện hạ tầng chạy thực tế trên phần cứng thật với các mục tiêu trọng tâm:
- Chuyển đổi toàn bộ mã nguồn từ khung thử nghiệm sang cấu trúc chuẩn **ESP-IDF v5.5** thuần C kết hợp hệ điều hành thời gian thực **FreeRTOS**.
- Hoàn thiện module đọc cảm biến nhiệt độ – độ ẩm **SHT3x** qua giao tiếp I²C phần cứng có kiểm tra toàn vẹn **CRC-8**.
- Đóng gói bản tin JSON chuẩn hóa bằng thư viện `cJSON` theo đúng Schema đã thống nhất với phần Gateway Linux (M0/M1), xử lý các cảm biến chưa lắp đặt bằng giá trị `null`.
- Hiện thực và kiểm thử thành công cơ chế **tự kết nối lại Wi-Fi (Auto-Reconnect)** không chặn, kết hợp giả lập sự cố ngắt/phục hồi mạng bằng nút nhấn phần cứng trên kit ESP32.
- Biên dịch, xử lý lỗi giao tiếp nạp Flash và triển khai thành công firmware dùng chung cho **02 board ESP32** thật.

---

## 2. THIẾT KẾ VÀ HIỆN THỰC CÁC MODULE FIRMWARE

### 2.1. Tổ chức cấu trúc dự án chuẩn ESP-IDF v5.5
Dự án được tổ chức theo cấu trúc component chuẩn của **ESP-IDF v5.5** để biên dịch bằng công cụ `idf.py`:

```text
firmware_esp32/
├── CMakeLists.txt           # File cấu hình CMake tổng (project firmware_esp32)
├── sdkconfig                # Cấu hình hệ thống ESP-IDF v5.5 cho chip esp32
├── main/
│   ├── CMakeLists.txt       # Khai báo component main và các thư viện phụ thuộc
│   └── main.c               # Firmware chính (FreeRTOS tasks, Wi-Fi, SHT3x, cJSON)
└── src/
    ├── CMakeLists.txt
    └── main.c               # Mã nguồn thử nghiệm cảm biến (chứa sẵn parser UART2 cho PMS5003)
```

Trong [`main/CMakeLists.txt`](file:///home/phan-hoang/do_an_1/firmware_esp32/main/CMakeLists.txt), component `main` được khai báo đầy đủ các thành phần lõi của ESP-IDF: `esp_wifi`, `nvs_flash`, `esp_event`, `esp_netif`, `driver` và `json`.

### 2.2. Module đọc cảm biến SHT3x (I²C) và chuẩn bị giao tiếp PMS5003 (UART)
- **Cảm biến nhiệt độ – độ ẩm SHT3x (`driver/i2c.h`)**:
  - Sử dụng bộ điều khiển `I2C_NUM_0` ở chế độ Master, chân **SDA → GPIO 21**, **SCL → GPIO 22** (bật điện trở kéo lên nội `GPIO_PULLUP_ENABLE`), tốc độ xung nhịp `100 kHz`, địa chỉ thiết bị `0x44`.
  - Hàm `sht3x_read()` gửi lệnh đo Single-shot độ lặp lại cao (`0x2400`), chờ `20 ms` (`vTaskDelay`), đọc về 6 bytes dữ liệu thô gồm `[Temp_MSB, Temp_LSB, Temp_CRC, Humi_MSB, Humi_LSB, Humi_CRC]`.
  - **Kiểm tra CRC-8 (`sht3x_crc8`)**: Kiểm tra độc lập 2 byte nhiệt độ và 2 byte độ ẩm theo đa thức sinh `0x31` (giá trị khởi tạo `0xFF`). Nếu sai CRC, mẫu dữ liệu bị loại bỏ ngay để không đưa giá trị nhiễu vào bản tin.
  - **Công thức quy đổi vật lý**:
    ```text
    Temperature (°C) = -45 + 175 × (raw_t / 65535)
    Humidity (%)     = 100 × (raw_h / 65535)
    ```
- **Cảm biến bụi PMS5003 & Cảm biến CO₂**:
  - Đã xây dựng sẵn cấu trúc phần mềm giải mã khung 32 bytes của PMS5003 qua `UART_NUM_2` (`GPIO 16` – RX2, `GPIO 17` – TX2, `9600 baud 8N1`, bắt header `0x42 0x4D` + Checksum 16-bit) trong [`src/main.c`](file:///home/phan-hoang/do_an_1/firmware_esp32/src/main.c).
  - Trong firmware chạy thực tế [`main/main.c`](file:///home/phan-hoang/do_an_1/firmware_esp32/main/main.c), do chưa có phần cứng PMS5003 và cảm biến CO₂, cấu trúc `g_pms_data.is_valid` giữ trạng thái `false` để xuất giá trị `null` cho `pm25_ug_m3` và `co2_ppm` theo đúng quy ước thiết kế.

### 2.3. Module đóng gói bản tin JSON chuẩn Schema M0/M1 (`cJSON`)
Hàm `build_telemetry_json()` sử dụng thư viện `cJSON` để tạo bản tin tương thích hoàn toàn với bộ lọc `validator.py` phía Gateway:
- **`schema_version`**: `1`.
- **`node_id`**: `"esp32_01"` (có thể đổi thành `"esp32_02"` khi nạp cho board thứ hai).
- **`message_id`**: Sinh tự động tăng dần theo định dạng `<node_id>-<seq:06lu>` (ví dụ `esp32_01-000001`) phục vụ cơ chế chống trùng lặp dữ liệu (Deduplication) trên Gateway.
- **`timestamp`**: Chuỗi thời gian chuẩn ISO 8601 UTC (`YYYY-MM-DDTHH:MM:SSZ`).
- **`sensors`**: Chứa `temperature_c`, `humidity_pct` (làm tròn 2 chữ số thập phân từ SHT3x; trả `null` nếu đọc lỗi), `pm25_ug_m3: null`, và `co2_ppm: null`.

### 2.4. Module Wi-Fi Auto-Reconnect không chặn & Giả lập sự cố phần cứng
Cơ chế tự phục hồi kết nối mạng được triển khai theo mô hình hướng sự kiện (**Event-Driven**) trên FreeRTOS trong [`main/main.c`](file:///home/phan-hoang/do_an_1/firmware_esp32/main/main.c):

1. **Quản lý trạng thái bằng Event Group**:
   - Tạo `s_wifi_event_group` với bit cờ `WIFI_CONNECTED_BIT` (`BIT0`).
   - Task `sensor_telemetry_task` chạy định kỳ mỗi `5000 ms` bằng `xTaskGetTickCount()`, đọc trạng thái mạng qua `xEventGroupGetBits()` mà không bị chặn. Nhờ vậy, khi Wi-Fi đứt kết nối, ESP32 vẫn duy trì đọc cảm biến SHT3x và đóng gói dữ liệu đều đặn mà không treo CPU hay kích hoạt Watchdog Timer.
2. **Xử lý tự kết nối lại (`wifi_event_handler`)**:
   - Khi khởi động (`WIFI_EVENT_STA_START`): Tự động gọi `esp_wifi_connect()` kết nối tới điểm phát sóng (`Home Cofee`, chuẩn `WIFI_AUTH_WPA2_PSK`).
   - Khi nhận được IP (`IP_EVENT_STA_GOT_IP`): Đặt lại biến đếm thử lại `s_retry_count = 0` và bật bit `WIFI_CONNECTED_BIT`.
   - Khi rớt kết nối (`WIFI_EVENT_STA_DISCONNECTED`): Xóa bit `WIFI_CONNECTED_BIT`, tăng `s_retry_count`, ghi log cảnh báo mất kết nối. Nếu không đang ở chế độ giả lập ngắt thủ công (`!s_manual_disconnect_simulation`), firmware chờ `2000 ms` rồi tự động gọi lại `esp_wifi_connect()` ngầm.
3. **Giả lập ngắt/kết nối bằng nút nhấn phần cứng (`button_monitor_task`)**:
   - Cấu hình nút **BOOT** (`GPIO_NUM_0`, kéo lên nội `GPIO_PULLUP_ENABLE`, chống rung `50 ms`).
   - Mỗi lần nhấn nút `BOOT`, hệ thống đảo trạng thái `s_manual_disconnect_simulation`: chủ động gọi `esp_wifi_disconnect()` để giả lập sự cố rớt mạng tại chỗ, và gọi lại `esp_wifi_connect()` ở lần nhấn tiếp theo để kiểm chứng quá trình tự kết nối lại.

---

## 3. KẾT QUẢ THỰC NGHIỆM & THÀNH QUẢ ĐẠT ĐƯỢC

### 3.1. Biên dịch, xử lý lỗi phần cứng và nạp thành công trên board ESP32 thật
- **Biên dịch bằng ESP-IDF v5.5.6**:
  - Đã giải quyết lỗi thiếu khai báo phụ thuộc `cJSON.h` bằng cách bổ sung `json` vào danh sách `REQUIRES` trong [`main/CMakeLists.txt`](file:///home/phan-hoang/do_an_1/firmware_esp32/main/CMakeLists.txt).
  - Quá trình biên dịch hoàn tất không lỗi, sinh ra file nhị phân `build/firmware_esp32.bin` với kích thước `0xca5e0` bytes (`828896` bytes chưa nén, còn trống `21%` phân vùng app mặc định).
- **Xử lý lỗi nạp Flash trên board ESP32 thứ hai**:
  - Khi thực hiện nạp firmware lần đầu cho board mới (`ESP32-D0WD-V3 revision v3.1`, MAC `a4:f0:0f:65:8e:f8`, Flash `4MB`) ở tốc độ mặc định `460800 baud`, mạch gặp lỗi mất đồng bộ serial (`A fatal error occurred: Unable to verify flash chip connection (No serial data received.)` kèm cảnh báo sai tần số thạch anh `15.55MHz`).
  - **Giải pháp đã kiểm chứng**: Cấp quyền truy cập cổng `/dev/ttyUSB0` trên Linux và cố định tốc độ nạp về **`115200 baud`** (`idf.py -p /dev/ttyUSB0 -b 115200 flash`). Kết quả nhận diện chuẩn thạch anh `40MHz`, ghi thành công `26224` bytes bootloader (`0x1000`), `3072` bytes partition table (`0x8000`) và `828896` bytes firmware ứng dụng (`0x10000`), kiểm tra `Hash of data verified` đạt `100%`.
- **Dùng chung mã nguồn cho 02 board ESP32**:
  - Đã xác nhận cả board ESP32 cũ và board ESP32 mới đều sử dụng chung một bộ mã nguồn, cùng sơ đồ đấu dây I²C (`GPIO 21 / 22`); khi triển khai 2 node chỉ cần thay đổi macro `NODE_ID` (`esp32_01` / `esp32_02`).

### 3.2. Kết quả chạy thực tế cảm biến SHT3x, đóng gói JSON và Auto-Reconnect
Khi cấp nguồn và mở giám sát `idf.py -p /dev/ttyUSB0 monitor`, firmware thực thi đồng thời các tác vụ theo đúng thiết kế:
1. **Đọc SHT3x & đóng gói JSON**: Cứ mỗi `5 giây`, `sensor_telemetry_task` đọc thành công giá trị nhiệt độ và độ ẩm qua I²C với kiểm tra CRC-8, đồng thời in thông tin trạng thái và chuỗi JSON `cJSON` chuẩn Schema M0/M1 (ví dụ cấu trúc đầu ra thực tế của chương trình):
   ```text
   ==================================================
     CE201 - NODE TELEMETRY & AUTO-RECONNECT DEMO
   ==================================================
   [SHT3x]   Nhiệt độ : <giá trị đo> °C | Độ ẩm : <giá trị đo> %
   [PMS5003] Chưa lắp đặt phần cứng (pm25_ug_m3: null)
   [STATUS]  ✅ MẠNG WI-FI: ĐÃ KẾT NỐI (Sẵn sàng truyền tới Gateway)
   [JSON]    Payload (... bytes): {"schema_version":1,"node_id":"esp32_01","message_id":"esp32_01-000001","timestamp":"2026-11-13T11:00:05Z","sensors":{"temperature_c":...,"humidity_pct":...,"pm25_ug_m3":null,"co2_ppm":null}}
   ==================================================
   ```
2. **Kiểm chứng Auto-Reconnect Wi-Fi**:
   - ESP32 tự động kết nối vào Wi-Fi AP cấu hình (`Home Cofee`) và bật `WIFI_CONNECTED_BIT` ngay khi nhận được IP (`IP_EVENT_STA_GOT_IP`).
   - Khi nhấn nút **BOOT (`GPIO 0`)** trên board để ngắt Wi-Fi, hệ thống lập tức phát hiện `WIFI_EVENT_STA_DISCONNECTED`, chuyển trạng thái sang mất kết nối nhưng vẫn tiếp tục đọc SHT3x đều đặn mỗi 5 giây không bị treo.
   - Khi kích hoạt phục hồi kết nối, firmware tự động gọi `esp_wifi_connect()`, nhận lại địa chỉ IP và khôi phục trạng thái sẵn sàng truyền tin.

---

## 4. CÁC HẠN CHẾ TỒN ĐỌNG VÀ HƯỚNG HOÀN THIỆN TIẾP THEO

| Hạng mục tồn đọng | Hiện trạng thực tế | Hướng giải quyết tiếp theo |
| :--- | :--- | :--- |
| **Chưa có phần cứng PMS5003 và CO₂** | Đã có code driver UART2 cho PMS5003 trong [`src/main.c`](file:///home/phan-hoang/do_an_1/firmware_esp32/src/main.c), nhưng chưa có linh kiện thật nên `pm25_ug_m3` và `co2_ppm` vẫn xuất `null`. | Bổ sung module PMS5003 (`GPIO 16/17`, nguồn `5V`) và cảm biến CO₂ (SCD4x hoặc MH-Z19B) để đo dữ liệu thực tế. |
| **Chưa tích hợp gửi tin trực tiếp tới Gateway MYIR** | `main/main.c` mới hoàn thiện đến tầng kết nối Wi-Fi Auto-Reconnect và xuất bản tin JSON ra cổng Serial. | Tích hợp thư viện `esp-mqtt` hoặc `esp_http_client` để gửi bản tin JSON trực tiếp tới IP/Port của Gateway i.MX6 khi `WIFI_CONNECTED_BIT` bật. |
| **Chưa chạy song song 02 node vật lý về Gateway** | Đã có 02 board ESP32 dùng chung mã nguồn nhưng chưa ghép chạy đồng thời gửi về Gateway thật. | Nạp `NODE_ID` khác nhau (`esp32_01`, `esp32_02`) lên 2 board và chạy thử nghiệm liên thông cùng Gateway của Mai Thế Hùng. |
| **Cấu hình bảo mật thông tin Wi-Fi** | Thông tin SSID/Password đang khai báo trực tiếp bằng `#define` phục vụ thử nghiệm tại chỗ. | Đưa các thông số Wi-Fi và địa chỉ Gateway vào `Kconfig` (`menuconfig`) để không lưu thông tin nhạy cảm trên Git công khai. |

---

## 5. QUẢN LÝ MÃ NGUỒN GITHUB

- **Repository Firmware ESP32 (Phan Xuân Hoàng)**: [`https://github.com/PhanHoang2911/-Iot-ESP32-Sensor-Node`](https://github.com/PhanHoang2911/-Iot-ESP32-Sensor-Node)
- **Các commit đã ghi nhận trên nhánh `main`**:
  - `6576d5f` – `feat(esp32): hoàn thành firmware mốc M2 đo SHT3x, chuẩn hóa JSON Schema M0/M1 và báo cáo tiến độ`
  - `9a6867d` – `docs: bổ sung README.md chuẩn hóa cho repository GitHub của Phan Xuân Hoàng`
  - `77e68c9` – `build: cấu hình component main chuẩn ESP-IDF v5.5 và biên dịch thành công binary`
  - `cf0d37f` – `feat(wifi): hoàn thiện tính năng auto-reconnect Wi-Fi và hỗ trợ nút BOOT giả lập ngắt mạng`
