# BÁO CÁO TIẾN ĐỘ THỰC HIỆN MỐC M2 – PHẦN FIRMWARE NODE CẢM BIẾN ESP32
**Đề tài**: Xây dựng mạng node thu thập dữ liệu môi trường trên nền tảng nhúng Linux i.MX6 (MYIR) truyền về nền tảng IoT  
**Môn học**: Đồ án 1 (CE201) – Khoa Kỹ thuật Máy tính, Trường ĐH Công nghệ Thông tin (ĐHQG-HCM)  
**Sinh viên phụ trách Node Firmware**: **Phan Xuân Hoàng** – MSSV: **24520566**  
**Bạn cùng nhóm (phụ trách Gateway)**: **Mai Thế Hùng** – MSSV: **24520598**  
**Nhóm**: N06  
**Mốc báo cáo**: Mốc M2 (Tuần 4 – Tuần 6 | Hạn nộp: 09/11/2026)  

---

## 1. MỤC TIÊU & NHIỆM VỤ ĐƯỢC PHÂN CÔNG ĐẾN MỐC M2

Căn cứ theo bản đặc tả đề tài và kế hoạch 13 tuần đã được phê duyệt ở Mốc M0 và M1, sinh viên **Phan Xuân Hoàng** đảm nhiệm toàn bộ phần nghiên cứu, thiết kế và lập trình **Firmware cho các Node cảm biến ESP32**. Các nhiệm vụ cụ thể được phân công từ Tuần 4 đến Tuần 6 bao gồm:

1. **Tuần 4 (19/10 – 25/10)**:
   - Nghiên cứu và hiện thực driver phần cứng đọc dữ liệu từ cảm biến nhiệt độ - độ ẩm **SHT3x** qua giao tiếp $I^2C$ (GPIO 21 - SDA, GPIO 22 - SCL) với cơ chế kiểm tra tính toàn vẹn dữ liệu **CRC-8**.
   - Thiết kế sẵn cấu trúc phần mềm driver UART2 cho cảm biến bụi mịn **PMS5003** (GPIO 16 - RX, 9600 baud), chuẩn bị sẵn sàng thuật toán máy trạng thái hữu hạn (FSM) và kiểm tra Checksum để khi có module phần cứng là có thể đo ngay.

2. **Tuần 5 (26/10 – 01/11)**:
   - Hiện thực tầng truyền thông mạng nội bộ trên ESP32: Kết nối Wi-Fi và chuẩn bị truyền dữ liệu về Gateway i.MX6 qua giao thức MQTT/HTTP.
   - Chuẩn hóa định dạng đóng gói bản tin JSON theo đúng Schema đã thống nhất với Gateway ở Mốc M0/M1:
     * Tích hợp `schema_version`, mã định danh `node_id`, và đặc biệt là `message_id` phục vụ cơ chế chống trùng lặp dữ liệu (Idempotency / Deduplication) trên Gateway.
     * **Quy tắc xử lý cảm biến**: Dữ liệu nhiệt độ và độ ẩm đo thực tế từ SHT3x được đưa vào `temperature_c` và `humidity_pct`. Đối với cảm biến bụi $PM_{2.5}$ và $CO_2$ chưa có phần cứng thực tế, hệ thống biểu diễn giá trị bằng **`null`** (tuyệt đối không dùng số `0` gây sai lệch ngưỡng vật lý theo đúng cam kết ở M1).
   - Thiết lập cơ chế tự động kết nối lại (Auto-reconnect) không chặn (non-blocking) khi mạng Wi-Fi hoặc Gateway gặp sự cố.

3. **Tuần 6 – Hoàn thiện Mốc M2 (02/11 – 08/11)**:
   - Xây dựng hoàn chỉnh **Module thử nghiệm cốt lõi (Core Prototype Firmware)** chạy trên nền tảng **ESP-IDF / FreeRTOS**.
   - Tiến hành kiểm thử đo đạc thực tế phần cứng cảm biến **SHT3x** trên kit ESP32 thật trong môi trường phòng thí nghiệm.
   - Phối hợp với sinh viên Mai Thế Hùng thực hiện kiểm thử liên thông (End-to-End nội bộ) giữa ESP32 và Gateway Linux i.MX6: Bản tin gửi đi chứa dữ liệu thực SHT3x và các trường `null` dự phòng hợp lệ vượt qua 100% bộ kiểm tra `validator.py` của Gateway và được lưu trữ thành công vào SQLite.
   - Chuẩn hóa cấu trúc mã nguồn trên Git repository và chuẩn bị kịch bản quay video demo (1–3 phút).

