#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <WebServer.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <esp_random.h>
#include <time.h>
#include <math.h>
#include "mbedtls/aes.h"
#include <vector>
#include <string>
#include <map>
#include <set>
#include <algorithm>
#include <sstream>

// ==========================================
// [v2.2] Wi-Fi、NTP 校時與匯率設定
// ==========================================
const char* WIFI_SSID = "YOUR_WIFI_SSID";
const char* WIFI_PASS = "YOUR_WIFI_PASSWORD";
const char* FX_API_URL = "https://open.er-api.com/v6/latest/TWD";  // 匯率來源: exchangerate-api.com

#ifndef LED_BUILTIN
#define LED_BUILTIN 48
#endif

const int INITIAL_BALANCE = 45200;
const int MAX_BALANCE = 1000000000;
const double MAX_AMOUNT = 10000000.0;
const size_t MAX_FIELD_BYTES = 60;

WebServer server(80);
Preferences nvs;
float rateUSD = 0.0302f, rateJPY = 4.9155f;
String apiSessionToken;  // 每次開機重新產生
int failedAuth = 0;
unsigned long lockStart = 0;

void triggerLED(int times = 2) {
    for (int i = 0; i < times; ++i) {
        digitalWrite(LED_BUILTIN, HIGH); delay(90);
        digitalWrite(LED_BUILTIN, LOW);  delay(90);
    }
}

// 台灣時間 (NTP UTC+8)
std::string getCurrentTimestamp() {
    struct tm timeinfo;
    if (!getLocalTime(&timeinfo, 1000)) return "時間未同步";
    char buf[20];
    strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M", &timeinfo);
    return std::string(buf);
}

// 移除會破壞紀錄格式的 Tab 與換行
std::string sanitizeField(std::string s) {
    for (char& c : s) {
        if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    }
    return s;
}

// ==========================================
// AES-128-CBC：隨機金鑰存於 NVS，每次寫入使用新的 IV
// 注意：未啟用 Flash/NVS 加密時，能讀取 Flash 的人仍可取得金鑰
// ==========================================
class AES128Cipher {
    unsigned char key[16] = {0};
    bool ready = false;

public:
    // 須在 Wi-Fi 啟動後呼叫，硬體亂數才有足夠的隨機性
    bool begin(Preferences& store, bool hasData) {
        if (store.isKey("aes_key")) {
            ready = store.getBytes("aes_key", key, sizeof(key)) == sizeof(key);
        } else if (!hasData) {
            esp_fill_random(key, sizeof(key));
            ready = store.putBytes("aes_key", key, sizeof(key)) == sizeof(key);
        }
        return ready;
    }

    // 輸出格式: IV (16 bytes) + 密文
    std::vector<unsigned char> encrypt(const std::string& plain) {
        if (!ready) return {};
        size_t paddedLen = (plain.length() / 16 + 1) * 16;
        std::vector<unsigned char> input(paddedLen, (unsigned char)(paddedLen - plain.length()));
        memcpy(input.data(), plain.data(), plain.length());

        std::vector<unsigned char> output(16 + paddedLen);
        esp_fill_random(output.data(), 16);
        unsigned char iv[16];
        memcpy(iv, output.data(), 16);

        mbedtls_aes_context aes;
        mbedtls_aes_init(&aes);
        int rc = mbedtls_aes_setkey_enc(&aes, key, 128);
        if (rc == 0) {
            rc = mbedtls_aes_crypt_cbc(&aes, MBEDTLS_AES_ENCRYPT, paddedLen, iv,
                                       input.data(), output.data() + 16);
        }
        mbedtls_aes_free(&aes);
        if (rc != 0) return {};
        return output;
    }

