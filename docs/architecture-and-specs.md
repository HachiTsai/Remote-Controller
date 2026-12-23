# 工業用無線遙控器系統架構與規格書 (System Architecture & Specs)

## 1. 專案背景與設計規範

本專案旨在研發符合國際工業標準之天車/起重機無線遙控器（Wireless Pendant Remote Controller），遵循下列核心工業規範：
1. **懸吊人體工學與操作拓撲規範（符合 EN ISO 13849-1 / IEC 61508）**：
   - 6 動作按鈕（Up, Down, East, West, North, South）+ 2 輔助按鈕（Start, Horn）+ 頂部蘑菇頭急停開關（E-Stop）。
   - IP65 防塵防水防衝擊規格，LED 狀態指示，雙向通訊機制。
2. **重工業通訊防干擾與安全互鎖規範（PLd / SIL2 等級）**：
   - 重工業起重吊裝高可靠度防護標準。
   - 工業級對向互鎖防護（Motion Interlock）、32-bit 系統唯一安全配對碼、滾動序號防重放攻擊、CRC-16 校驗、RF 斷訊看門狗安全跳脫（Watchdog Fail-Safe）。

---

## 2. 系統架構分層

```
+-------------------------------------------------------------+
| Application Layer: 狀態機 (Standby / Armed / Run / E-Stop)  |
+-------------------------------------------------------------+
| Safety & Interlock: 急停硬體/軟體雙斷、對向按鍵衝突抑制       |
+-------------------------------------------------------------+
| Protocol Layer: 16-Byte 工業封包封裝、序號防重放、CRC16 校驗 |
+-------------------------------------------------------------+
| Driver / Simulation: ESP32 GPIO, I2C OLED, Wokwi, Web V-HMI |
+-------------------------------------------------------------+
```

---

## 3. 通訊協定規範 (Protocol Specification)

所有無線射頻（RF / ESP-NOW / 2.4GHz）封包均採用緊密二進位結構（位元組對齊）：

| 偏移 (Offset) | 欄位名稱 | 型別 | 說明 |
| :--- | :--- | :--- | :--- |
| `0x00 - 0x01` | `sync1, sync2` | `uint8_t[2]` | 同步標頭：`0x53 0x45` (`'SE'`) |
| `0x02 - 0x05` | `systemId` | `uint32_t` | 32-bit 系統唯一配對碼 (防串台) |
| `0x06 - 0x07` | `seqNumber` | `uint16_t` | 滾動序號 (防重放攻擊) |
| `0x08` | `packetType` | `uint8_t` | `0x01`: 心跳, `0x02`: 命令, `0xFF`: 急停 |
| `0x09` | `systemState` | `uint8_t` | `0`: 待機, `1`: 就緒, `2`: 操作中, `3`: 急停, `4`: 互鎖錯誤 |
| `0x0A - 0x0B` | `buttonState` | `uint16_t` | 16-bit 按鍵狀態遮罩 (Bitmask) |
| `0x0C` | `batteryPercent` | `uint8_t` | 電池電量 (0 - 100%) |
| `0x0D - 0x0E` | `checksum` | `uint16_t` | CRC-16-CCITT 多項式校驗碼 |

---

## 4. 虛擬機模擬工作台 (Virtual Machine Simulation)

本專案提供兩套無硬體模擬方案：
1. **Web 虛擬機操作台 (`simulator/index.html`)**：
   - 工業黃黑防摔外殼擬真 UI。
   - 包含可拍下卡死/旋轉復歸的紅色 E-STOP、8 顆動作與輔助按鍵。
   - 模擬 128x64 點陣 OLED 螢幕，具備實時 RF 封包發射與 Hex 監控視窗。
   - 直接用瀏覽器開啟即可進行全邏輯測試。
2. **Wokwi 嵌入式電路模擬器 (`diagram.json` + `wokwi.toml`)**：
   - 模擬 ESP32 + SSD1306 OLED + 按鍵與 LED 指示燈，直接執行編譯後的 C/C++ 韌體二進位檔。

---

## 5. 天車接收主機與電控箱架構 (Receiver Engine & Electrical Cabinet)

接收端引擎（`include/receiver.h`）實作工業起重機配電安全標準：

### 5.1 繼電器矩陣輸出 (Relay Outputs K1 ~ K8)
- **K1 (`RELAY_UP`)**: 捲揚機主鉤上升 (Hoist Up)
- **K2 (`RELAY_DOWN`)**: 捲揚機主鉤下降 (Hoist Down)
- **K3 (`RELAY_EAST`)**: 橫行小車向東 (Trolley East)
- **K4 (`RELAY_WEST`)**: 橫行小車向西 (Trolley West)
- **K5 (`RELAY_NORTH`)**: 縱行大車向北 (Bridge North)
- **K6 (`RELAY_SOUTH`)**: 縱行大車向南 (Bridge South)
- **K7 (`RELAY_HORN`)**: 警報電笛/蜂鳴器 (Buzzer / Horn)
- **K8 (`RELAY_MAIN`)**: 主電源接觸器 (Main Power Contactor KM1)