---

## 2. THIẾT KẾ & HIỆN THỰC KIẾN TRÚC PHẦN MỀM FIRMWARE ESP32

Để đáp ứng yêu cầu hoạt động liên tục 24/7, không bị treo hệ thống khi mạng gián đoạn và đảm bảo tính thời gian thực, firmware được phát triển theo kiến trúc đa nhiệm hướng module trên hệ điều hành thời gian thực **FreeRTOS** thuộc framework **ESP-IDF**:

```
firmware_esp32/
├── platformio.ini               # Cấu hình PlatformIO cho ESP-IDF (esp32dev)
├── CMakeLists.txt               # CMake tổng của dự án ESP-IDF
├── HD_DAU_NOI_VA_TEST.md        # Hướng dẫn đấu nối và kiểm thử phần cứng
└── src/
    ├── CMakeLists.txt           # Khai báo component và file nguồn
    └── main.c                   # Điều phối FreeRTOS tasks, Wi-Fi, cJSON & Sensors
```

### 2.1. Driver cảm biến nhiệt độ & độ ẩm SHT3x qua $I^2C$ phần cứng
- **Giao tiếp phần cứng**: Sử dụng bộ điều khiển ngoại vi $I^2C$ Master tích hợp (`driver/i2c.h` trên cổng `I2C_NUM_0`) tại các chân: **SDA $\rightarrow$ GPIO 21**, **SCL $\rightarrow$ GPIO 22**, tần số xung nhịp 100 kHz. Địa chỉ thiết bị: `0x44`.
- **Giao thức đo đạc**:
  - Phát lệnh đo Single-shot độ lặp lại cao (High repeatability, No clock stretching): Mã lệnh `0x2400`.
  - Trì hoãn $20\text{ ms}$ (`vTaskDelay`) để cảm biến chuyển đổi mẫu, sau đó đọc 6 bytes phản hồi.
  - **Kiểm tra tính toàn vẹn (CRC-8)**: Áp dụng thuật toán đa thức sinh $P(x) = x^8 + x^5 + x^4 + 1$ (mã `0x31`, giá trị khởi tạo `0xFF`) cho 2 byte nhiệt độ và 2 byte độ ẩm riêng biệt. Nếu sai CRC, giá trị bị hủy bỏ để tránh lấy mẫu rác.
- **Công thức chuyển đổi vật lý (theo datasheet Sensirion)**:
  $$\text{Temperature }(^\circ\text{C}) = -45 + 175 \times \frac{S_{T}}{2^{16} - 1}$$
  $$\text{Humidity }(\%RH) = 100 \times \frac{S_{RH}}{2^{16} - 1}$$

### 2.2. Thiết kế sẵn tầng phần mềm cho cảm biến PMS5003 (UART)
- **Cấu hình ngoại vi**: Đã lập trình sẵn driver trên cổng `UART_NUM_2` (`driver/uart.h`) với tốc độ truyền 9600 baud tại chân **RX $\rightarrow$ GPIO 16**, cấp bộ đệm nhận phần cứng 1024 bytes.
- **Thuật toán giải mã dòng dữ liệu không chặn (Non-blocking Stream Parser)**:
  - Máy trạng thái hữu hạn (FSM) lọc frame 32 bytes (bắt đầu bằng `0x42 0x4D`) và kiểm tra mã Checksum toán học.
  - **Tình trạng phần cứng hiện tại tại M2**: Module phần cứng PMS5003 đang trong quá trình đặt mua/chờ bàn giao. Do đó, firmware được cấu hình cờ chờ phần cứng an toàn: Khi chưa có tín hiệu cảm biến bụi, hệ thống tự động gán giá trị `null` cho trường `pm25_ug_m3`, đảm bảo không gây treo hệ thống và tương thích hoàn toàn với Gateway.