    bool decrypt(const std::vector<unsigned char>& data, std::string& plain) {
        if (!ready || data.size() < 32 || data.size() % 16 != 0) return false;
        size_t len = data.size() - 16;
        std::vector<unsigned char> output(len);
        unsigned char iv[16];
        memcpy(iv, data.data(), 16);

        mbedtls_aes_context aes;
        mbedtls_aes_init(&aes);
        int rc = mbedtls_aes_setkey_dec(&aes, key, 128);
        if (rc == 0) {
            rc = mbedtls_aes_crypt_cbc(&aes, MBEDTLS_AES_DECRYPT, len, iv,
                                       data.data() + 16, output.data());
        }
        mbedtls_aes_free(&aes);
        if (rc != 0) return false;

        unsigned char pad = output.back();
        if (pad == 0 || pad > 16) return false;
        for (size_t i = len - pad; i < len; ++i) {
            if (output[i] != pad) return false;
        }
        plain.assign(reinterpret_cast<char*>(output.data()), len - pad);
        return true;
    }
};

// 僅供讀取舊版 (XOR) 紀錄，搬移後即不再使用
std::string legacyXorDecode(std::string data) {
    static const unsigned char k[24] = {
        0x4A, 0x61, 0x73, 0x6F, 0x6E, 0x5F, 0x43, 0x2B,
        0x2B, 0x5F, 0x69, 0x57, 0x61, 0x6C, 0x6C, 0x65,
        0x74, 0x5F, 0x53, 0x65, 0x63, 0x75, 0x72, 0x65
    };
    for (size_t i = 0; i < data.length(); ++i) {
        data[i] = data[i] ^ k[i % 24] ^ (i * 13 % 256);
    }
    return data;
}

// ==========================================
// 1. 類別繼承架構 (Runtime 多型模型)
// ==========================================
class WalletItem {
protected:
    std::string timestamp, merchant;
    int amount;
public:
    WalletItem(std::string t, int a, std::string m) : timestamp(t), merchant(m), amount(a) {}
    virtual ~WalletItem() = default;
    std::string getTimestamp() const { return timestamp; }
    int getAmount() const { return amount; }
    std::string getMerchant() const { return merchant; }
    virtual void showReceipt() const = 0;
    virtual std::string getType() const = 0;
    virtual std::string getDetailAttribute() const = 0;
};

class iPayTransaction : public WalletItem {
    std::string creditCard;
public:
    iPayTransaction(std::string t, int a, std::string m, std::string card)
        : WalletItem(t, a, m), creditCard(card) {}
    void showReceipt() const override {
        Serial.printf(" [💸 支出] %s | -%5d TWD | %-14s | 卡: %s\n",
                      timestamp.c_str(), amount, merchant.c_str(), creditCard.c_str());
    }
    std::string getType() const override { return "IPAY_SPEND"; }
    std::string getDetailAttribute() const override { return creditCard; }
};

class CloudTransfer : public WalletItem {
    std::string bankSource;
public:
    CloudTransfer(std::string t, int a, std::string m, std::string bank)
        : WalletItem(t, a, m), bankSource(bank) {}
    void showReceipt() const override {
        Serial.printf(" [📥 收入] %s | +%5d TWD | %-14s | 銀: %s\n",
                      timestamp.c_str(), amount, merchant.c_str(), bankSource.c_str());
    }
    std::string getType() const override { return "CLOUD_TRF"; }
    std::string getDetailAttribute() const override { return bankSource; }
};

// ==========================================
// 2. 非阻塞式序列埠讀取
// ==========================================
std::string readLine() {
    while (Serial.available() == 0) {
        server.handleClient();
        delay(5);
    }
    String s = Serial.readStringUntil('\n');
    s.trim();
    return std::string(s.c_str());
}

int getValidInt() {
    while (true) {
        std::string in = readLine();
        if (in.empty()) continue;
        bool ok = in.length() <= 9;  // 避免數值溢位
        for (char c : in) {
            if (!isdigit((unsigned char)c)) ok = false;
        }
        if (ok) return atoi(in.c_str());
        Serial.print("❌ 輸入無效，請重新輸入 (最多 9 位數字): ");
    }
}

