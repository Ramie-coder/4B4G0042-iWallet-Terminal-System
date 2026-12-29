
iWallet Terminal System (v2.2 嵌入式模擬支付練習專案)

本專案最初為課餘練習的 C++ 終端機錢包程式（v1.0 - v1.7），後續參考網路開源範例與技術文件，嘗試將功能移植至 ESP32-S3-N16R8 微控制器（v2.0 - v2.2），練習軟硬體整合、網路 API 串接與基礎資料加密。

🛠 硬體規格與軟體環境需求

• 核心微控制器：ESP32-S3-N16R8（雙核心 Xtensa® 32-bit LX7 @ 240MHz、16MB SPI Flash、8MB Octal PSRAM）
• 開發環境：Arduino IDE 2.x（開發板核心套件：esp32 by Espressif Systems v3.x）
• 相依函式庫：ArduinoJson v7.x（內建 WiFi.h、WiFiClientSecure.h、WebServer.h、Preferences.h、mbedtls/aes.h）

🚀 實作功能與架構說明

1. 物件導向與資料結構練習（v1.0 - v1.7 核心延續）
	• 以抽象基底類別 WalletItem 衍生 iPayTransaction（支出）與 CloudTransfer（儲值）練習 Runtime 多型。
	• 運用 std::vector、std::set（綁定卡片去重）、std::map（消費佔比統計）與 std::sort 時間戳記排序。
	• 交易序列化採用 \t（Tab）分隔並過濾控制字元，避免商家或卡片名稱包含逗號（,）時造成欄位錯位。
2. NVS 資料加密儲存
	• 參考 mbedTLS 文件實作 AES-128-CBC 加密，首次開機隨機產生金鑰並存入 Flash NVS，將交易紀錄加密後保存。
3. NTP 網路校時、匯率 API 串接與本地 POS 網頁介面（v2.1 - v2.2）
	• 透過 configTime() 同步台灣標準時間（UTC+8）作為交易時間戳記。
	• 透過 HTTPS 連線串接 ExchangeRate-API 公開匯率端點（https://open.er-api.com/v6/latest/TWD），支援 TWD / JPY / USD 即時匯率換算（本練習專案於連線時略過伺服器憑證驗證，僅作功能展示用途）。
	• 終端機每次開機動態生成 6 位數安全授權碼（Token），驗證 /pay 與 /reset API 請求；本地前端網頁（index.html）採用 DOM textContent 渲染以防範基礎 XSS 注入，提供模擬感應支付操作介面。

📋 部署與使用步驟

1. 設定 Wi-Fi 連線：開啟 main.cpp，將 WIFI_SSID 與 WIFI_PASS 修改為您的 2.4GHz Wi-Fi 名稱與密碼（若使用 iPhone 個人熱點，請開啟「最大化相容性」）。
2. 燒錄韌體：於 Arduino IDE 選擇開發板 ESP32S3 Dev Module 並上傳程式碼。
3. 取得 IP 與安全 Token：開啟序列埠監控視窗（115200 baud），記錄終端機取得的區域網路 IP 位址與開機生成的 6 位數 Token。
4. 開啟前端 POS 網頁：開啟 index.html（若由 HTTPS 環境開啟本地 HTTP 端點，請於瀏覽器網站設定中允許不安全內容，或直接於本機開啟 index.html），輸入 IP 與 Token 即可進行模擬支付與消費佔比檢視。

📄 授權與資料來源聲明

• 本專案採用 MIT License 開源授權。
• 即時匯率數據來源：ExchangeRate-API。
• 本專案為個人學習與功能模擬練習作品，非商業金融或 Apple Pay 官方簽章系統。