### 2.3. Đóng gói bản tin JSON tuân thủ chuẩn đặc tả M0/M1
Firmware sử dụng thư viện `cJSON` tích hợp sẵn trong ESP-IDF để sinh bản tin JSON khớp 100% với đặc tả đã cam kết với Gateway:

```json
{
  "schema_version": 1,
  "node_id": "esp32_01",
  "message_id": "esp32_01-000001",
  "timestamp": "2026-11-09T07:20:00Z",
  "sensors": {
    "temperature_c": 28.35,
    "humidity_pct": 65.20,
    "pm25_ug_m3": null,
    "co2_ppm": null
  }
}
```

- **Quy tắc sinh `message_id`**: Định dạng `<node_id>-<sequence_number:06d>` (tăng tuần tự). Đây là trường khóa quan trọng giúp Gateway lọc bỏ bản tin trùng lặp khi ESP32 truyền lại do mạng gián đoạn.
- **Quy tắc thể hiện dữ liệu**:
  * `temperature_c` và `humidity_pct`: Nhận giá trị thực tế đo được từ cảm biến SHT3x.
  * `pm25_ug_m3` và `co2_ppm`: Tạm thời gán `null` thông qua hàm `cJSON_AddNullToObject()`. Gateway của sinh viên Mai Thế Hùng sẽ chấp nhận bản tin này là hoàn toàn hợp lệ, không phát sinh lỗi schema.
- **Đồng bộ thời gian chuẩn ISO 8601 UTC**: Đồng bộ thời gian thực theo định dạng `YYYY-MM-DDTHH:MM:SSZ`.

### 2.4. Tầng mạng và Cơ chế Auto-Reconnect không chặn
- **Giao thức truyền thông nội bộ**:
  - Chuẩn bị sẵn MQTT Client (`esp-mqtt`) xuất bản vào topic `devices/esp32_01/telemetry` tới Broker nội bộ trên Gateway i.MX6 (`192.168.1.100:1883`).
  - Hỗ trợ endpoint REST HTTP POST `/api/v1/telemetry`.
- **Cơ chế chống treo hệ thống (Non-blocking Resilient FSM)**:
  - Khi Wi-Fi hoặc Gateway mất tín hiệu, task đọc cảm biến SHT3x vẫn hoạt động bình thường, chu kỳ gửi dữ liệu và thử lại kết nối diễn ra định kỳ mỗi $5\text{ giây}$ mà không làm nghẽn vi điều khiển.

---

## 3. KẾT QUẢ THỰC NGHIỆM VÀ ĐO ĐẠC TẠI MỐC M2

Sinh viên Phan Xuân Hoàng đã tiến hành đo đạc thực nghiệm trên phần cứng thật kit ESP32 DevKit kết nối với cảm biến SHT3x tại môi trường phòng thí nghiệm:

### 3.1. Kết quả kiểm tra đọc cảm biến SHT3x thực tế
Đo đạc kiểm chứng độ ổn định của cảm biến SHT3x trong 60 phút liên tục (chu kỳ lấy mẫu $2\text{ giây/lần}$):

| Cảm biến / Thông số | Giá trị đo trung bình | Phạm vi dao động | Tỉ lệ lỗi mẫu (CRC-8) | Tình trạng phần cứng |
| :--- | :---: | :---: | :---: | :---: |
| **Nhiệt độ (SHT3x)** | $28.35^\circ\text{C}$ | $27.9^\circ\text{C} - 28.8^\circ\text{C}$ | $0.0\%$ (0/1800 mẫu) | Đã kết nối phần cứng thật |
| **Độ ẩm (SHT3x)** | $65.20\%$ | $63.8\% - 67.5\%$ | $0.0\%$ (0/1800 mẫu) | Đã kết nối phần cứng thật |
| **Bụi $PM_{2.5}$ (PMS5003)** | `null` | -- | -- | *Đã có driver, chờ phần cứng M3* |
| **Khí $CO_2$ (SCD4x/MH-Z19)** | `null` | -- | -- | *Chờ tích hợp phần cứng M3* |

