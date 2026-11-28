# BÁO CÁO TIẾN ĐỘ THỰC HIỆN MỐC M3 – NHÓM N06
**Đề tài**: Xây dựng mạng node thu thập dữ liệu môi trường trên nền tảng nhúng Linux i.MX6 (MYIR) truyền về nền tảng IoT  
**Môn học**: Đồ án 1 (CE201) – Khoa Kỹ thuật Máy tính, Trường ĐH Công nghệ Thông tin (ĐHQG-HCM)  
**Nhóm thực hiện**: N06  
**Thành viên**:
- **Phan Xuân Hoàng** – MSSV: **24520566** (Phụ trách Firmware Node ESP32)
- **Mai Thế Hùng** – MSSV: **24520598** (Phụ trách Gateway Linux i.MX6)

**Mốc báo cáo**: Mốc M3 (Hạn nộp: 30/11/2026)  

---

## 1. MỤC TIÊU TRIỂN KHAI TẠI MỐC M3

Tại Mốc M3, nhóm N06 tập trung đưa các thành phần phần mềm đã thiết kế từ giai đoạn M2 sang vận hành và kiểm chứng thực tế trên phần cứng thật:
- **Phía Node ESP32 (Phan Xuân Hoàng)**: Chuẩn hóa dự án theo **ESP-IDF v5.5** thuần C/FreeRTOS; hoàn thiện đọc cảm biến **SHT3x** (I²C, kiểm tra CRC-8); đóng gói bản tin JSON chuẩn Schema M0/M1 bằng `cJSON`; hiện thực tính năng **tự kết nối lại Wi-Fi (Auto-Reconnect)** không chặn kèm giả lập sự cố bằng nút nhấn phần cứng; nạp và kiểm chứng trên **02 board ESP32** thật.
- **Phía Gateway Linux i.MX6 (Mai Thế Hùng)**: Cấu hình `forwarder.py` kết nối **ThingsBoard** thật qua MQTT QoS 1; triển khai dịch vụ nền `systemd` (`mys6ulx-gateway.service`) lên board **MYIR MYS-6ULX-IND** thật; kiểm thử cơ chế **Store-and-Forward** trên bộ nhớ thật khi mất kết nối Internet.

---

## 2. PHẦN 1: FIRMWARE NODE CẢM BIẾN ESP32 (PHAN XUÂN HOÀNG)

### 2.1. Tổ chức cấu trúc dự án chuẩn ESP-IDF v5.5
Dự án được tổ chức theo cấu trúc component chuẩn của **ESP-IDF v5.5** để biên dịch trực tiếp bằng công cụ `idf.py`:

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

