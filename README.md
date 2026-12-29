
iWallet Terminal System (v2.2 嵌入式軟硬整合收單終端)

本專案歷經 6 個月的系統架構研議與安全重構，將原先於 PC 端開發的純軟體 7 次迭代整合歸檔為 v1.0 - v1.7，並全面升級為基於 ESP32-S3-N16R8 微控制器之 v2.0 - v2.2 軟硬整合跨國感應支付終端系統。

🛠️ 硬體規格與軟體環境需求

• 核心微控制器：ESP32-S3-N16R8（雙核心 Xtensa® 32-bit LX7 @ 240MHz、16MB SPI Flash、8MB Octal PSRAM）
• 開發環境：Arduino IDE 2.x（開發板核心套件：esp32 by Espressif Systems v3.x）
• 相依函式庫：ArduinoJson v7.x（內建 WiFi.h、WiFiClientSecure.h、WebServer.h、Preferences.h、mbedtls/aes.h）

🚀 核心技術架構與安全設計

1. 物件導向多型與強健資料結構（v1.0 - v1.7 核心延續）
	• 以抽象基底類別 WalletItem 衍生 iPayTransaction（支出）與 CloudTransfer（儲值）實現 Runtime 多型。
	• 整合 std::vector、std::set（自動去重綁定卡片）、std::map（消費佔比統計）與 std::sort 時間戳記排序。
	• 交易序列化採用 \t（Tab）分隔並過濾控制字元，允許商家或卡片名稱包含逗號（,）而不致欄位錯位。
2. 硬體級 AES-128-CBC 加密與 Flash NVS 持久化（v2.0 升級）
	• 捨棄明文寫死金鑰，改用晶片出廠唯一的 64-bit eFuse MAC 動態衍生 128-bit 金鑰，呼叫硬體加速 mbedTLS 執行 AES-128-CBC 加密後寫入 Flash NVS 非揮發性分區，實現斷電資料保護與 GPIO LED 狀態指示。
3. NTP 網路校時、HTTPS 跨國匯率與 Token 權限驗證（v2.1 - v2.2 升級）
	• 透過 configTime() 同步台灣標準時間（UTC+8）作為真實交易時間戳記。
	• 串接 ExchangeRate-API 公開匯率端點（https://open.er-api.com/v6/latest/TWD），支援 TWD / JPY / USD 即時匯率換算。
	• 終端機每次開機動態生成 6 位數安全授權碼（Token），所有 /pay 與 /reset API 請求皆須通過 Token 驗證與嚴格交易型別檢查；前端網頁全面採用 DOM textContent 渲染以防範 XSS 注入，並提供明確可控的模擬支付確認介面。

📋 部署與使用步驟

1. 設定 Wi-Fi 連線：開啟 main.cpp，將 WIFI_SSID 與 WIFI_PASS 修改為您的 2.4GHz Wi-Fi 名稱與密碼（若使用 iPhone 個人熱點，請開啟「最大化相容性」）。
2. 燒錄韌體：於 Arduino IDE 選擇開發板 ESP32S3 Dev Module 並上傳程式碼。
3. 取得 IP 與安全 Token：開啟序列埠監控視窗（115200 baud），記錄終端機取得的區域網路 IP 位址 與開機生成的 6 位數 Token。
4. 開啟前端 POS 網頁：開啟 index.html（若由 HTTPS 環境開啟本地 HTTP 端點，請於瀏覽器網站設定中允許不安全內容，或直接於本機開啟 index.html），輸入 IP 與 Token 即可進行跨國感應支付模擬與即時消費佔比視覺化。

📄 授權與資料來源聲明

• 本專案採用 MIT License 開源授權。
• 跨國即時匯率數據來源：ExchangeRate-API。
• 前端感應支付介面為學術專題開發之模擬確認流程，非商業 Apple Pay 官方簽章系統。