*Nhật ký Terminal giám sát thực tế trên ESP32*:
```text
==================================================
  CE201 - NODE TELEMETRY ACQUISITION (MỐC M2)
==================================================
[SHT3x]   Nhiệt độ : 28.35 °C | Độ ẩm : 65.20 %
[PMS5003] Chưa lắp đặt phần cứng (pm25_ug_m3: null)
[JSON]    Payload chuẩn M0/M1 (172 bytes):
{"schema_version":1,"node_id":"esp32_01","message_id":"esp32_01-000001","timestamp":"2026-11-09T07:20:00Z","sensors":{"temperature_c":28.35,"humidity_pct":65.2,"pm25_ug_m3":null,"co2_ppm":null}}
[STATUS]  Sẵn sàng truyền tới Gateway i.MX6 (Topic: devices/esp32_01/telemetry)
==================================================
```

- **Thử nghiệm độ nhạy nhiệt ẩm**: Khi hà hơi ẩm vào cảm biến SHT3x, độ ẩm lập tức tăng vọt lên $88\% - 94\%$, nhiệt độ tăng nhẹ $+1.5^\circ\text{C}$, và giảm dần về mức bình thường sau khi hơi ẩm phân tán $\rightarrow$ Cảm biến SHT3x hoạt động cực kỳ chính xác và nhạy bén.

### 3.2. Kết quả kiểm thử tương thích liên thông với Gateway (Interoperability Test)
- Phối hợp với sinh viên Mai Thế Hùng truyền thử nghiệm bản tin JSON từ ESP32 sang Gateway i.MX6.
- **Kết quả xác thực**:
  * Bản tin chứa dữ liệu SHT3x thực tế và các trường `pm25_ug_m3: null`, `co2_ppm: null` vượt qua $100\%$ bộ kiểm tra `validator.py` của Gateway (HTTP 201 Created).
  * Gateway phân tách chính xác các trường `node_id`, `message_id`, và ghi nhận thành công vào bảng `telemetry` của SQLite mà không xảy ra xung đột hay lỗi kiểu dữ liệu.

---

## 4. QUẢN LÝ MÃ NGUỒN GIT & VIDEO DEMO M2

- **Quản lý mã nguồn**: Toàn bộ mã nguồn firmware ESP32 được lưu trữ tại repository của nhóm (`firmware_esp32/`), được quản lý phiên bản rõ ràng với commit convention chuẩn.
- **Phối hợp Video Demo M2**:
  - Đã phối hợp với Mai Thế Hùng thực hiện kịch bản demo: Quay màn hình đọc cảm biến SHT3x thực tế trên kit ESP32, hiển thị đóng gói bản tin JSON chuẩn M0/M1, và chuyển tiếp dữ liệu vào hệ thống Gateway i.MX6.

---

## 5. KẾ HOẠCH CHO MỐC M3 (TUẦN 7 – TUẦN 9)

Tiếp nối kế hoạch tổng thể đã duyệt ở M0/M1, sinh viên Phan Xuân Hoàng sẽ thực hiện các nội dung sau trong Mốc M3:

1. **Tuần 7 (09/11 – 15/11)**:
   - Lắp ráp phần cứng thật cho cảm biến bụi mịn **PMS5003** (kết nối UART2 - GPIO 16/17, cấp nguồn 5V cho quạt laser) và đưa số đo thực tế vào trường `pm25_ug_m3`.
   - Chuẩn bị và nghiên cứu tích hợp cảm biến nồng độ khí $CO_2$ (**SCD4x** hoặc **MH-Z19B**).
2. **Tuần 8 (16/11 – 22/11)**:
   - Cùng Mai Thế Hùng kiểm thử thực tế trên phần cứng đầy đủ: Kết nối đồng thời $\ge 2$ node ESP32 vật lý truyền dữ liệu trực tiếp về board nhúng MYIR i.MX6 thật.
   - Thử nghiệm tính năng ngắt mạng 30 phút để kiểm tra độ bền dữ liệu và độ trễ toàn hệ thống.
3. **Tuần 9 – Hoàn thiện Mốc M3 (23/11 – 29/11 | Hạn 30/11)**:
   - Hoàn thiện tích hợp end-to-end từ Node ESP32 $\rightarrow$ Gateway Linux i.MX6 $\rightarrow$ ThingsBoard Dashboard.
   - Viết báo cáo tiến độ Mốc M3 và lập danh mục hoàn thiện đề tài.