Trong [`main/CMakeLists.txt`](file:///home/phan-hoang/do_an_1/firmware_esp32/main/CMakeLists.txt), component `main` khai báo đầy đủ các thành phần lõi của ESP-IDF: `esp_wifi`, `nvs_flash`, `esp_event`, `esp_netif`, `driver` và `json`.

### 2.2. Module đọc cảm biến SHT3x (I²C) và chuẩn bị giao tiếp PMS5003 (UART)
- **Cảm biến nhiệt độ – độ ẩm SHT3x (`driver/i2c.h`)**:
  - Sử dụng bộ điều khiển `I2C_NUM_0` ở chế độ Master, chân **SDA → GPIO 21**, **SCL → GPIO 22** (bật điện trở kéo lên nội `GPIO_PULLUP_ENABLE`), tốc độ xung nhịp `100 kHz`, địa chỉ thiết bị `0x44`.
  - Hàm `sht3x_read()` gửi lệnh đo Single-shot độ lặp lại cao (`0x2400`), chờ `20 ms` (`vTaskDelay`), đọc về 6 bytes dữ liệu thô gồm `[Temp_MSB, Temp_LSB, Temp_CRC, Humi_MSB, Humi_LSB, Humi_CRC]`.
  - **Kiểm tra CRC-8 (`sht3x_crc8`)**: Kiểm tra độc lập 2 byte nhiệt độ và 2 byte độ ẩm theo đa thức sinh `0x31` (giá trị khởi tạo `0xFF`). Nếu sai CRC, mẫu dữ liệu bị loại bỏ để không đưa giá trị nhiễu vào bản tin.
  - **Công thức quy đổi vật lý**:
    ```text
    Temperature (°C) = -45 + 175 × (raw_t / 65535)
    Humidity (%)     = 100 × (raw_h / 65535)
    ```
- **Cảm biến bụi PMS5003 & Cảm biến CO₂**:
  - Đã xây dựng sẵn cấu trúc phần mềm giải mã khung 32 bytes của PMS5003 qua `UART_NUM_2` (`GPIO 16` – RX2, `GPIO 17` – TX2, `9600 baud 8N1`, bắt header `0x42 0x4D` + Checksum 16-bit) trong [`src/main.c`](file:///home/phan-hoang/do_an_1/firmware_esp32/src/main.c).
  - Trong firmware chạy thực tế [`main/main.c`](file:///home/phan-hoang/do_an_1/firmware_esp32/main/main.c), do chưa có phần cứng PMS5003 và cảm biến CO₂, cấu trúc `g_pms_data.is_valid` giữ trạng thái `false` để xuất giá trị `null` cho `pm25_ug_m3` và `co2_ppm` theo đúng quy ước thiết kế (không dùng số `0` khi chưa gắn cảm biến).

### 2.3. Module đóng gói bản tin JSON chuẩn Schema M0/M1 (`cJSON`)
Hàm `build_telemetry_json()` sử dụng thư viện `cJSON` để tạo bản tin tương thích với bộ lọc `validator.py` phía Gateway:
- **`schema_version`**: `1`.
- **`node_id`**: `"esp32_01"` (có thể đổi thành `"esp32_02"` khi nạp cho board thứ hai).
- **`message_id`**: Sinh tự động tăng dần theo định dạng `<node_id>-<seq:06lu>` (ví dụ `esp32_01-000001`) phục vụ cơ chế chống trùng lặp dữ liệu (Deduplication) trên Gateway.
- **`timestamp`**: Chuỗi thời gian chuẩn ISO 8601 UTC (`YYYY-MM-DDTHH:MM:SSZ`).
- **`sensors`**: Chứa `temperature_c`, `humidity_pct` (làm tròn 2 chữ số thập phân từ SHT3x; trả `null` nếu đọc lỗi), `pm25_ug_m3: null`, và `co2_ppm: null`.

### 2.4. Module Wi-Fi Auto-Reconnect không chặn & Giả lập sự cố phần cứng
Cơ chế tự phục hồi kết nối mạng được triển khai theo mô hình hướng sự kiện (**Event-Driven**) trên FreeRTOS trong [`main/main.c`](file:///home/phan-hoang/do_an_1/firmware_esp32/main/main.c):

1. **Quản lý trạng thái bằng Event Group**:
   - Tạo `s_wifi_event_group` với bit cờ `WIFI_CONNECTED_BIT` (`BIT0`).
   - Task `sensor_telemetry_task` chạy định kỳ mỗi `5000 ms` bằng `xTaskGetTickCount()`, đọc trạng thái mạng qua `xEventGroupGetBits()` không chặn. Nhờ vậy, khi Wi-Fi đứt kết nối, ESP32 vẫn duy trì đọc cảm biến SHT3x và đóng gói dữ liệu đều đặn mà không treo CPU hay kích hoạt Watchdog Timer.
2. **Xử lý tự kết nối lại (`wifi_event_handler`)**:
   - Khi khởi động (`WIFI_EVENT_STA_START`): Tự động gọi `esp_wifi_connect()` kết nối tới AP cấu hình (`Home Cofee`, chuẩn `WIFI_AUTH_WPA2_PSK`).
   - Khi nhận được IP (`IP_EVENT_STA_GOT_IP`): Đặt lại biến đếm thử lại `s_retry_count = 0` và bật bit `WIFI_CONNECTED_BIT`.
   - Khi rớt kết nối (`WIFI_EVENT_STA_DISCONNECTED`): Xóa bit `WIFI_CONNECTED_BIT`, tăng `s_retry_count`, ghi log cảnh báo mất kết nối. Nếu không đang ở chế độ giả lập ngắt thủ công (`!s_manual_disconnect_simulation`), firmware chờ `2000 ms` rồi tự động gọi lại `esp_wifi_connect()` ngầm.
3. **Giả lập ngắt/kết nối bằng nút nhấn phần cứng (`button_monitor_task`)**:
   - Cấu hình nút **BOOT** (`GPIO_NUM_0`, kéo lên nội `GPIO_PULLUP_ENABLE`, chống rung `50 ms`).
   - Mỗi lần nhấn nút `BOOT`, hệ thống đảo trạng thái `s_manual_disconnect_simulation`: chủ động gọi `esp_wifi_disconnect()` để giả lập sự cố rớt mạng tại chỗ, và gọi lại `esp_wifi_connect()` ở lần nhấn tiếp theo để kiểm chứng quá trình tự kết nối lại.

### 2.5. Kết quả thực nghiệm & Thành quả đạt được trên phần cứng ESP32 thật
- **Biên dịch sạch trên ESP-IDF v5.5.6**:
  - Đã xử lý lỗi thiếu khai báo phụ thuộc `cJSON.h` bằng cách thêm `json` vào `REQUIRES` trong [`main/CMakeLists.txt`](file:///home/phan-hoang/do_an_1/firmware_esp32/main/CMakeLists.txt).
  - Sinh file nhị phân `build/firmware_esp32.bin` kích thước `0xca5e0` bytes (`828896` bytes chưa nén, còn trống `21%` phân vùng app).
- **Xử lý lỗi nạp Flash trên board ESP32 thứ hai**:
  - Khi nạp firmware cho board mới (`ESP32-D0WD-V3 revision v3.1`, MAC `a4:f0:0f:65:8e:f8`, Flash `4MB`) ở tốc độ mặc định `460800 baud`, gặp lỗi `A fatal error occurred: Unable to verify flash chip connection (No serial data received.)` kèm cảnh báo sai tần số thạch anh (`15.55MHz`).
  - **Khắc phục**: Cấp quyền cổng `/dev/ttyUSB0` trên Linux và cố định tốc độ nạp về **`115200 baud`** (`idf.py -p /dev/ttyUSB0 -b 115200 flash`). Quá trình nạp ghi đầy đủ bootloader (`26224` bytes), partition table (`3072` bytes) và firmware ứng dụng (`828896` bytes), xác thực `Hash of data verified` đạt `100%`.
- **Dùng chung mã nguồn cho 02 board ESP32**: Xác nhận cả board cũ và board mới dùng chung một bộ mã nguồn, cùng sơ đồ đấu dây I²C (`GPIO 21 / 22`); khi chạy đa node chỉ cần đổi `NODE_ID` (`esp32_01` / `esp32_02`).
- **Kết quả chạy thực tế cảm biến SHT3x, đóng gói JSON & Auto-Reconnect**:
  - Firmware kết nối thành công AP `Home Cofee`, nhận IP, đọc nhiệt độ/độ ẩm SHT3x định kỳ mỗi `5 giây` và đóng gói JSON chuẩn Schema M0/M1 (`pm25_ug_m3: null`, `co2_ppm: null`).
  - Khi nhấn nút `BOOT` (`GPIO 0`) giả lập ngắt kết nối Wi-Fi, `WIFI_EVENT_STA_DISCONNECTED` kích hoạt chính xác, tác vụ đọc SHT3x vẫn hoạt động bình thường không bị treo; khi kích hoạt lại, ESP32 tự động tái kết nối và nhận lại IP.
  - Cấu trúc đầu ra giám sát qua `idf.py monitor`:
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

---

## 3. PHẦN 2: GATEWAY LINUX i.MX6 & CLOUD THINGSBOARD (MAI THẾ HÙNG)

### 3.1. Kiến trúc dịch vụ Gateway trên nền tảng Linux i.MX6
Dịch vụ Gateway được đóng gói hướng module trong thư mục `gateway/`, tối ưu cho board nhúng **MYIR MYS-6ULX-IND (NXP i.MX 6ULL ARM Cortex-A7)**:
- **Kiểm tra & chuẩn hóa dữ liệu (`validator.py`)**: Xác thực schema JSON M0/M1 (`schema_version`, `node_id`, `message_id`, `timestamp` ISO 8601 UTC, `sensors`), chấp nhận giá trị `null` khi cảm biến chưa gắn hoặc lỗi, kiểm tra ngưỡng vật lý các đại lượng đo.
- **Lưu trữ SQLite tối ưu cho bộ nhớ Flash (`database.py`)**: Sử dụng `PRAGMA journal_mode = WAL;` và `PRAGMA synchronous = NORMAL;` để giảm hao mòn cell nhớ Flash/thẻ nhớ; khóa chống trùng lặp `message_id TEXT UNIQUE NOT NULL` (trả mã HTTP `200 duplicate_ignored` nếu node gửi lặp); chính sách xoay vòng dung lượng `max_records = 50,000` chỉ xóa bản ghi đã gửi thành công (`SENT`), bảo toàn bản ghi `PENDING`.
- **Tầng tiếp nhận (`ingestion_http.py` & `ingestion_mqtt.py`)**: Cung cấp HTTP REST Server đa luồng trên cổng `8080` (`POST /api/v1/telemetry`, `GET /api/v1/health`, `GET /api/v1/nodes`, `GET /api/v1/telemetry/recent`) và MQTT Local Subscriber lắng nghe topic nội bộ `devices/+/telemetry`.

### 3.2. Kết nối nền tảng ThingsBoard thật (`forwarder.py`)
Ở M2, luồng đẩy dữ liệu mới chạy với cloud giả lập (`mock_online`). Sang M3, `forwarder.py` được cấu hình kết nối MQTT client thật tới ThingsBoard:
- Xác thực bằng **device token**, đẩy bản tin theo định dạng key-value kèm timestamp (`{"ts": timestamp_ms, "values": {...}}`) qua **MQTT QoS 1**.
- Thông tin token thật được tách khỏi mã nguồn, lưu riêng trong tệp `config.json` không đưa lên Git để đảm bảo yêu cầu bảo mật đã nêu ở M1.
- **Thông số cấu hình thực tế trên ThingsBoard** *(Mai Thế Hùng cập nhật chi tiết)*:
  - Địa chỉ server ThingsBoard: `[Hùng điền: ví dụ thingsboard.cloud hoặc IP server tự dựng]`
  - Tên thiết bị & các key telemetry hiển thị (`temperature`, `humidity`, `pm25`): `[Hùng điền: tên device và danh sách key]`
  - Các widget đã cấu hình trên Dashboard: `[Hùng điền: mô tả widget / chèn ảnh chụp dashboard]`

### 3.3. Triển khai dịch vụ hệ thống trên board MYIR thật (`systemd`)
Dịch vụ Gateway được triển khai lên board **MYIR MYS-6ULX-IND** thông qua script `deploy_board.sh` và cài đặt chạy nền dưới dạng dịch vụ `systemd` (`mys6ulx-gateway.service`, cơ chế tự khởi động lại `Restart=always`, ghi log tập trung qua `journald`) bằng script `install_service.sh`.
- **Thông tin môi trường thực tế trên board MYIR** *(Mai Thế Hùng cập nhật chi tiết)*:
  - Phiên bản Python và thư viện trên image BSP của board: `[Hùng điền: phiên bản Python / thư viện]`
  - Thiết bị lưu trữ đang dùng (thẻ nhớ MicroSD hoặc eMMC) & kết quả tự khởi động cùng hệ điều hành: `[Hùng điền: kết quả boot & trạng thái systemctl status mys6ulx-gateway]`
  - Sự cố phát sinh khi triển khai lên board (nếu có): `[Hùng điền: mô tả sự cố và cách xử lý]`

### 3.4. Kết quả kiểm thử Gateway trên phần cứng thật
*(Mai Thế Hùng điền kết quả đo đạc thực tế trên board MYIR và ThingsBoard)*:

| Thử nghiệm | Cách thực hiện | Kết quả thực tế |
| :--- | :--- | :--- |
| **Chạy dịch vụ Gateway trên MYIR** | Khởi chạy `mys6ulx-gateway.service` trên board thật | `[Hùng điền: trạng thái active (running), uptime]` |
| **Đẩy dữ liệu lên ThingsBoard thật** | Forwarder gửi bản tin qua MQTT QoS 1 lên server ThingsBoard | `[Hùng điền: số bản tin gửi thành công, trạng thái SENT]` |
| **Ngắt Internet 30 phút (Store)** | Rút dây Internet của router trong 30 phút trong khi nhận telemetry | `[Hùng điền: số bản tin PENDING tích lũy trong SQLite, có mất bản tin không]` |
| **Nối lại Internet (Forward)** | Cắm lại dây mạng, Gateway tự gửi bù theo thứ tự FIFO | `[Hùng điền: số bản tin SENT, thời gian gửi bù xong, thứ tự trên ThingsBoard]` |
| **Chống trùng lặp bản tin** | Gửi lặp lại bản tin có cùng `message_id` | `[Hùng điền: phản hồi 200 duplicate_ignored, không thêm bản ghi]` |
| **Đo độ trễ đến Dashboard** | So sánh thời điểm gửi với thời điểm hiển thị trên ThingsBoard | `[Hùng điền: ? giây và phương pháp đo]` |

---

## 4. CÁC HẠN CHẾ TỒN ĐỌNG VÀ HƯỚNG HOÀN THIỆN TIẾP THEO

| Hạng mục | Hiện trạng thực tế của nhóm | Hướng xử lý tiếp theo |
| :--- | :--- | :--- |
| **Tích hợp truyền tin ESP32 → Gateway MYIR thật** | Firmware ESP32 đã hoàn thiện Wi-Fi Auto-Reconnect và tạo JSON chuẩn, Gateway đã có endpoint HTTP/MQTT, nhưng hai bên chưa ghép nối chạy thật qua mạng nội bộ. | Bổ sung `esp-mqtt` hoặc `esp_http_client` vào [`main/main.c`](file:///home/phan-hoang/do_an_1/firmware_esp32/main/main.c) trỏ về IP của board MYIR để chạy liên thông end-to-end. |
| **Chưa có phần cứng PMS5003 và CO₂** | Đã có sẵn code parser UART2 cho PMS5003 trong [`src/main.c`](file:///home/phan-hoang/do_an_1/firmware_esp32/src/main.c), chưa có module PMS5003 và cảm biến CO₂ thật nên `pm25_ug_m3` và `co2_ppm` vẫn gửi `null`. | Bổ sung phần cứng PMS5003 (`GPIO 16/17`, nguồn `5V`) và cảm biến CO₂ (SCD4x hoặc MH-Z19B) trước đợt đo M4. |
| **Chưa chạy song song 02 node vật lý về Gateway** | Phía ESP32 đã có 02 board dùng chung mã nguồn, nhưng chưa kiểm thử chạy đồng thời cả 2 node đẩy dữ liệu vào board MYIR thật. | Nạp `NODE_ID` riêng (`esp32_01`, `esp32_02`) cho 2 board và chạy đồng thời khi tích hợp cùng Hùng. |
| **Bảo mật thông tin cấu hình & truyền tải** | SSID/Password Wi-Fi thử nghiệm đang khai báo trong `main/main.c`; chưa bật TLS giữa node và Gateway. | Chuyển thông số Wi-Fi và IP Gateway sang `Kconfig` (`menuconfig`) trên ESP32; đánh giá bổ sung TLS ở giai đoạn sau. |
| **Đo kiểm dài hạn 24 giờ** | Chưa thực hiện bài test chạy liên tục 24 giờ và tổng hợp tỉ lệ bản tin đạt ≥ 99%. | Thực hiện trong Tuần 11 phục vụ báo cáo thực nghiệm Mốc M4. |

---

## 5. QUẢN LÝ MÃ NGUỒN GITHUB & VIDEO DEMO M3

- **Repository Firmware ESP32 (Phan Xuân Hoàng)**: [`https://github.com/PhanHoang2911/-Iot-ESP32-Sensor-Node`](https://github.com/PhanHoang2911/-Iot-ESP32-Sensor-Node)
  - Các commit đã ghi nhận trên nhánh `main`:
    * `6576d5f` – `feat(esp32): hoàn thành firmware mốc M2 đo SHT3x, chuẩn hóa JSON Schema M0/M1 và báo cáo tiến độ`
    * `9a6867d` – `docs: bổ sung README.md chuẩn hóa cho repository GitHub của Phan Xuân Hoàng`
    * `77e68c9` – `build: cấu hình component main chuẩn ESP-IDF v5.5 và biên dịch thành công binary`
    * `cf0d37f` – `feat(wifi): hoàn thiện tính năng auto-reconnect Wi-Fi và hỗ trợ nút BOOT giả lập ngắt mạng`
- **Repository Gateway Linux (Mai Thế Hùng)**: [`https://github.com/Hung546/Iot-Linux-Gateway`](https://github.com/Hung546/Iot-Linux-Gateway)
  - Commit Mốc M3: `[Hùng điền: commit hash và message M3 phần Gateway]`
- **Video Demo Mốc M3**: `[Điền link video demo của nhóm sau khi quay xong]`

---

## TÀI LIỆU THAM KHẢO
[1] Espressif Systems, *ESP-IDF Programming Guide (v5.5) – Wi-Fi Driver & Event Loop Library*. [Online]. Available: https://docs.espressif.com/projects/esp-idf/en/v5.5/esp32/api-reference/network/esp_wifi.html  
[2] Espressif Systems, *ESP-IDF Programming Guide (v5.5) – Inter-Integrated Circuit (I2C) & UART Drivers*. [Online]. Available: https://docs.espressif.com/projects/esp-idf/en/v5.5/esp32/api-reference/peripherals/  
[3] Sensirion AG, *Datasheet SHT3x-DIS – Humidity and Temperature Sensor*. [Online]. Available: https://sensirion.com/products/catalog/SHT31-DIS-B/  
[4] ThingsBoard, *Telemetry – MQTT API*. [Online]. Available: https://thingsboard.io/docs/reference/mqtt-api/telemetry/  
[5] SQLite, *Write-Ahead Logging (WAL) & Transaction Documentation*. [Online]. Available: https://www.sqlite.org/wal.html