// ==========================================
// 3. iWallet 核心管理器
// ==========================================
class iWalletManager {
    std::vector<WalletItem*> records;
    std::set<std::string> cards;
    AES128Cipher cipher;
    int balance = INITIAL_BALANCE;
    String lastCipherPreview = "AES128-READY";
    bool storageOk = false;  // 讀取失敗時停止寫入，避免覆蓋原資料

    static String toHex(const unsigned char* data, size_t len) {
        String out;
        char buf[3];
        for (size_t i = 0; i < len; ++i) {
            snprintf(buf, sizeof(buf), "%02X", data[i]);
            out += buf;
        }
        return out;
    }

    void addRecord(const std::string& type, const std::string& ts, int amt,
                   const std::string& attr, const std::string& merch) {
        if (type == "IPAY_SPEND") {
            records.push_back(new iPayTransaction(ts, amt, merch, attr));
            cards.insert(attr);
            balance -= amt;
        } else if (type == "CLOUD_TRF") {
            records.push_back(new CloudTransfer(ts, amt, merch, attr));
            balance += amt;
        }
    }

    void parseRecords(const std::string& text, char delim) {
        std::stringstream ss(text);
        std::string line;
        while (std::getline(ss, line)) {
            std::stringstream ls(line);
            std::string type, ts, amtS, attr, merch;
            std::getline(ls, type, delim);
            std::getline(ls, ts, delim);
            std::getline(ls, amtS, delim);
            std::getline(ls, attr, delim);
            std::getline(ls, merch);  // 剩餘內容全部視為商家名稱
            int amt = atoi(amtS.c_str());
            if (amt > 0) addRecord(type, ts, amt, attr, merch);
        }
    }

    // 將舊版 XOR 紀錄搬移到 AES 格式
    void migrateLegacy() {
        Preferences old;
        if (!old.begin("iwallet_v2", true)) return;

        std::string enc;
        size_t len = old.isKey("secure_blob") ? old.getBytesLength("secure_blob") : 0;
        if (len > 0) {
            enc.resize(len);
            old.getBytes("secure_blob", &enc[0], len);
        } else if (old.isKey("secure_data")) {
            String s = old.getString("secure_data", "");
            enc.assign(s.c_str(), s.length());
        }
        old.end();
        if (enc.empty()) return;

        parseRecords(legacyXorDecode(enc), ',');
        if (!records.empty() && syncToNVS()) {
            clearLegacy();
            Serial.printf("✅ 已搬移 %u 筆舊版紀錄\n", (unsigned)records.size());
        }
    }

    void clearLegacy() {
        Preferences old;
        if (old.begin("iwallet_v2", false)) {
            old.clear();
            old.end();
        }
    }

    void clearMemory() {
        for (auto i : records) delete i;
        records.clear();
        cards.clear();
        balance = INITIAL_BALANCE;
    }

    std::map<std::string, int> spendByCard(int& spend, int& income) const {
        std::map<std::string, int> stats;
        spend = 0;
        income = 0;
        for (const auto& i : records) {
            if (i->getType() == "IPAY_SPEND") {
                spend += i->getAmount();
                stats[i->getDetailAttribute()] += i->getAmount();
            } else {
                income += i->getAmount();
            }
        }
        return stats;
    }

public:
    ~iWalletManager() {
        for (auto i : records) delete i;
    }

    void loadFromNVS() {
        if (!nvs.begin("iwallet_aes", false)) {
            Serial.println("❌ NVS 開啟失敗");
            return;
        }
        size_t len = nvs.isKey("aes_blob") ? nvs.getBytesLength("aes_blob") : 0;
        if (!cipher.begin(nvs, len > 0)) {
            Serial.println("❌ AES 金鑰讀取失敗，暫停交易");
            return;
        }
        if (len == 0) {
            storageOk = true;
            migrateLegacy();
            return;
        }
        std::vector<unsigned char> blob(len);
        std::string plain;
        if (nvs.getBytes("aes_blob", blob.data(), len) != len || !cipher.decrypt(blob, plain)) {
            Serial.println("❌ 紀錄解密失敗，暫停交易 (可用 /reset 清除)");
            return;
        }
        parseRecords(plain, '\t');
        lastCipherPreview = toHex(blob.data() + 16, 8);
        storageOk = true;
    }