### 5.2 核心安全防護機制 (Industrial Safety Invariants)
1. **雙重對向互鎖驗證 (Dual Interlock)**：發射端做過按鍵衝突抑制，接收端韌體再次進行位元遮罩互鎖防呆，嚴禁反向接觸器同時吸合短路。
2. **500ms 看門狗超時斷訊安全跳脫 (Watchdog Fail-Safe)**：接收機持續監聽有效 RF 封包，若訊號中斷超過 500ms，自動判定離線並切斷主接觸器（K8 Drop），所有動作全面停機。
3. **衝頂極限開關保護 (Upper Limit Switch)**：當吊鉤碰觸最高限位微動開關時，硬體/軟體立即鎖定上升動能（禁止 K1），但保留下降動能（允許 K2）供操作員倒退脫困。
4. **急停最高優先權 (E-Stop Highest Priority)**：無論當前狀態為何，一旦收到急停封包或急停按鍵按下，主接觸器與動作繼電器瞬間強制斷電。
   - 急停為常閉 (NC) 接點接 GND 並啟用內部上拉：`LOW` 為正常，`HIGH` 為拍下、斷線或接頭脫落。
   - 觸發立即生效，復歸須穩定 20ms；即使瞬間復歸，仍至少送出 3 筆急停封包。
5. **啟動條件 (Start Conditions)**：START 必須是新按下，且所有方向鍵已放開，否則拒絕啟動；接收端也會拒絕夾帶動作的 START 封包。
6. **防彈跳 (Debounce)**：按鍵按下須穩定 20ms 才生效，放開立即生效並立刻發送。發射端邏輯集中於 `include/transmitter.h`，可在 PC 端單元測試。

### 5.3 二段速動作與 1000ms 煞車延遲保護 (2-Speed Detent & Brake Delay Protection)
遵循通用工業起重機雙段按鈕與安全降速保護規範：
1. **二段速按鍵行程 (2-Speed Button Detents)**：
   - **一段速 (1st Speed - Inching / Slow)**：輕按按鍵第一段，接通方向繼電器（例如 K1 閉合），以慢速（35 mm/s）精準微動對位。
   - **二段速 (2nd Speed - Full Speed)**：深按按鍵第二段，採用**吸/吸接點模式**，方向繼電器與二速加速繼電器同時閉合（例如 K1 + K9 閉合），天車以全速（90 mm/s）高速搬運。
2. **1000ms 煞車延遲保護機制 (Brake Delay Protection - BK 接點)**：
   - **齒輪箱防衝擊規範**：當操作員從二速鬆開回到一速時，天車與重物具有龐大旋轉慣性。若立即咬合一速再生煞車，極易造成馬達過載與減速機齒輪斷裂。
   - **安全過渡邏輯**：在由二速回到一速瞬間，接收機**立即跳開所有運動接點（一速與二速繼電器同時斷開 1000ms）**，並接通煞車保護指示（BK 閉合）；待 1.0 秒慣性釋放期滿後，再自動平穩吸上一速接觸器，大幅延長機械與減速機壽命。
   - **非阻塞式架構**：所有計時完全由非阻塞時間戳記（`nowMs < m_brakeDelayUntilMs`）處理，維持 RF 接收機迴圈零延遲。

---

## 6. 2D 工廠動態數位分身 (Digital Twin Simulation)

在 `simulator/index.html` 內嵌整合式天車工廠動態模擬：
- **單檔 Artifact 版**：同一份 HTML 可用瀏覽器直接開啟，也可發佈為 Claude Artifact；支援手機觸控與深淺色。配對碼、同步位元組與機台編號皆為示範值，不等於韌體實際值；按鍵位元遮罩與繼電器定義仍對應 `include/`。
- **側視與俯視圖**：側視圖顯示小車橫行與吊鉤升降，俯視圖顯示大車南北位置（SVG）。
- **貨物吊裝**：吊鉤對準貨物、降到底後上升即掛載；降到地面並續按下降即釋放。
- **失焦保護**：視窗失去焦點或切到背景時，自動放開所有按鍵；急停即使瞬間復歸，仍至少送出 3 筆急停封包。
- **故障注入測試**：提供斷訊 1 秒、CRC 干擾 1 秒與升降同按 1 秒，驗證看門狗、錯誤封包拒收與對向互鎖。

