# BÁO CÁO TIẾN ĐỘ THỰC HIỆN MỐC M3 – NHÓM N06
**Đề tài**: Xây dựng mạng node thu thập dữ liệu môi trường trên nền tảng nhúng Linux i.MX6 (MYIR) truyền về nền tảng IoT  
**Môn học**: Đồ án 1 (CE201) – Khoa Kỹ thuật Máy tính, Trường ĐH Công nghệ Thông tin (ĐHQG-HCM)  
**Nhóm thực hiện**: N06  
**Thành viên**:
- **Phan Xuân Hoàng** – MSSV: **24520566** (Phụ trách Firmware Node ESP32)
- **Mai Thế Hùng** – MSSV: **24520598** (Phụ trách Gateway Linux i.MX6)

**Mốc báo cáo**: Mốc M3 (Hạn nộp: 30/11/2026)  

---

## 1. MỤC TIÊU & KẾT QUẢ TỔNG QUAN ĐẾN HẾT MỐC M3

Tại Mốc M3, nhóm N06 đã chuyển từ giai đoạn mô phỏng cục bộ (M2) sang vận hành và tích hợp **End-to-End trên phần cứng thật**:
- **Luồng dữ liệu đã thông suốt hoàn chỉnh**: `ESP32 thật (SHT30 thật) → Wi-Fi → MQTT Broker (broker.emqx.io:1883, topic UIT_N06/IoT/Linux/ESP/Gateway) → Gateway Linux (iMX6_Gateway) → Dashboard hiển thị thời gian thực`.
- **Phía Node ESP32 (Phan Xuân Hoàng)**: Chuẩn hóa dự án theo **ESP-IDF v5.5** thuần C/FreeRTOS; hoàn thiện đọc cảm biến nhiệt ẩm **SHT30** qua I²C có kiểm tra CRC-8; tích hợp **MQTT Client (`esp-mqtt`)** kết nối broker EMQX; đồng bộ giờ thực **UTC (`...Z`)** qua SNTP kết hợp dự phòng **HTTP Date header**; lưu bền vững bộ đếm `message_id` vào **NVS Flash**; hỗ trợ **Auto-Reconnect** cả Wi-Fi lẫn MQTT và dùng chung 1 mã nguồn cho cả 2 cấu hình Node (`NODE_PROFILE`).
- **Phía Gateway Linux i.MX6 & Cloud (Mai Thế Hùng)**: Triển khai dịch vụ Gateway nhận dữ liệu từ MQTT broker `broker.emqx.io` vào bộ lọc `validator.py` / SQLite WAL và chuyển tiếp lên nền tảng IoT Dashboard (`iMX6_Gateway ONLINE`), hiển thị đầy đủ 4 thông số nhiệt độ, độ ẩm, bụi PM2.5 và CO₂ theo thời gian thực.

---

## 2. PHẦN 1: FIRMWARE NODE CẢM BIẾN ESP32 (PHAN XUÂN HOÀNG)

### 2.1. Tổ chức cấu trúc dự án chuẩn ESP-IDF v5.5
Dự án được tổ chức theo cấu trúc component chuẩn của **ESP-IDF v5.5** biên dịch trực tiếp bằng công cụ `idf.py`:

```text
firmware_esp32/
├── CMakeLists.txt           # File cấu hình CMake tổng (project firmware_esp32)
├── sdkconfig                # Cấu hình hệ thống ESP-IDF v5.5 cho chip esp32
├── main/
│   ├── CMakeLists.txt       # Khai báo component main và các thư viện phụ thuộc
│   └── main.c               # Firmware chính (Wi-Fi, MQTT EMQX, HTTP/SNTP time, NVS, SHT30, cJSON)
└── src/
    ├── CMakeLists.txt
    └── main.c               # Mã nguồn thử nghiệm cảm biến (chứa sẵn parser UART2 cho PMS5003)
```

