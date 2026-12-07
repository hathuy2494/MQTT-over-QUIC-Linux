# Đo thời gian bắt tay và độ trễ MQTT trên ESP32-S3

Một firmware chạy trên cả hai ESP32-S3. Máy Linux chạy EMQX 5.8.8 và điều khiển phép đo qua mạng. Các lệnh dưới đây giả sử PC là `192.168.50.10`, ESP A là `.21`, ESP B là `.22`, cổng Ethernet của PC là `enp3s0`. Thay bằng địa chỉ thật của nhóm. Cấu hình này dành cho LAN thí nghiệm riêng.

## Mô hình và điểm đo

```text
ESP A (publisher) ── Wi-Fi ──┐
                            AP riêng ── Ethernet ── PC Linux chạy EMQX
ESP B (subscriber) ─ Wi-Fi ──┘
Đường đi bản tin: A → broker → B. Hai ESP đặt tách nhau.
```

Cả hai ESP dùng MQTT 3.1.1 qua coreMQTT (header thư viện ghi v2.3.1+) và cùng wolfSSL. Nhánh TLS dùng socket TCP và wolfSSL TLS 1.3. Nhánh QUIC dùng ngtcp2, wolfSSL và một stream hai chiều cho MQTT. Hai nhánh xác thực CA, tên `emqx.local` và chỉ chào TLS_AES_128_GCM_SHA256. Mỗi kết nối tạo lại ngữ cảnh TLS, không nạp session cũ hay gửi early data. Cùng SSID, kênh Wi-Fi cố định, chỉ hai ESP dùng AP, PC cắm dây vào cổng LAN. Firmware tắt Wi-Fi modem sleep. Nên giữ nguyên vị trí hai bo và xen kẽ hai transport.

| Kịch bản | Bắt đầu và kết thúc | Kết quả |
|---|---|---|
| S1, chỉ ESP A, NetEm tắt | Sau khi Wi-Fi sẵn sàng và cấu hình TLS đã chuẩn bị, lấy giờ monotonic ngay trước khi tạo socket. TCP dừng khi wolfSSL hoàn tất bắt tay, gồm cả mở TCP. QUIC dừng tại callback handshake hoàn tất của ngtcp2. Mỗi lượt tạo kết nối mới. | Thời gian bắt tay trên A theo µs, trạng thái thành công, lỗi hoặc timeout. S1 kết thúc trước MQTT CONNECT. |
| S2, cả hai ESP | B subscribe QoS 0, nhận SUBACK rồi báo READY. A lấy giờ ngay trước khi gọi publish. B lấy giờ ở đầu callback nhận đủ PUBLISH. | Độ trễ một chiều từ ứng dụng A đến ứng dụng B, tỉ lệ nhận, bản tin trùng, sai số đối chiếu đồng hồ. |

S2 dùng cùng transport ở hai chặng. Mặc định một lượt có 1.000 bản tin JSON đúng 128 byte, chu kỳ mục tiêu 100 ms, topic `quic4iot/espA/data`. Sau khi A gửi xong, bộ điều khiển đợi 10 giây để B nhận nốt. NetEm chỉ lọc gói ra có IP đích là B và cổng nguồn TCP 8883 hoặc UDP 14567 của EMQX. Cổng điều khiển và đồng hồ đi ngoài lớp NetEm. Mức 0% vẫn có độ trễ Wi-Fi tự nhiên.

## 1. Dựng broker trên PC Linux

Cần Git, Python 3.9+, OpenSSL, iproute2 (`ip`, `tc`), Docker Engine cùng Compose v2. Chạy các lệnh sau trong **Terminal Ubuntu/Linux** trên PC nối dây với AP. PC cần truy cập Internet khi tải mã và Docker image. Gán hoặc đặt trước địa chỉ IP của PC và hai ESP qua DHCP reservation trên router.

```bash
git clone https://github.com/hathuy2494/MQTT-over-QUIC.git
cd MQTT-over-QUIC
ip -br -4 addr
python3 emqx/make_certs.py --broker-ip 192.168.50.10
docker compose -f emqx/compose.yaml up -d
docker exec quic1-emqx emqx ctl listeners
```

Lệnh tạo chứng chỉ chỉ chạy lần đầu. Kiểm tra listener SSL TCP 8883 và QUIC UDP 14567 đang chạy. Firmware kết nối IP của PC và kiểm tra tên DNS `emqx.local` trong chứng chỉ đã tạo. Giữ `emqx/certs/ca.key` và `server.key` trên PC broker. Sao chép **duy nhất** chứng chỉ công khai `emqx/certs/ca.crt` sang máy nạp. Bảo đảm máy Linux có giờ hệ thống đúng vì ESP lấy giờ thực của máy này để kiểm tra hạn chứng chỉ.

