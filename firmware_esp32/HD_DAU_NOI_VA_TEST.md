# HƯỚNG DẪN ĐẤU NỐI & KIỂM TRA CẢM BIẾN (ESP32 ESP-IDF)

Dự án này đã được cấu hình và lập trình sẵn mã nguồn cho **cả 2 cảm biến**:
- **SHT3x**: Nhiệt độ & Độ ẩm qua giao tiếp I2C.
- **PMS5003**: Bụi mịn PM1.0, PM2.5, PM10 qua giao tiếp UART2.

---

## 1. GIAI ĐOẠN 1: TEST TRƯỚC SHT3x (HÔM NAY)

Hiện tại bạn chỉ có SHT3x, bạn **chỉ cần cắm 4 dây** của SHT3x vào ESP32:

| Chân trên SHT3x | Chân trên ESP32 | Chú thích |
| :--- | :--- | :--- |
| **VCC** (hoặc VIN) | **3V3** | ⚠️ *Chỉ cắm 3.3V, không cắm vào 5V* |
| **GND** | **GND** | Mass chung |
| **SDA** | **GPIO 21** (chân ghi D21) | Dữ liệu I2C |
| **SCL** | **GPIO 22** (chân ghi D22) | Xung nhịp I2C |

### Lệnh nạp và kiểm tra:
1. Nạp code xuống ESP32:
   ```bash
   pio run -t upload
   ```
2. Mở màn hình Serial Monitor:
   ```bash
   pio device monitor
   ```

### Kết quả mong đợi trên màn hình:
Vì chưa cắm PMS5003, hệ thống sẽ báo đang chờ PMS5003 và **vẫn đọc nhiệt độ, độ ẩm SHT3x bình thường**:
```text
========================================
[SHT3x]   Nhiệt độ : 27.85 °C
[SHT3x]   Độ ẩm    : 65.40 %
[PMS5003] Đang chờ gói tin dữ liệu từ cảm biến...
========================================
```

---

## 2. GIAI ĐOẠN 2: KHI CÓ PMS5003 (HÔM SAU)

Khi có thêm cảm biến PMS5003, bạn **KHÔNG CẦN sửa lại một dòng code nào cả**! Đoạn code xử lý PMS5003 đã được tích hợp sẵn hoàn chỉnh trong [`src/main.c`](file:///home/phan-hoang/do_an_1/firmware_esp32/src/main.c).

Bạn chỉ cần cắm thêm PMS5003 vào ESP32 theo bảng sau:

| Chân trên PMS5003 | Chân trên ESP32 | Chú thích |
| :--- | :--- | :--- |
| **Pin 1 (VCC)** | **VIN** (hoặc chân ghi **5V**) | ⚠️ *Bắt buộc 5V để quạt laser hút gió hoạt động* |
| **Pin 2 (GND)** | **GND** | Nối chung mass với ESP32 và SHT3x |
| **Pin 5 (TX)** | **GPIO 16** (chân ghi **RX2** hoặc **D16**) | Chân phát dữ liệu từ PMS5003 vào ESP32 |
| *Pin 4 (RX)* | *GPIO 17 (TX2)* | Tùy chọn, không bắt buộc |

Ngay khi cắm PMS5003 vào nguồn và chân 16, terminal sẽ tự động hiển thị đầy đủ cả 2 cảm biến:
```text
========================================
[SHT3x]   Nhiệt độ : 28.10 °C
[SHT3x]   Độ ẩm    : 64.90 %
[PMS5003] PM1.0    : 12 ug/m3
[PMS5003] PM2.5    : 18 ug/m3
[PMS5003] PM10     : 22 ug/m3
========================================
```
