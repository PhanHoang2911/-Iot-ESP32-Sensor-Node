# BÁO CÁO TIẾN ĐỘ THỰC HIỆN MỐC M3 – PHẦN FIRMWARE NODE CẢM BIẾN ESP32
**Đề tài**: Xây dựng mạng node thu thập dữ liệu môi trường trên nền tảng nhúng Linux i.MX6 (MYIR) truyền về nền tảng IoT  
**Môn học**: Đồ án 1 (CE201) – Khoa Kỹ thuật Máy tính, Trường ĐH Công nghệ Thông tin (ĐHQG-HCM)  
**Sinh viên thực hiện**: **Phan Xuân Hoàng** – MSSV: **24520566**  
**Nhóm**: N06  
**Mốc báo cáo**: Mốc M3 (Hạn nộp: 30/11/2026)  

---

## 1. MỤC TIÊU TRIỂN KHAI PHẦN FIRMWARE ESP32 TẠI MỐC M3

Tại Mốc M3, phần Firmware Node ESP32 tập trung hoàn thiện tích hợp thực tế trên phần cứng thật và truyền thông End-to-End tới hệ thống Gateway của nhóm:
- Chuyển đổi hoàn chỉnh mã nguồn sang cấu trúc chuẩn **ESP-IDF v5.5** thuần C kết hợp hệ điều hành thời gian thực **FreeRTOS**.
- Hoàn thiện đọc cảm biến nhiệt độ – độ ẩm **SHT30** qua giao tiếp I²C phần cứng có kiểm tra toàn vẹn **CRC-8**.
- Tích hợp **MQTT Client (`esp-mqtt`)** kết nối Broker EMQX công cộng (`broker.emqx.io:1883`), publish bản tin JSON chuẩn M2/M3 lên topic **`UIT_N06/IoT/Linux/ESP/Gateway`** (QoS 0).
- Giải quyết triệt để vấn đề đồng bộ giờ thực **UTC (`...Z`)** bằng cơ chế **SNTP + HTTP `Date` header fallback** qua TCP cổng 80 và lưu bền vững `message_id` vào **NVS Flash** tránh lọc trùng.
- Hiện thực cơ chế **tự kết nối lại (Auto-Reconnect)** cho cả Wi-Fi lẫn MQTT không chặn CPU, hỗ trợ **1 mã nguồn dùng chung cho 2 cấu hình Node (`NODE_PROFILE`)** và chế độ giả lập kiểm thử luồng (`ENABLE_MOCK_SENSORS`).

---

## 2. THIẾT KẾ VÀ HIỆN THỰC CÁC MODULE FIRMWARE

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