    bool syncToNVS() {
        if (!storageOk) return false;
        std::stringstream ss;
        for (const auto& i : records) {
            ss << i->getType() << "\t" << i->getTimestamp() << "\t" << i->getAmount() << "\t"
               << sanitizeField(i->getDetailAttribute()) << "\t"
               << sanitizeField(i->getMerchant()) << "\n";
        }
        std::vector<unsigned char> blob = cipher.encrypt(ss.str());
        if (blob.empty() || nvs.putBytes("aes_blob", blob.data(), blob.size()) != blob.size()) {
            Serial.println("❌ Flash NVS 寫入失敗");
            return false;
        }
        lastCipherPreview = toHex(blob.data() + 16, 8);
        triggerLED(2);
        return true;
    }

    int getBalance() const { return balance; }

    void printCards() const {
        if (cards.empty()) {
            Serial.println(" [💳] 尚未綁定卡片");
            return;
        }
        int c = 1;
        for (const auto& k : cards) Serial.printf(" [💳 %d] %s | 已連線\n", c++, k.c_str());
    }

    bool processTx(const std::string& type, const std::string& tStr, double rawAmt,
                   const std::string& curr, std::string attr, std::string merch) {
        if (!storageOk) return false;
        if (type != "IPAY_SPEND" && type != "CLOUD_TRF") return false;
        if (curr != "TWD" && curr != "JPY" && curr != "USD") return false;
        if (!isfinite(rawAmt) || rawAmt <= 0 || rawAmt > MAX_AMOUNT) return false;
        if (attr.empty() || attr.length() > MAX_FIELD_BYTES || merch.length() > MAX_FIELD_BYTES) return false;

        double converted = rawAmt;
        if (curr == "JPY") converted = rawAmt / rateJPY;
        if (curr == "USD") converted = rawAmt / rateUSD;
        if (converted > MAX_BALANCE) return false;
        int twd = (int)lround(converted);
        if (twd <= 0) return false;
        if (type == "IPAY_SPEND" && balance < twd) return false;
        if (type == "CLOUD_TRF" && twd > MAX_BALANCE - balance) return false;

        attr = sanitizeField(attr);
        merch = sanitizeField(merch);
        if (curr != "TWD") {
            char note[32];
            snprintf(note, sizeof(note), curr == "USD" ? " (%.2f %s)" : " (%.0f %s)", rawAmt, curr.c_str());
            merch += note;
        }

        bool newCard = type == "IPAY_SPEND" && cards.count(attr) == 0;
        addRecord(type, tStr, twd, attr, merch);
        if (!syncToNVS()) {  // 寫入失敗就復原
            delete records.back();
            records.pop_back();
            balance += (type == "IPAY_SPEND") ? twd : -twd;
            if (newCard) cards.erase(attr);
            return false;
        }
        records.back()->showReceipt();
        return true;
    }

    void executeCliTx(int choice) {
        Serial.print(choice == 1 ? "付款卡片名稱: " : "來源銀行名稱: ");
        std::string attr = readLine();
        Serial.println(attr.c_str());

        Serial.print(choice == 1 ? "消費商家名稱: " : "儲值備註說明: ");
        std::string merch = readLine();
        Serial.println(merch.c_str());

        Serial.print("結帳幣別 [1.TWD | 2.JPY | 3.USD]: ");
        int c = getValidInt();
        Serial.println(c);
        if (c < 1 || c > 3) {
            Serial.println("❌ 幣別選項無效\n");
            return;
        }
        std::string curr = (c == 2) ? "JPY" : (c == 3 ? "USD" : "TWD");

        Serial.printf("金額 (%s): ", curr.c_str());
        int amt = getValidInt();
        Serial.println(amt);

        if (processTx(choice == 1 ? "IPAY_SPEND" : "CLOUD_TRF", getCurrentTimestamp(), amt, curr, attr, merch)) {
            Serial.printf("✅ 寫入成功，餘額: $%d TWD\n", balance);
        } else {
            Serial.println("❌ 交易失敗 (餘額不足、輸入無效或寫入失敗)\n");
        }
    }