Cho phép ESP A/B truy cập PC ở TCP 8883, UDP 14567 và UDP 7491 (đồng hồ). PC cần truy cập TCP 7490 trên hai ESP (điều khiển, lấy log). Nếu dùng firewall, chỉ mở các cổng trên card LAN lab. AP phải cho phép ESP liên lạc với máy nối cổng LAN.

## 2. Chuẩn bị firmware một lần trên máy Windows

Dùng **ESP-IDF 5.4.2 Command Prompt**, target `esp32s3`, bo flash từ 4 MB. Ví dụ dưới đây mở từ thư mục cha của checkout. Nếu đã clone trên máy Windows, chuyển vào thư mục `esp` của checkout đó.

```bat
git clone https://github.com/hathuy2494/MQTT-over-QUIC.git
cd MQTT-over-QUIC\esp
python prepare.py "%USERPROFILE%\Downloads\tai-lieu.zip"
copy "%USERPROFILE%\Downloads\ca.crt" ca.crt
python configure.py --ssid "QUIC-LAB" --broker 192.168.50.10
idf.py set-target esp32s3
idf.py build
```

`configure.py` hỏi mật khẩu Wi-Fi, ghi vào `lab_config.h` cục bộ. Cùng cấu hình và cùng CA dùng cho cả hai bo. Khi đổi IP, SSID hoặc CA, chạy lại bước cấu hình/build rồi nạp lại.

**Nguồn thư viện.** `prepare.py` cần bản `tai-lieu.zip` nhóm đang giữ, SHA-256 `524db703502bfb29407a628fda979de8eb1e896f7c49ea7a869ba10fb2e33087`. Script lấy thư viện từ `tai-lieu/reports/ESP32-QUIC/`: coreMQTT, ngtcp2 đã port và wolfSSL 5.8.2~1. Script điều chỉnh đường dẫn CMake và cấu hình little-endian trong bản build, giữ thư viện và giấy phép đi kèm ở `vendor/`. Mã app, transport, đồng bộ giờ và phân tích nằm trong repo này. Cần có đúng ZIP để tái tạo bản build. Nếu dùng ESP-IDF trên Linux, chạy cùng lệnh Python bằng `python3`, dùng `cp` thay cho `copy` và thay đường dẫn tương ứng.

## 3. Nạp và lấy IP của từng ESP

Cắm USB **từng bo** vào máy nạp. Thay COM5 bằng cổng hiển thị trong Device Manager. Lần lượt chạy cùng lệnh cho bo A và bo B.

```bat
idf.py -p COM5 flash monitor
```

Khi thấy `control TCP 192.168.50.21:7490`, ghi IP và dán nhãn bo A. Thoát monitor bằng **Ctrl+]**. Lặp lại cho B, ví dụ `COM6`, IP `.22`. Sau khi nạp, cấp nguồn riêng cho từng bo. Vai trò A/B được gán theo IP ở lệnh chạy bên dưới.

## 4. Chạy thử từ PC Linux

Mở Terminal tại thư mục `MQTT-over-QUIC`. Trong cùng Terminal:

```bash
cd esp
PC=192.168.50.10
A=192.168.50.21
B=192.168.50.22
IF=enp3s0
ip route get "$A"
ip route get "$B"
tc qdisc show dev "$IF"
python3 run.py s1 --broker "$PC" --iface "$IF" --a "$A" --transport tls --count 3
python3 run.py s1 --broker "$PC" --iface "$IF" --a "$A" --transport quic --count 3
python3 run.py s2 --broker "$PC" --iface "$IF" --a "$A" --b "$B" --transport tls --loss 0 --count 10
python3 run.py s2 --broker "$PC" --iface "$IF" --a "$A" --b "$B" --transport quic --loss 0 --count 10
```

Hai lệnh S1 thử 3 lần bắt tay mỗi loại. Hai lệnh S2 gửi 10 bản tin mỗi loại. Kiểm tra `summary.json`: S1 có `n=3`; nếu S2 nhận đủ thì `received_unique=10`. Đây là tiêu chí kiểm tra trên bo của nhóm. Số thực tế phụ thuộc lab. Chỉ mở một runner cho mỗi PC tại một thời điểm. Runner tự mở dịch vụ đồng hồ UDP trong thời gian chạy.

## 5. Chạy phép đo chính

**S1.** Ví dụ 100 kết nối mới trên A cho mỗi transport, NetEm tắt.

```bash
for T in tls quic; do
  python3 run.py s1 --broker "$PC" --iface "$IF" --a "$A" --transport "$T" --count 100 || break
done
```