Trong [`main/CMakeLists.txt`](file:///home/phan-hoang/do_an_1/firmware_esp32/main/CMakeLists.txt), component `main` khai báo đầy đủ các thư viện: `esp_wifi`, `nvs_flash`, `esp_event`, `esp_netif`, `driver`, `json`, `mqtt`, `lwip`, `esp_hw_support` và `esp_http_client`.

### 2.2. Hỗ trợ đa Node dùng chung 1 mã nguồn (`NODE_PROFILE`) & Chế độ kiểm thử
Firmware trong [`main/main.c`](file:///home/phan-hoang/do_an_1/firmware_esp32/main/main.c) hỗ trợ linh hoạt thông qua macro cấu hình đầu file:
- `NODE_PROFILE = 1`: Cấu hình Node 1 (`esp32_01` – SHT30 + PMS5003, `co2_ppm = null`).
- `NODE_PROFILE = 2`: Cấu hình Node 2 (`esp32_02` – SHT30 + CO₂, `pm25_ug_m3 = null`).
- `NODE_PROFILE = 3`: Cấu hình kiểm thử gộp trên 1 board ESP32 (`esp32_01`) khi chưa đủ phần cứng rời.
- `ENABLE_MOCK_SENSORS`: Khi bật (`1`), các cảm biến chưa có phần cứng (PM2.5, CO₂) tự sinh giá trị kiểm thử trong ngưỡng vật lý (`18.0 – 24.9 µg/m³`, `480 – 619 ppm`) để test toàn bộ luồng Gateway và Dashboard; khi tắt (`0`), tự động trả về `null` theo đúng quy ước thiết kế.

### 2.3. Module đọc cảm biến SHT30 (I²C & CRC-8) và chuẩn bị giao tiếp PMS5003
- **Cảm biến SHT30 (`driver/i2c.h`)**:
  - Kết nối trên `I2C_NUM_0` Master, **SDA → GPIO 21**, **SCL → GPIO 22** (`GPIO_PULLUP_ENABLE`), tốc độ `100 kHz`, địa chỉ `0x44`.
  - Gửi lệnh đo `0x2400`, đợi `20 ms`, đọc 6 bytes thô và kiểm tra **CRC-8** (`sht3x_crc8`, đa thức `0x31`, init `0xFF`) cho từng đại lượng trước khi tính theo công thức Sensirion:
    ```text
    Temperature (°C) = -45 + 175 × (raw_t / 65535)
    Humidity (%)     = 100 × (raw_h / 65535)
    ```
- **Cảm biến PMS5003 & CO₂**: Đã thiết kế sẵn parser UART2 (`GPIO 16/17`, `9600 baud 8N1`, header `0x42 0x4D` + Checksum 16-bit) trong [`src/main.c`](file:///home/phan-hoang/do_an_1/firmware_esp32/src/main.c) để ghép phần cứng ở M4.

### 2.4. Module MQTT EMQX, Đồng bộ thời gian UTC (SNTP + HTTP Fallback) & NVS Sequence
1. **MQTT Client (`esp-mqtt`)**:
   - Kết nối tới `mqtt://broker.emqx.io:1883`, publish vào topic **`UIT_N06/IoT/Linux/ESP/Gateway`** với **QoS 0** mỗi `5 giây`.
   - `client_id` tự động gắn 3 byte cuối địa chỉ MAC (`uit_n06_<node_id>_<mac>`) tránh đụng kết nối trên broker công cộng.
2. **Đồng bộ giờ thực UTC (`...Z`) không bị kẹt UDP**:
   - Khởi tạo SNTP (`time.google.com`). Trường hợp router/ISP chặn hoặc chậm gói UDP cổng 123 làm firmware đứng ở `SNTP: Đang đồng bộ...`, hàm `sync_time_via_http_fallback()` tự động gửi `HTTP HEAD` tới `http://clients3.google.com/generate_204` qua TCP cổng 80, phân tích `Date:` header (RFC-1123) và cập nhật thời gian hệ thống qua `settimeofday()`.
3. **Chống trùng `message_id` qua NVS Flash**:
   - Sử dụng `nvs_open("telemetry", ...)` lưu lại `seq_num` sau mỗi lần publish (`esp32_01-000001`, `000002`...), bảo đảm không bị reset về `1` khi mất điện hay khởi động lại.
4. **Auto-Reconnect Wi-Fi & MQTT không chặn**:
   - Quản lý bằng `EventGroupHandle_t` (`WIFI_CONNECTED_BIT`, `MQTT_CONNECTED_BIT`). Khi đứt Wi-Fi hoặc MQTT, task cảm biến vẫn đọc đều đặn không treo WDT; có sẵn nút nhấn **BOOT (`GPIO_NUM_0`)** để giả lập ngắt và phục hồi kết nối tại chỗ.

---

## 3. KẾT QUẢ THỰC NGHIỆM & THÀNH QUẢ ĐẠT ĐƯỢC

### 3.1. Biên dịch, xử lý lỗi nạp Flash và kiểm chứng trên 02 board ESP32
- Biên dịch sạch trên **ESP-IDF v5.5.6**, sinh file `build/firmware_esp32.bin` kích thước `0xf0f50` bytes.
- Khắc phục lỗi mất đồng bộ serial ở `460800 baud` trên chip `ESP32-D0WD-V3 (revision v3.1)` (MAC `a4:f0:0f:65:8e:f8`, Flash `4MB`) bằng cách nạp ổn định ở tốc độ **`115200 baud`** (`idf.py -p /dev/ttyUSB0 -b 115200 flash monitor`).
- Đã kiểm chứng cả **02 board ESP32** đều dùng chung một bộ mã nguồn.

### 3.2. Kết quả chạy thực tế End-to-End (ESP32 → EMQX → Gateway → Dashboard)
- **Kết nối & Đọc cảm biến SHT30 trên ESP32 thật**:
  - Ngày `29/11/2026` lúc `17:56`, ESP32 kết nối thành công Wi-Fi (`AE37`) và EMQX (`broker.emqx.io:1883`), đọc thực tế SHT30 đạt **`31.49 °C`**, độ ẩm **`67.97 %`**.
  - Sau khi bổ sung cơ chế lấy giờ UTC dự phòng qua HTTP (`sync_time_via_http_fallback()`), ESP32 đồng bộ được giờ thực và gửi bản tin JSON chuẩn lên `UIT_N06/IoT/Linux/ESP/Gateway` mỗi 5 giây.
- **Hiển thị thực tế trên Dashboard (`iMX6_Gateway`)**:
  - Lúc `17:58 – 18:03` ngày `29/11/2026`, Dashboard ghi nhận **`iMX6_Gateway • ONLINE`** (*System Normal*):
    * **Số liệu đo thật từ SHT30**: Temperature **`31.6 °C`** (*Warm*), Humidity **`68.6 %`** (*Optimal*; mốc `17:58 – 18:03` hiển thị `31.6 °C / 68.5 %`), biểu đồ lịch sử cập nhật trực tiếp.
    * **Số liệu mô phỏng test luồng (`ENABLE_MOCK_SENSORS = 1`)**: PM2.5 **`23.6 µg/m³`** (*Moderate*), CO₂ **`513 ppm`** (*Good*). *(Đây là giá trị giả lập dùng để kiểm chứng đầy đủ 4 kênh Dashboard trong khi chờ phần cứng thật ở M4).*

---

## 4. CÁC HẠN CHẾ TỒN ĐỌNG VÀ HƯỚNG HOÀN THIỆN TIẾP THEO

| Hạng mục tồn đọng | Hiện trạng thực tế | Hướng giải quyết tiếp theo (M4) |
| :--- | :--- | :--- |
| **Chưa có phần cứng PMS5003 và CO₂** | PM2.5 và CO₂ đang chạy ở chế độ giả lập test luồng (`ENABLE_MOCK_SENSORS = 1`). | Tuần 10: Lắp đặt phần cứng PMS5003 (`GPIO 16/17`, `5V`) và cảm biến CO₂ thật, đưa `ENABLE_MOCK_SENSORS` về `0` để đo số liệu thực tế 100%. |
| **Chưa chạy song song 02 board ESP32 thật** | Đã có 02 board dùng chung source nhưng mới test End-to-End với 01 node (`esp32_01`). | Nạp `NODE_PROFILE = 1` (`esp32_01`) và `NODE_PROFILE = 2` (`esp32_02`) cho 2 board chạy đồng thời. |
| **Chưa chạy thử nghiệm dài hạn 24 giờ** | Chưa đo uptime 24 giờ và ngắt mạng 30 phút cho toàn hệ thống. | Thực hiện ở Tuần 11 phục vụ báo cáo thực nghiệm Mốc M4. |
| **Bảo mật thông tin Wi-Fi** | Thông số SSID/Password thử nghiệm đang khai báo trong `main/main.c`. | Chuyển sang `Kconfig` (`menuconfig`) để không lưu mật khẩu Wi-Fi trên GitHub công khai. |

---

## 5. QUẢN LÝ MÃ NGUỒN GITHUB

- **Repository Firmware ESP32 (Phan Xuân Hoàng)**: [`https://github.com/PhanHoang2911/-Iot-ESP32-Sensor-Node`](https://github.com/PhanHoang2911/-Iot-ESP32-Sensor-Node)
- **Các commit đã đẩy lên nhánh `main`**:
  - `6576d5f` – `feat(esp32): hoàn thành firmware mốc M2 đo SHT3x, chuẩn hóa JSON Schema M0/M1 và báo cáo tiến độ`
  - `9a6867d` – `docs: bổ sung README.md chuẩn hóa cho repository GitHub của Phan Xuân Hoàng`
  - `77e68c9` – `build: cấu hình component main chuẩn ESP-IDF v5.5 và biên dịch thành công binary`
  - `cf0d37f` – `feat(wifi): hoàn thiện tính năng auto-reconnect Wi-Fi và hỗ trợ nút BOOT giả lập ngắt mạng`
  - `611be7f` – `feat(mqtt): tích hợp MQTT EMQX, đồng bộ SNTP UTC, lưu NVS sequence và cấu hình đa node`
  - *(Bản sửa cục bộ mới nhất đã biên dịch `0xf0f50` bytes bổ sung topic `UIT_N06/IoT/Linux/ESP/Gateway`, `QoS 0` và `sync_time_via_http_fallback()`, sẵn sàng commit & push lên nhánh `main`)*