    void showStatement() {
        if (records.empty()) {
            Serial.println(" 目前無任何交易明細。");
            return;
        }
        std::stable_sort(records.begin(), records.end(), [](const WalletItem* a, const WalletItem* b) {
            return a->getTimestamp() < b->getTimestamp();
        });
        Serial.println("\n--- 📜 iWallet 歷史對帳單 ---");
        for (const auto& i : records) i->showReceipt();
    }

    void showAnalysis() {
        int spend, income;
        std::map<std::string, int> stats = spendByCard(spend, income);

        Serial.printf("\n=== 📊 iWallet v2.2 匯率與消費分析 (1 TWD = %.4f USD | %.4f JPY) ===\n", rateUSD, rateJPY);
        Serial.printf(" 淨資產: $%d TWD (≈ $%.2f USD) | 支出: $%d | 儲值: $%d\n",
                      balance, balance * rateUSD, spend, income);
        for (const auto& p : stats) {
            double pct = (spend > 0) ? ((double)p.second / spend) * 100.0 : 0.0;
            Serial.printf(" * %-12s : $%6d TWD (%5.1f%%) ", p.first.c_str(), p.second, pct);
            for (int k = 0; k < 20; ++k) Serial.print(k < (int)(pct / 5) ? "█" : "░");
            Serial.println();
        }
    }

    bool resetAll() {
        clearMemory();
        clearLegacy();
        if (nvs.isKey("aes_blob") && !nvs.remove("aes_blob")) return false;
        nvs.remove("aes_key");
        storageOk = cipher.begin(nvs, false);  // 產生新金鑰
        lastCipherPreview = "AES128-RESET";
        triggerLED(3);
        return storageOk;
    }

    String toJson() const {
        int spend, income;
        std::map<std::string, int> stats = spendByCard(spend, income);

        JsonDocument doc;
        doc["balance"] = balance;
        doc["usdBalance"] = round(balance * rateUSD * 100.0) / 100.0;
        doc["jpyBalance"] = (long long)(balance * (double)rateJPY);
        doc["rateUSD"] = rateUSD;
        doc["rateJPY"] = rateJPY;
        doc["cipherHex"] = lastCipherPreview;
        doc["totalSpend"] = spend;
        doc["totalIncome"] = income;

        JsonArray arr = doc["stats"].to<JsonArray>();
        for (const auto& p : stats) {
            JsonObject obj = arr.add<JsonObject>();
            obj["card"] = p.first.c_str();
            obj["amount"] = p.second;
            obj["pct"] = (spend > 0) ? round(((double)p.second / spend) * 1000.0) / 10.0 : 0.0;
        }

        String out;
        serializeJson(doc, out);
        return out;
    }
};

iWalletManager wallet;

void fetchRates() {
    if (WiFi.status() != WL_CONNECTED) return;

    WiFiClientSecure client;
    client.setInsecure();  // 不驗證伺服器憑證，僅供展示
    HTTPClient http;
    if (!http.begin(client, FX_API_URL)) return;

    if (http.GET() == 200) {
        JsonDocument doc;
        if (!deserializeJson(doc, http.getString())) {
            float usd = doc["rates"]["USD"] | 0.0f;
            float jpy = doc["rates"]["JPY"] | 0.0f;
            if (usd > 0 && jpy > 0) {
                rateUSD = usd;
                rateJPY = jpy;
                Serial.printf("🌐 匯率同步: 1 TWD = %.4f USD | %.4f JPY\n", rateUSD, rateJPY);
            }
        }
    }
    http.end();
}

void sendCORS() {
    server.sendHeader("Access-Control-Allow-Origin", "*");
    server.sendHeader("Access-Control-Allow-Methods", "GET, OPTIONS");
}

void sendError(int code, const char* message) {
    JsonDocument doc;
    doc["error"] = message;
    String out;
    serializeJson(doc, out);
    server.send(code, "application/json", out);
}

