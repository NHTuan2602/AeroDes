# AeroDes — Remote Desktop C++20 cho Windows (không giới hạn thời gian)

Ứng dụng điều khiển máy tính từ xa viết thuần **C++20 + Windows SDK** (không phụ thuộc FFmpeg/OpenSSL/thư viện ngoài), chạy qua **Internet (Tailscale / ZeroTier)** hoặc **LAN**, không giới hạn 10 phút như bản miễn phí.

## Kiến trúc
- **Chụp màn hình:** DXGI Desktop Duplication (60 FPS, tự phục hồi khi đổi độ phân giải/UAC).
- **Chuyển màu & Scale:** Direct3D 11 Video Processor trên GPU (`BGRA ↔ NV12`).
- **Codec video:** Windows Media Foundation H.264 (ưu tiên Hardware NVENC/AMF/QSV, tự fallback sang MS H.264 Software Encoder/Decoder, chế độ Low-Latency, hỗ trợ ép keyframe tức thì khi mất gói).
- **Truyền tải mạng:**
  - **TCP (`TCP_NODELAY`)**: Xác thực mật khẩu + chuột/bàn phím/clipboard/heartbeat + tự động kết nối lại.
  - **UDP (MTU 1200 byte cho Tailscale/ZeroTier)**: Luồng video độ trễ thấp, tự động chuyển sang TCP video nếu mạng chặn UDP.
- **Bảo mật:** Xác thực Challenge-Response **PBKDF2-HMAC-SHA256** (100.000 vòng, không truyền mật khẩu rõ) + mã hóa đầu-cuối **AES-256-GCM** qua Windows CNG (`bcrypt.dll`).

## 1. Chuẩn bị biên dịch (chỉ làm 1 lần)
Cài workload **Desktop development with C++** trong Visual Studio 2022 Installer (gồm MSVC v143 x64 + Windows 10/11 SDK), sau đó chạy:

```powershell
cd C:\Users\tuan\Desktop\AeroDes
.\build.ps1 -Config Release
```

