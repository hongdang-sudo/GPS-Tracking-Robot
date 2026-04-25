# Firebase Robot Car Waypoint Navigator

Project này dùng cho robot STM32 + ESP32:

```text
Web Flask / Leaflet
  ↓ gửi waypoint
Firebase Realtime Database
  ↓ ESP32 đọc command
ESP32
  ↓ UART binary AA55 packet
STM32

STM32 GPS hiện tại
  ↓ UART text TEL,...
ESP32
  ↓ upload Firebase /current
Web hiển thị sticker 🚗 trên bản đồ
```

## 1. File trong project

```text
app.py                              Flask backend + Firebase REST + OSRM proxy
templates/index.html                Giao diện bản đồ + sticker oto hiện vị trí GPS
esp32_firebase_bridge.ino           Code ESP32 đọc Firebase/gửi UART/nhận GPS
stm32_examples/stm32_telemetry_example.c  Mẫu STM32 gửi GPS hiện tại sang ESP32
firebase_rules_test.json            Rules test cho Realtime Database
requirements.txt                    Thư viện Python
run.bat                             Chạy nhanh trên Windows
```

## 2. Cài và chạy web

```bash
pip install -r requirements.txt
python app.py
```

Mở:

```text
http://127.0.0.1:5000
```

## 3. Firebase Realtime Database

Database URL của bạn:

```text
https://fir-143ab-default-rtdb.firebaseio.com
```

Rules test:

```json
{
  "rules": {
    "robots": {
      "$robotId": {
        ".read": true,
        ".write": true
      }
    }
  }
}
```

Rules này chỉ dùng để test. Khi chạy thật cần khóa lại bằng token/Auth.

## 4. Node dữ liệu Firebase

Web gửi waypoint xuống:

```text
/robots/robot01/command
```

Dạng dữ liệu:

```json
{
  "seq": 1777112237,
  "protocol": "AA55-v2-float32",
  "packet_hex": "AA550019...FFFE",
  "point_count": 25,
  "byte_count": 357,
  "created_at": 1777112237,
  "source": "flask-web"
}
```

ESP32 upload GPS hiện tại lên:

```text
/robots/robot01/current
```

Dạng dữ liệu:

```json
{
  "lat": 18.7592110,
  "lng": 105.6936400,
  "fix": 1,
  "sats": 10,
  "heading": 82.5,
  "speed": 0.40,
  "source": "stm32-uart",
  "updated_ms": 1234567
}
```

Web đọc node `current` mỗi 1.5 giây và hiển thị sticker 🚗 trên bản đồ.

## 5. ESP32

Trong `esp32_firebase_bridge.ino`, sửa:

```cpp
const char* WIFI_SSID = "TEN_WIFI";
const char* WIFI_PASS = "MAT_KHAU_WIFI";

const char* FIREBASE_DB_URL = "https://fir-143ab-default-rtdb.firebaseio.com";
const char* ROBOT_ID = "robot01";
```

Kết nối UART:

```text
ESP32 GPIO17 TX2  → STM32 UART_RX
ESP32 GPIO16 RX2  ← STM32 UART_TX
ESP32 GND         ↔ STM32 GND
```

Baudrate:

```text
115200
```

Mở Serial Monitor baud 115200 để xem log.

## 6. STM32 gửi GPS hiện tại về web

STM32 cần gửi dòng text sang ESP32:

```text
TEL,lat,lng,fix,sats,heading,speed\n
```

Ví dụ:

```text
TEL,18.7592110,105.6936400,1,10,82.5,0.40
```

Có mẫu trong:

```text
stm32_examples/stm32_telemetry_example.c
```

## 7. Protocol waypoint gửi xuống STM32

ESP32 nhận `packet_hex`, decode thành binary rồi gửi nguyên xuống STM32.

Format:

```text
AA 55
N: uint16 big-endian
point[i]: lat(float32 LE) + lng(float32 LE) + heading(float32 LE) + dist(uint16 LE)
checksum XOR từ byte N đến cuối point
FF FE
```

Tổng byte:

```text
7 + N * 14
```

## 8. Quy trình test

1. Chạy web.
2. Nhập Firebase DB URL và Robot ID.
3. Bấm `PING FIREBASE`.
4. Chọn waypoint trên bản đồ.
5. Bấm `SEND VIA FIREBASE`.
6. Kiểm tra Firebase có `/robots/robot01/command`.
7. Nạp ESP32.
8. ESP32 đọc command và gửi xuống STM32.
9. STM32 gửi `TEL,...` về ESP32.
10. Web thấy sticker 🚗 di chuyển theo GPS hiện tại.