**S2.** 5 lượt cho mỗi tổ hợp giao thức × mất gói 0/1/5/10%. Lệnh có mất gói cần quyền `sudo tc`. Dùng card mạng dành cho lab, với qdisc mặc định. Runner tạo qdisc riêng cho mỗi lượt có loss và gỡ ở cuối. Nếu card đã có cấu hình qdisc thủ công, chọn card lab khác hoặc phục hồi cấu hình mặc định theo quản trị viên.

```bash
sudo -v
(
  set -e
  for R in 1 2 3 4 5; do
    for LOSS in 0 1 5 10; do
      for T in tls quic; do
        python3 run.py s2 --broker "$PC" --iface "$IF" --a "$A" --b "$B" --transport "$T" --loss "$LOSS" --count 1000
      done
    done
  done
)
```

Có thể dùng `--repeat 5` cho một cấu hình. Nếu PC tắt đột ngột, chạy `tc qdisc show dev "$IF"`. Chỉ khi thấy root `prio 7300:` do bộ đo tạo, gỡ bằng `sudo tc qdisc del dev "$IF" root handle 7300:` trước lượt tiếp theo.

## 6. Xem kết quả và đọc sai số

Mỗi lượt in đường dẫn riêng `runs/<run_id>/`. Trong **Terminal Linux**:

```bash
ls -td runs/* | head
RUN=$(ls -td runs/* | head -1)
cat "$RUN/run.json"
cat "$RUN/summary.json"
python3 analyze.py "$RUN"
```

| Tệp | Nội dung |
|---|---|
| `run.json`, `qdisc-before.txt`, `filter.txt`, `qdisc-end.txt` | Cấu hình và bộ đếm NetEm. Hai tệp sau được tạo khi loss > 0. |
| `A.log`, `B.log` | Log gốc. S1 dùng A. S2 có mẫu đồng hồ và từng bản tin của hai bo, truyền về PC sau cửa sổ nhận. |
| `handshake.csv` | Một dòng mỗi lần bắt tay trên A, có thời gian µs khi thành công và trạng thái. |
| `latency.csv` | Một dòng mỗi lần A publish, lưu số thứ tự, hai timestamp monotonic gốc, mã publish và độ trễ sau quy đổi. Ô nhận trống nếu B thiếu bản tin. |
| `summary.json` | Median, p95, số mẫu. S1 có tỷ lệ bắt tay thành công. S2 có tỷ lệ nhận, số trùng, mẫu âm và số liệu đồng hồ. |

**Quy đồng hồ.** Trước và sau lượt S2, mỗi bo gửi 16 gói thăm dò tới PC. Với mỗi mẫu: t1/t4 là giờ gửi/nhận tại bo, t2/t3 là giờ nhận/gửi tại PC. Script chọn mẫu có RTT mạng thấp nhất trong mỗi cụm hợp lệ (ít nhất ba mẫu), tính `offset = ((t2-t1)+(t3-t4))/2`, rồi nội suy offset theo thời gian của từng bo. Ghép bản tin bằng `run_id` và `seq`. Giá trị báo cáo là `(t_nhận_B + offset_B) - (t_gửi_A + offset_A)`. Xem `clock_path_uncertainty_us` (ước lượng từ nửa RTT của hai bo), độ trôi trước/sau và `negative_samples`. Chênh lệch cùng cỡ sai số đồng bộ cần được nêu khi đánh giá. Script giữ cả mẫu âm trong thống kê, không tự lọc điểm ngoại lai. Tỷ lệ nhận dùng số seq duy nhất nhận được chia cho số publish thành công.

**Khi lượt dừng.** Xem log thô ở thư mục lượt vừa in. Nếu PC không thấy READY, kiểm tra IP hai bo, CA, giờ PC, listener và cổng UDP 7491. Nếu gặp ERROR hoặc mất kết nối điều khiển, log đã thu vẫn ở thư mục đó; chạy lại sẽ có run_id mới. Khi làm xong, dừng broker bằng `docker compose -f ../emqx/compose.yaml down` từ thư mục `esp/`.

## Phạm vi kiểm tra

Đã build và liên kết firmware cho target ESP32-S3 bằng ESP-IDF 5.4.2. Bộ kiểm tra host dùng hai thiết bị giả lập ở mức giao thức điều khiển để kiểm tra thứ tự READY, dịch vụ giờ, ghép bản tin thiếu/trùng và thống kê lỗi S1. Có thể chạy lại bằng lệnh dưới đây trong thư mục esp:

```bash
python3 -m unittest -v test_host
```

Đã kiểm tra bộ lọc TCP/UDP và hoàn nguyên qdisc trong network namespace Linux cô lập. Việc bắt tay, publish/subscribe, mức heap thực tế và độ chính xác đồng hồ trên hai bo vật lý cần được kiểm chứng ở bước 4.