Trong [`main/CMakeLists.txt`](file:///home/phan-hoang/do_an_1/firmware_esp32/main/CMakeLists.txt), component `main` khai báo đầy đủ các thành phần lõi của ESP-IDF: `esp_wifi`, `nvs_flash`, `esp_event`, `esp_netif`, `driver`, `json`, `mqtt`, `lwip`, `esp_hw_support`, và `esp_http_client`.

### 2.2. Thiết kế 1 mã nguồn dùng chung đa Node (`NODE_PROFILE`) & Chế độ kiểm thử luồng
Để tối ưu bảo trì cho 2 node ESP32 theo thiết kế M0 (`esp32_01`: SHT30 + PMS5003; `esp32_02`: SHT30 + CO₂), [`main/main.c`](file:///home/phan-hoang/do_an_1/firmware_esp32/main/main.c) dùng chung một mã nguồn với macro chọn cấu hình `NODE_PROFILE`:
- `NODE_PROFILE = 1`: Cấu hình Node 1 (`node_id = "esp32_01"`, đọc SHT30 + PMS5003, `co2_ppm = null`).
- `NODE_PROFILE = 2`: Cấu hình Node 2 (`node_id = "esp32_02"`, đọc SHT30 + CO₂, `pm25_ug_m3 = null`).
- `NODE_PROFILE = 3` (dùng để test thông luồng trên 1 kit ESP32 hiện có): Đọc SHT30 thật, kết hợp bật `ENABLE_MOCK_SENSORS = 1` để phát sinh dữ liệu giả lập kiểm thử cho `pm25_ug_m3` (`18.0 – 24.9 µg/m³`) và `co2_ppm` (`480 – 619 ppm`) nằm đúng ngưỡng vật lý của Gateway. Khi tắt (`ENABLE_MOCK_SENSORS = 0`), các cảm biến chưa lắp phần cứng sẽ tự động xuất `null` theo đúng quy ước M1.

### 2.3. Module đọc cảm biến SHT30 (I²C & CRC-8) và chuẩn bị PMS5003 (UART)
- **Cảm biến SHT30 (`driver/i2c.h`)**:
  - Sử dụng `I2C_NUM_0` ở chế độ Master, **SDA → GPIO 21**, **SCL → GPIO 22** (bật kéo lên nội `GPIO_PULLUP_ENABLE`), xung nhịp `100 kHz`, địa chỉ `0x44`.
  - Gửi lệnh đo Single-shot độ lặp lại cao `0x2400`, chờ `20 ms`, đọc 6 bytes thô và kiểm tra **CRC-8** (đa thức `0x31`, khởi tạo `0xFF`) cho cả nhiệt độ và độ ẩm trước khi tính toán:
    ```text
    Temperature (°C) = -45 + 175 × (raw_t / 65535)
    Humidity (%)     = 100 × (raw_h / 65535)
    ```
- **Cảm biến bụi PMS5003 & CO₂**: Đã thiết kế sẵn bộ phân tích khung 32 bytes (header `0x42 0x4D` + Checksum 16-bit) qua `UART_NUM_2` (`GPIO 16/17`, `9600 baud 8N1`) trong [`src/main.c`](file:///home/phan-hoang/do_an_1/firmware_esp32/src/main.c), sẵn sàng tích hợp phần cứng ở M4.

### 2.4. Module MQTT EMQX, Đồng bộ thời gian UTC & Chống trùng `message_id` qua NVS
1. **Kết nối MQTT tới EMQX công cộng (`esp-mqtt`)**:
   - Broker URI: `mqtt://broker.emqx.io:1883` (không dùng tài khoản/mật khẩu), `keepalive = 30s`, `reconnect_timeout_ms = 5000`.
   - `client_id` tự động gắn 3 byte cuối địa chỉ MAC (`uit_n06_<node_id>_<mac>`) để tránh xung đột phiên trên broker công cộng.
   - Topic publish: **`UIT_N06/IoT/Linux/ESP/Gateway`**, **QoS 0**, chu kỳ gửi `5 giây/lần` (`TELEMETRY_INTERVAL_MS = 5000UL`).
2. **Đồng bộ giờ thực ISO 8601 UTC (`...Z`) với cơ chế HTTP Fallback**:
   - Ban đầu khởi tạo SNTP (`time.google.com`), tuy nhiên khi kiểm thử trên mạng Wi-Fi thực tế, gói tin UDP cổng 123 bị chặn/chậm khiến firmware đứng ở trạng thái `SNTP: Đang đồng bộ...`.
   - Đã khắc phục bằng hàm `sync_time_via_http_fallback()`: sử dụng `esp_http_client` gửi yêu cầu `HTTP HEAD` tới `http://clients3.google.com/generate_204` qua cổng TCP 80, phân tích trường `Date:` trong HTTP response header (chuẩn RFC-1123), quy đổi chính xác sang epoch UTC (`utc_to_epoch()`) và cập nhật đồng hồ hệ thống qua `settimeofday()`.
3. **Lưu `message_id` bền vững vào NVS Flash**:
   - Trước khi gửi, firmware đọc số thứ tự `seq_num` từ phân vùng NVS (`load_sequence_from_nvs()`) và lưu lại ngay sau khi gửi thành công (`save_sequence_to_nvs()`), giúp `message_id` (`esp32_01-000001`, `000002`...) luôn tăng dần ngay cả khi ESP32 mất điện hay reset, tránh bị bộ lọc Deduplication trên Gateway đánh dấu trùng.
4. **Cơ chế Auto-Reconnect không chặn & Nút `BOOT` (`GPIO_NUM_0`)**:
   - Sử dụng `EventGroupHandle_t s_net_event_group` với 2 bit cờ `WIFI_CONNECTED_BIT` và `MQTT_CONNECTED_BIT`.
   - Khi Wi-Fi hoặc MQTT ngắt kết nối, các task đọc cảm biến vẫn chạy bình thường, đồng thời hệ thống tự động tái kết nối ngầm; hỗ trợ nút nhấn `BOOT` (`GPIO 0`) trên board để giả lập ngắt/kết nối Wi-Fi & MQTT tại chỗ.

### 2.5. Kết quả thực nghiệm & Kiểm chứng End-to-End trên phần cứng thật
- **Biên dịch & Nạp Flash**:
  - Biên dịch sạch trên **ESP-IDF v5.5.6** tạo file `build/firmware_esp32.bin` kích thước `0xf0f50` bytes (trống `6%` phân vùng app 1MB mặc định).
  - Xử lý lỗi mất đồng bộ serial ở tốc độ `460800 baud` trên chip `ESP32-D0WD-V3 (revision v3.1)` (MAC `a4:f0:0f:65:8e:f8`, Flash `4MB`) bằng cách nạp ổn định ở tốc độ **`115200 baud`** (`idf.py -p /dev/ttyUSB0 -b 115200 flash monitor`).
  - Đã kiểm chứng có sẵn **02 board ESP32** chạy chung một bộ mã nguồn.
- **Kết quả chạy thực tế SHT30 & Đẩy dữ liệu qua EMQX lên Dashboard**:
  - Tại phiên chạy thực tế ngày `29/11/2026`: ESP32 kết nối Wi-Fi (`AE37`), đồng bộ giờ UTC thành công qua cơ chế HTTP fallback, kết nối EMQX (`broker.emqx.io:1883`) và publish đều đặn mỗi 5 giây lên topic `UIT_N06/IoT/Linux/ESP/Gateway`.
  - **Số liệu đo thực tế từ SHT30 trên ESP32** lúc `17:56` (`29/11/2026`): Nhiệt độ **`31.49 °C`**, Độ ẩm **`67.97 %`**.
  - **Kết quả hiển thị trên Dashboard Gateway (`iMX6_Gateway`)** lúc `17:58 – 18:03` (`29/11/2026`):
    * Trạng thái thiết bị: **`iMX6_Gateway • ONLINE`** (*System Normal – All telemetry parameters within acceptable operating bounds*).
    * **Dữ liệu đo thật từ cảm biến SHT30**: Temperature **`31.6 °C`** (*Warm*), Humidity **`68.6 %`** (*Optimal*; mốc `17:58 – 18:03` ghi nhận `31.6 °C / 68.5 %`), biểu đồ *Temperature & Humidity History* cập nhật theo thời gian thực.
    * **Dữ liệu mô phỏng kiểm thử luồng (`ENABLE_MOCK_SENSORS = 1`)**: PM2.5 **`23.6 µg/m³`** (*Moderate*), CO₂ **`513 ppm`** (*Good*) hiển thị đồng thời trên biểu đồ *Air Quality (CO2 & PM2.5)*. *(Ghi chú trung thực: 2 thông số PM2.5 và CO₂ là giá trị giả lập phát sinh từ firmware để kiểm chứng đầy đủ 4 widget trước khi gắn phần cứng thật ở M4).*

*(Chèn ảnh minh chứng tại đây: [Hình 1: Màn hình Terminal `idf.py monitor` trên ESP32] và [Hình 2: Giao diện Dashboard `iMX6_Gateway ONLINE` hiển thị dữ liệu thực tế lúc 17:58–18:03 ngày 29/11/2026])*

---

## 3. PHẦN 2: GATEWAY LINUX i.MX6 & CLOUD THINGSBOARD (MAI THẾ HÙNG)

### 3.1. Kiến trúc dịch vụ Gateway trên nền tảng Linux i.MX6
Dịch vụ Gateway được đóng gói hướng module trong thư mục `gateway/`, tối ưu cho board nhúng **MYIR MYS-6ULX-IND (NXP i.MX 6ULL ARM Cortex-A7)**:
- **Kiểm tra & chuẩn hóa dữ liệu (`validator.py`)**: Xác thực schema JSON M0/M1 (`schema_version`, `node_id`, `message_id`, `timestamp` ISO 8601 UTC, `sensors`), chấp nhận giá trị `null` khi cảm biến chưa gắn hoặc lỗi, kiểm tra ngưỡng vật lý các đại lượng đo.
- **Lưu trữ SQLite tối ưu cho bộ nhớ Flash (`database.py`)**: Sử dụng `PRAGMA journal_mode = WAL;` và `PRAGMA synchronous = NORMAL;` để giảm hao mòn cell nhớ Flash/thẻ nhớ; khóa chống trùng lặp `message_id TEXT UNIQUE NOT NULL` (trả mã HTTP `200 duplicate_ignored` nếu node gửi lặp); chính sách xoay vòng dung lượng `max_records = 50,000` chỉ xóa bản ghi đã gửi thành công (`SENT`), bảo toàn bản ghi `PENDING`.
- **Tầng tiếp nhận (`ingestion_http.py` & `ingestion_mqtt.py`)**: Cung cấp HTTP REST Server trên cổng `8080` và MQTT Subscriber kết nối **`broker.emqx.io:1883`** lắng nghe topic **`UIT_N06/IoT/Linux/ESP/Gateway`** (QoS 0) để tiếp nhận trực tiếp bản tin từ ESP32 qua Internet.

### 3.2. Kết nối nền tảng IoT Cloud & Dashboard (`forwarder.py`)
`forwarder.py` đẩy bản tin telemetry theo định dạng key-value kèm timestamp qua **MQTT QoS 1** lên Dashboard (hiển thị trạng thái `iMX6_Gateway ONLINE` cùng 4 chỉ số `Temperature`, `Humidity`, `CO2`, `PM2.5` và 2 biểu đồ lịch sử). Thông tin token thật được lưu riêng ngoài mã nguồn trong `config.json`.
- **Thông số cấu hình bổ sung trên Gateway & Board MYIR** *(Mai Thế Hùng điền thêm thông tin phần cứng board nếu cần)*:
  - Địa chỉ server Cloud/ThingsBoard đang dùng: `[Hùng điền nếu cần ghi rõ URL server]`
  - Môi trường triển khai trên board MYIR (`deploy_board.sh`, `install_service.sh`, `mys6ulx-gateway.service`, phiên bản Python BSP, thẻ nhớ/eMMC): `[Hùng điền chi tiết trạng thái board MYIR thật]`

### 3.3. Bảng tổng hợp kết quả kiểm thử hệ thống tại Mốc M3

| Thử nghiệm | Cách thực hiện | Kết quả thực tế |
| :--- | :--- | :--- |
| **Luồng End-to-End ESP32 thật → EMQX → Gateway → Dashboard** | ESP32 nối SHT30 thật gửi qua Wi-Fi (`AE37`) → `broker.emqx.io:1883` (`UIT_N06/IoT/Linux/ESP/Gateway`) → Gateway → Dashboard | **Đạt**: Dashboard `iMX6_Gateway` báo `ONLINE`, hiển thị đúng SHT30 thật (`31.6 °C`, `68.6 %`) và 2 kênh giả lập test (`PM2.5: 23.6 µg/m³`, `CO₂: 513 ppm`) |
| **Auto-Reconnect Wi-Fi & MQTT** | Ngắt kết nối bằng nút `BOOT` (`GPIO 0`) trên ESP32 và thử khôi phục | **Đạt**: Phát hiện ngắt mạng, cảm biến vẫn đọc không treo, tự kết nối lại khi mạng bật |
| **Chống trùng `message_id` qua NVS** | Lưu `seq_num` vào NVS Flash, reset ESP32 và kiểm tra chuỗi `message_id` | **Đạt**: Số thứ tự tăng tiếp tục sau khi reset, không phát sinh trùng lặp |
| **Ngắt Internet 30 phút (Store) & Nối lại (Forward)** | Rút dây Internet của Gateway trong 30 phút, sau đó cắm lại kiểm tra gửi bù FIFO | `[Hùng điền: kết quả đo thực tế số bản tin PENDING/SENT và thời gian gửi bù]` |
| **Đo độ trễ Node → Dashboard** | So sánh timestamp lúc ESP32 gửi với thời điểm hiển thị trên Dashboard | `[Hùng điền: ? giây và phương pháp đo]` |

---

## 4. CÁC HẠN CHẾ TỒN ĐỌNG VÀ HƯỚNG HOÀN THIỆN CHO MỐC M4

| Hạng mục | Hiện trạng thực tế | Hướng xử lý cho Mốc M4 |
| :--- | :--- | :--- |
| **Chưa có phần cứng PMS5003 và CO₂** | Hiện tại mới có SHT30 thật; 2 thông số PM2.5 và CO₂ trên Dashboard đang dùng dữ liệu giả lập test luồng (`ENABLE_MOCK_SENSORS = 1`). | Tuần 10: Mua và lắp module **PMS5003** (`GPIO 16/17`, nguồn `5V`) và cảm biến **CO₂** (SCD4x hoặc MH-Z19B), tắt cờ giả lập (`ENABLE_MOCK_SENSORS = 0`) để đo 100% số liệu thật. |
| **Chưa chạy song song 02 board ESP32 đồng thời** | Đã có 02 board ESP32 dùng chung mã nguồn nhưng hiện mới test luồng End-to-End với 01 node (`esp32_01`). | Nạp `NODE_PROFILE = 1` (`esp32_01`: SHT30 + PMS5003) và `NODE_PROFILE = 2` (`esp32_02`: SHT30 + CO₂) cho 2 board chạy đồng thời. |
| **Đo kiểm dài hạn 24 giờ & Ngắt mạng 30 phút** | Chưa tổng hợp số liệu chạy liên tục 24 giờ và tỉ lệ bản tin nhận được (≥ 99%). | Thực hiện ở Tuần 11 phục vụ báo cáo thực nghiệm Mốc M4. |
| **Bảo mật cấu hình & kết nối** | Wi-Fi SSID/Password thử nghiệm đang khai báo trực tiếp trong `main/main.c`; MQTT qua broker công cộng đang dùng cổng `1883` chưa mã hóa TLS. | Đưa thông tin Wi-Fi sang `Kconfig`/`menuconfig` (không lưu mật khẩu thật lên Git công khai); đánh giá chuyển sang broker nội bộ hoặc TLS ở giai đoạn hoàn thiện. |

---

## 5. QUẢN LÝ MÃ NGUỒN GITHUB & VIDEO DEMO M3

- **Repository Firmware ESP32 (Phan Xuân Hoàng)**: [`https://github.com/PhanHoang2911/-Iot-ESP32-Sensor-Node`](https://github.com/PhanHoang2911/-Iot-ESP32-Sensor-Node)
  - Các commit chính đã đẩy lên nhánh `main`:
    * `6576d5f` – `feat(esp32): hoàn thành firmware mốc M2 đo SHT3x, chuẩn hóa JSON Schema M0/M1 và báo cáo tiến độ`
    * `9a6867d` – `docs: bổ sung README.md chuẩn hóa cho repository GitHub của Phan Xuân Hoàng`
    * `77e68c9` – `build: cấu hình component main chuẩn ESP-IDF v5.5 và biên dịch thành công binary`
    * `cf0d37f` – `feat(wifi): hoàn thiện tính năng auto-reconnect Wi-Fi và hỗ trợ nút BOOT giả lập ngắt mạng`
    * `611be7f` – `feat(mqtt): tích hợp MQTT EMQX, đồng bộ SNTP UTC, lưu NVS sequence và cấu hình đa node`
    * *(Bản cập nhật cục bộ mới nhất đã biên dịch `0xf0f50` bytes bổ sung topic `UIT_N06/IoT/Linux/ESP/Gateway`, `QoS 0` và `sync_time_via_http_fallback()`, sẵn sàng commit & push lên nhánh `main`)*
- **Repository Gateway Linux (Mai Thế Hùng)**: [`https://github.com/Hung546/Iot-Linux-Gateway`](https://github.com/Hung546/Iot-Linux-Gateway)
  - Commit Mốc M3: `[Hùng điền: commit hash và message M3 phần Gateway]`
- **Video Demo Mốc M3**: `[Điền link video demo luồng End-to-End ESP32 → EMQX → Gateway → Dashboard]`

---

## TÀI LIỆU THAM KHẢO
[1] Espressif Systems, *ESP-IDF Programming Guide (v5.5) – Wi-Fi, MQTT Client & HTTP Client Libraries*. [Online]. Available: https://docs.espressif.com/projects/esp-idf/en/v5.5/esp32/api-reference/protocols/  
[2] Espressif Systems, *ESP-IDF Programming Guide (v5.5) – Inter-Integrated Circuit (I2C), UART & NVS Flash*. [Online]. Available: https://docs.espressif.com/projects/esp-idf/en/v5.5/esp32/api-reference/peripherals/  
[3] Sensirion AG, *Datasheet SHT3x-DIS – Humidity and Temperature Sensor*. [Online]. Available: https://sensirion.com/products/catalog/SHT31-DIS-B/  
[4] ThingsBoard, *Telemetry – MQTT API*. [Online]. Available: https://thingsboard.io/docs/reference/mqtt-api/telemetry/  
[5] SQLite, *Write-Ahead Logging (WAL) & Transaction Documentation*. [Online]. Available: https://www.sqlite.org/wal.html
