# IoT ESP32 Environmental Sensor Node Firmware

> **Đề tài**: Xây dựng mạng node thu thập dữ liệu môi trường trên nền tảng nhúng Linux i.MX6 (MYIR) truyền về nền tảng IoT  
> **Môn học**: Đồ án 1 (CE201) – Khoa Kỹ thuật Máy tính, Trường Đại học Công nghệ Thông tin (ĐHQG-HCM)  
> **Nhóm**: N06  
> **Sinh viên phụ trách Node Firmware**: **Phan Xuân Hoàng** – MSSV: **24520566**  
> **Sinh viên phụ trách Gateway Linux**: **Mai Thế Hùng** – MSSV: **24520598** ([Repository Gateway](https://github.com/Hung546/Iot-Linux-Gateway))  

---

## 📌 Giới thiệu dự án

Dự án này là thành phần **Firmware Node cảm biến ESP32**, chịu trách nhiệm thu thập các thông số quan trắc môi trường (Nhiệt độ, Độ ẩm từ **SHT3x**, Bụi mịn $PM_{2.5}$ từ **PMS5003**, và nồng độ $CO_2$), sau đó đóng gói dữ liệu thành các bản tin JSON chuẩn hóa và truyền về **Gateway Linux i.MX6** qua mạng nội bộ (Wi-Fi/MQTT/HTTP).

Firmware được phát triển bằng ngôn ngữ **C thuần** trên nền tảng **ESP-IDF v5.x** và hệ điều hành thời gian thực **FreeRTOS**, đảm bảo tính ổn định cao, chống tràn bộ nhớ và hoạt động liên tục 24/7.

---

## 🛠️ Kiến trúc phần cứng & Sơ đồ nối dây

### 1. Cảm biến nhiệt độ & độ ẩm SHT3x ($I^2C$)
- **VCC**: Nối chân `3V3` của ESP32 (3.3V)
- **GND**: Nối chân `GND` của ESP32
- **SDA**: Nối chân `GPIO 21` (D21)
- **SCL**: Nối chân `GPIO 22` (D22)

### 2. Cảm biến bụi mịn PMS5003 (UART)
- **VCC (Pin 1)**: Nối chân `VIN` (5V) của ESP32 *(Cần nguồn 5V cho quạt laser)*
- **GND (Pin 2)**: Nối chân `GND` của ESP32
- **TX (Pin 5)**: Nối chân `GPIO 16` (RX2) của ESP32

---

## 📡 Định dạng bản tin JSON chuẩn (Schema M0/M1)

Bản tin gửi từ ESP32 tuân thủ nghiêm ngặt Schema đã thống nhất với Gateway để vượt qua bộ lọc `validator.py` và hỗ trợ cơ chế chống trùng lặp dữ liệu (**Idempotency / Deduplication**) trên Gateway:

```json
{
  "schema_version": 1,
  "node_id": "esp32_01",
  "message_id": "esp32_01-000042",
  "timestamp": "2026-11-09T07:20:00Z",
  "sensors": {
    "temperature_c": 28.35,
    "humidity_pct": 65.20,
    "pm25_ug_m3": null,
    "co2_ppm": null
  }
}
```

*Ghi chú*: Cảm biến nào chưa kết nối hoặc đang chờ lắp đặt ở các mốc sau sẽ được gán giá trị `null` (tuyệt đối không dùng số `0` theo quy chuẩn thiết kế của đề tài).

---

## 🚀 Hướng dẫn biên dịch & Nạp code (PlatformIO)

Yêu cầu: Đã cài đặt [PlatformIO Core](https://platformio.org/) hoặc PlatformIO extension trên VS Code.

1. Di chuyển vào thư mục firmware:
   ```bash
   cd firmware_esp32
   ```

2. Biên dịch và nạp firmware xuống kit ESP32:
   ```bash
   pio run -t upload
   ```

3. Mở Serial Monitor theo dõi dữ liệu (Baud rate: 115200):
   ```bash
   pio device monitor
   ```

---

## 📊 Cấu trúc thư mục

```
.
├── README.md                                    # Tài liệu giới thiệu tổng quan dự án
└── firmware_esp32/                              # Mã nguồn firmware PlatformIO (ESP-IDF)
    ├── platformio.ini                           # Cấu hình môi trường ESP-IDF esp32dev
    ├── CMakeLists.txt                           # Cấu hình CMake tổng
    ├── BAO_CAO_M2_PHAN_HOANG_ESP32_FIRMWARE.md  # Báo cáo tiến độ Mốc M2 chính thức
    ├── HD_DAU_NOI_VA_TEST.md                    # Cẩm nang đấu nối và test cảm biến
    └── src/
        ├── CMakeLists.txt
        └── main.c                               # Mã nguồn chính (FreeRTOS, Drivers, JSON)
```

---

## 👨‍💻 Thông tin tác giả
- **Sinh viên thực hiện**: Phan Xuân Hoàng
- **MSSV**: 24520566
- **Lớp**: Kỹ thuật Máy tính - Khoa KTMT, Trường ĐH Công nghệ Thông tin (ĐHQG-HCM)
- **Email**: 24520566@gm.uit.edu.vn