// 連續 5 次錯誤後鎖定 60 秒
bool checkAuthToken() {
    if (failedAuth >= 5) {
        if (millis() - lockStart < 60000UL) {
            sendError(429, "嘗試次數過多，請 60 秒後再試");
            return false;
        }
        failedAuth = 0;
    }
    if (!server.hasArg("token") || server.arg("token") != apiSessionToken) {
        if (++failedAuth >= 5) lockStart = millis();
        sendError(401, "Token 驗證失敗");
        return false;
    }
    failedAuth = 0;
    return true;
}

void handleOptions() {
    sendCORS();
    server.send(204);
}

void handleStatus() {
    sendCORS();
    if (!checkAuthToken()) return;
    server.send(200, "application/json", wallet.toJson());
}

void handlePay() {
    sendCORS();
    if (!checkAuthToken()) return;
    std::string type = server.arg("type").c_str();
    std::string merch = server.hasArg("merchant") ? server.arg("merchant").c_str() : "模擬感應消費";
    std::string card = server.hasArg("card") ? server.arg("card").c_str() : "國泰CUBE";
    std::string curr = server.hasArg("currency") ? server.arg("currency").c_str() : "TWD";
    double amt = server.arg("amount").toDouble();

    if (wallet.processTx(type, getCurrentTimestamp(), amt, curr, card, merch)) {
        server.send(200, "application/json", wallet.toJson());
    } else {
        sendError(400, "交易參數無效、餘額不足或寫入失敗");
    }
}

void handleReset() {
    sendCORS();
    if (!checkAuthToken()) return;
    if (wallet.resetAll()) {
        server.send(200, "application/json", wallet.toJson());
    } else {
        sendError(500, "重置失敗");
    }
}

void setup() {
    Serial.begin(115200);
    pinMode(LED_BUILTIN, OUTPUT);
    delay(1000);

    WiFi.mode(WIFI_STA);
    WiFi.begin(WIFI_SSID, WIFI_PASS);
    while (WiFi.status() != WL_CONNECTED) {
        delay(500);
        Serial.print(".");
    }

    // Wi-Fi 啟動後才產生金鑰與 Token
    wallet.loadFromNVS();
    apiSessionToken = String(100000 + esp_random() % 900000);

    configTime(8 * 3600, 0, "pool.ntp.org", "time.nist.gov");

    Serial.print("\n✨ iWallet v2.2 啟動 | IP: ");
    Serial.println(WiFi.localIP());
    Serial.println("🔑 Token: " + apiSessionToken + " (請於網頁輸入)");
    fetchRates();

    server.on("/status", HTTP_OPTIONS, handleOptions);
    server.on("/status", HTTP_GET, handleStatus);
    server.on("/pay", HTTP_OPTIONS, handleOptions);
    server.on("/pay", HTTP_GET, handlePay);
    server.on("/reset", HTTP_OPTIONS, handleOptions);
    server.on("/reset", HTTP_GET, handleReset);
    server.begin();
}

void loop() {
    Serial.printf("\n=== iWallet v2.2 | 餘額: $%d TWD | IP: %s | Token: %s ===\n",
                  wallet.getBalance(), WiFi.localIP().toString().c_str(), apiSessionToken.c_str());
    wallet.printCards();
    Serial.println(" ⚙️ 選單: 1.感應消費 | 2.帳戶轉入 | 3.對帳單 | 4.財務分析 | 5.AES-128 同步");
    Serial.print("請輸入 (1-5): ");

    int c = getValidInt();
    Serial.println(c);

    if (c == 1 || c == 2) {
        wallet.executeCliTx(c);
    } else if (c == 3) {
        wallet.showStatement();
    } else if (c == 4) {
        wallet.showAnalysis();
    } else if (c == 5) {
        if (wallet.syncToNVS()) Serial.println("✅ AES-128-CBC 加密同步完成");
    } else {
        Serial.println("❌ 指令錯誤");
    }
}