Kết quả tạo ra 2 file độc lập tại `build\Release\`:
- `AeroDesHost.exe` — chạy trên **máy bị điều khiển**
- `AeroDesClient.exe` — chạy trên **máy điều khiển**

## 2. Cài Tailscale để chạy qua khác Wi-Fi / 4G (miễn phí, không cần VPS)
1. Tải và cài **Tailscale** trên cả 2 máy Windows, đăng nhập cùng 1 tài khoản (Google/Microsoft/GitHub).
2. Trên máy bị điều khiển (Host), mở Tailscale để xem IP dạng `100.x.y.z` (ví dụ `100.88.12.5`).
3. Cho phép `AeroDesHost.exe` qua Windows Firewall (cổng mặc định `48100` TCP & UDP).

## 3. Sử dụng

### Trên máy bị điều khiển (Host)
```powershell
.\AeroDesHost.exe --password "MatKhauManhCuaBan" --port 48100 --fps 60 --bitrate 6000
```
Các tùy chọn:
- `--password <chuỗi>` *(bắt buộc)*: mật khẩu truy cập
- `--port <số>`: cổng TCP & UDP (mặc định `48100`)
- `--monitor <chỉ số>`: màn hình muốn chia sẻ (`0`, `1`, ...; mặc định `0`)
- `--fps <số>`: FPS mục tiêu (`15`–`60`; mặc định `60`)
- `--bitrate <kbps>`: tốc độ bit (`1000`–`25000`; mặc định `6000`)
- `--software`: ép dùng software encoder nếu GPU driver có lỗi

Nhấn `Ctrl+C` trên cửa sổ Host để ngắt kết nối ngay lập tức.

### Trên máy điều khiển (Client)
Chạy trực tiếp `AeroDesClient.exe` (hoặc truyền tham số dòng lệnh):
```powershell
.\AeroDesClient.exe --host 100.88.12.5 --port 48100 --password "MatKhauManhCuaBan"
```
- Hộp thoại kết nối cho phép nhập IP Tailscale/LAN, Port, Mật khẩu, FPS, Bitrate và chế độ truyền (`UDP` hoặc `TCP`).
- **3 chế độ chất lượng (chuyển nóng ngay khi đang điều khiển, GPU tự scale trên Host):**
  - `Ctrl + Alt + 1` (hoặc `--preset strong`): **Mạng mạnh** — `1920x1080` (Full HD), `60 fps`, `8000 kbps`
  - `Ctrl + Alt + 2` (hoặc `--preset weak`): **Mạng yếu** — `854x480` (480p), `30 fps`, `1500 kbps`
  - `Ctrl + Alt + 3` (hoặc `--preset game`): **Gameplay** — `1280x720` (720p), `60 fps`, `4500 kbps`
- **Phím tắt hệ thống (`Win+Tab`, `Alt+Tab`, `Win`, `Win+D`, `Alt+F4`):**
  - Tự động bắt bằng Low-Level Keyboard Hook khi cửa sổ `AeroDesClient` đang được focus (`Keys:REMOTE`) để đẩy thẳng sang máy Host, không kích hoạt trên máy cục bộ.
  - `Ctrl + Alt + G`: Bật/tắt chế độ bắt phím hệ thống (`Keys:REMOTE` ↔ `Keys:LOCAL`).
  - `Ctrl + Alt + F`: Bật/tắt toàn màn hình (Fullscreen)
  - `Ctrl + Alt + K`: Yêu cầu gửi lại khung hình gốc (Keyframe) nếu hình bị mờ
  - `Ctrl + Alt + V`: Đồng bộ clipboard từ máy Client sang máy Host
  - `Ctrl + Alt + Q`: Ngắt kết nối & thoát

## 4. Điều khiển từ điện thoại Android & iOS (Web App / PWA)

Để dùng trên **iPhone (Safari)** và **Android (Chrome)** qua 4G/5G hoặc khác Wi-Fi:

1. Cài **Tailscale** (miễn phí trên Windows, App Store, CH Play) và đăng nhập cùng 1 tài khoản trên máy Host và điện thoại.
2. Trên **máy bị điều khiển (Host)**, chạy song song `AeroDesHost.exe` và `AeroDesWeb.exe` (mở thêm Firewall cổng TCP `48180` và `48443`):
   ```powershell
   .\AeroDesHost.exe --password "MatKhauManhCuaBan" --port 48100
   .\AeroDesWeb.exe --host 127.0.0.1:48100 --port 48180 --https-port 48443
   ```
3. Trên **iPhone (Safari)** hoặc **Android (Chrome)**, mở một trong các địa chỉ:
   - **`http://<IP-Tailscale>:48180`** — chạy ngay không cần chứng chỉ (tự dùng giải mã phần cứng fMP4 `ManagedMediaSource` / `MSE`).
   - **`https://<IP-Tailscale>:48443`** *(hoặc chạy `tailscale serve 48180` trên Host để có link `https://<ten-may>.ts.net` chuẩn SSL)* — mở khóa **WebCodecs H.264 60fps** độ trễ thấp nhất.
4. Bấm **Chia sẻ → Thêm vào màn hình chính (Add to Home Screen)** để chạy toàn màn hình giống app native (không giới hạn thời gian, không cần Apple Developer \$99/năm).

**Thao tác cảm ứng trên điện thoại:**
- **Chế độ Trackpad (mặc định):** kéo 1 ngón = di chuột | chạm 1 ngón = click trái | chạm đúp + giữ = kéo thả | chạm 2 ngón = click phải | vuốt 2 ngón = cuộn trang.
- **Chạm trực tiếp:** bấm nút `Trackpad` trên thanh công cụ để chuyển đổi (chạm = click đúng vị trí, nhấn giữ = chuột phải).
- Bấm **thanh trạng thái trên cùng** để ẩn/hiện thanh công cụ: Bàn phím điện thoại (hỗ trợ gõ cả tiếng Việt), `Win`, `Esc`, `Ctrl+C/V`, `Alt+Tab`, mũi tên, Dán chữ, Toàn màn hình.
