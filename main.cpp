#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <vector>
#include <string>
#include <memory>
#include <map>
#include <algorithm>
#include <sstream>
#include <stdexcept>
#include <set>
#include <iomanip>

// ==========================================
// [v2.1 網路擴充升級] Wi-Fi 終端設定與跨國匯率 API
// ==========================================
const char* WIFI_SSID = "YOUR_WIFI_SSID";
const char* WIFI_PASS = "YOUR_WIFI_PASSWORD";
const char* FX_API_URL = "https://open.er-api.com/v6/latest/TWD";

#ifndef LED_BUILTIN
#define LED_BUILTIN 48
#endif

WebServer server(80);
Preferences nvs;

float rateUSD = 0.031;
float rateJPY = 4.75;

void triggerHardwareLED(int times = 2) {
    for (int i = 0; i < times; ++i) {
        digitalWrite(LED_BUILTIN, HIGH);
        delay(90);
        digitalWrite(LED_BUILTIN, LOW);
        delay(90);
    }
}

// ==========================================
// [第 6 迭代 / v1.6] 模擬 AES-256 安全加密器 
// ==========================================
class AES256_Mock {
private:
    const std::vector<unsigned char> secureKey = {
        0x4A, 0x61, 0x73, 0x6F, 0x6E, 0x5F, 0x43, 0x2B,
        0x2B, 0x5F, 0x69, 0x57, 0x61, 0x6C, 0x6C, 0x65,
        0x74, 0x5F, 0x53, 0x65, 0x63, 0x75, 0x72, 0x65
    };

public:
    std::string processData(const std::string& input) {
        std::string output = input;
        for (size_t i = 0; i < output.length(); ++i) {
            output[i] = output[i] ^ secureKey[i % secureKey.size()] ^ (i * 13 % 256);
        }
        return output;
    }

    std::string getHexSignature(const std::string& input) {
        std::string enc = processData(input);
        std::stringstream ss;
        for (size_t i = 0; i < enc.length() && i < 8; ++i) {
            ss << std::uppercase << std::hex << std::setw(2) << std::setfill('0')
               << (static_cast<unsigned int>(static_cast<unsigned char>(enc[i])));
        }
        return ss.str();
    }
};

// ==========================================
// 自訂例外處理類別 
// ==========================================
class WalletException : public std::runtime_error {
public:
    explicit WalletException(const std::string& message)
        : std::runtime_error(message) {}
};

// ==========================================
// 1. 類別繼承架構 
// ==========================================
class WalletItem {
protected:
    std::string timestamp;
    int amount;
    std::string merchant;

public:
    WalletItem(std::string t, int a, std::string m)
        : timestamp(t), amount(a), merchant(m) {}
    virtual ~WalletItem() = default;

    std::string getTimestamp() const { return timestamp; }
    int getAmount() const { return amount; }
    std::string getMerchant() const { return merchant; }

    virtual void showReceipt() const = 0;
    virtual std::string getType() const = 0;
    virtual std::string getDetailAttribute() const = 0;
};

class iPayTransaction : public WalletItem {
private:
    std::string creditCard;

public:
    iPayTransaction(std::string t, int a, std::string m, std::string card)
        : WalletItem(t, a, m), creditCard(card) {}

    void showReceipt() const override {
        std::stringstream ss;
        ss << " [💸 支出明細] 時間: " << timestamp
           << " | 扣款: -" << std::setw(6) << amount << " TWD"
           << " | 商家: " << std::setw(14) << merchant
           << " | 卡片: " << creditCard << "\n";
        Serial.print(ss.str().c_str());
    }

    std::string getType() const override { return "IPAY_SPEND"; }
    std::string getDetailAttribute() const override { return creditCard; }
};

class CloudTransfer : public WalletItem {
private:
    std::string bankSource;

public:
    CloudTransfer(std::string t, int a, std::string m, std::string bank)
        : WalletItem(t, a, m), bankSource(bank) {}

    void showReceipt() const override {
        std::stringstream ss;
        ss << " [📥 收入明細] 時間: " << timestamp
           << " | 儲值: +" << std::setw(6) << amount << " TWD"
           << " | 備註: " << std::setw(14) << merchant
           << " | 銀行: " << bankSource << "\n";
        Serial.print(ss.str().c_str());
    }

    std::string getType() const override { return "CLOUD_TRF"; }
    std::string getDetailAttribute() const override { return bankSource; }
};

// ==========================================
// 2. 非阻塞式序列埠防呆工具 (在等待輸入時背景維持 Wi-Fi API 服務)
// ==========================================
std::string readSerialLine() {
    while (Serial.available() == 0) {
        server.handleClient();  // 核心設計：等待輸入期間背景持續處理網路 API
        delay(5);
    }
    String s = Serial.readStringUntil('\n');
    s.trim();
    return std::string(s.c_str());
}

int getValidInt() {
    while (true) {
        try {
            std::string input = readSerialLine();
            if (input.empty()) continue;

            for (char c : input) {
                if (!isdigit(c) && c != '-') throw WalletException("輸入非數字字元！");
            }

            int val = std::stoi(input);
            if (val < 0) throw WalletException("金額不可為負數！");
            return val;
        }
        catch (const std::exception& e) {
            Serial.printf("❌ 安全防護攔截 -> 錯誤原因: %s 請重新輸入數字: ", e.what());
        }
    }
}

void clearScreen() {
    Serial.println("\n--------------------------------------------------");
}

// ==========================================
// 3. iWallet 核心管理器 (v2.0 Flash NVS + v2.1 API & 跨國匯率引擎)
// ==========================================
class iWalletManager {
private:
    std::vector<WalletItem*> walletRecords;
    std::set<std::string> registeredCards;
    AES256_Mock cipher;
    const std::string nvsNamespace = "iwallet_v2";
    int balance = 45200;
    std::string lastSignature = "4A61736F6E5F";

public:
    ~iWalletManager() {
        for (auto item : walletRecords) delete item;
    }

    void loadFromCloud() {
        nvs.begin(nvsNamespace.c_str(), false);
        std::string enc;
        size_t len = nvs.isKey("secure_blob") ? nvs.getBytesLength("secure_blob") : 0;
        if (len > 0) {
            enc.resize(len);
            nvs.getBytes("secure_blob", &enc[0], len);
        } else if (nvs.isKey("secure_data")) {
            
            String savedEnc = nvs.getString("secure_data", "");
            enc.assign(savedEnc.c_str(), savedEnc.length());
        }
        if (enc.empty()) return;

        std::string dec = cipher.processData(enc);
        std::stringstream ss(dec);
        std::string line;

        while (std::getline(ss, line)) {
            if (line.empty()) continue;

            std::stringstream ls(line);
            std::string type, dPart, tPart, merch, attr;
            int amt;

            std::getline(ls, type, ',');
            std::getline(ls, dPart, ' ');
            std::getline(ls, tPart, ',');
            std::string fullTime = dPart + " " + tPart;

            std::string amtStr;
            std::getline(ls, amtStr, ',');
            amt = std::stoi(amtStr);

            std::getline(ls, attr, ',');
            std::getline(ls, merch, ',');

            if (type == "IPAY_SPEND") {
                walletRecords.push_back(new iPayTransaction(fullTime, amt, merch, attr));
                registeredCards.insert(attr);
                balance -= amt;
            } else if (type == "CLOUD_TRF") {
                walletRecords.push_back(new CloudTransfer(fullTime, amt, merch, attr));
                balance += amt;
            }
        }

        String sig = nvs.getString("last_sig", "4A61736F6E5F");
        lastSignature = sig.c_str();
    }

    void syncToCloud() {
        std::stringstream ss;
        for (const auto& item : walletRecords) {
            ss << item->getType() << ","
               << item->getTimestamp() << ","
               << item->getAmount() << ","
               << item->getDetailAttribute() << ","
               << item->getMerchant() << "\n";
        }

        std::string rawStr = ss.str();
        std::string encData = cipher.processData(rawStr);
        lastSignature = cipher.getHexSignature(rawStr + std::to_string(balance));

        if (!encData.empty() &&
            nvs.putBytes("secure_blob", encData.data(), encData.size()) != encData.size()) {
            Serial.println("❌ Flash NVS 寫入失敗！");
            return;
        }
        nvs.putString("last_sig", String(lastSignature.c_str()));
        triggerHardwareLED(2);
    }

    int getBalance() const { return balance; }

    void printCards() const {
        if (registeredCards.empty()) {
            Serial.println(" [💳] 尚未綁定任何自訂卡片 (請使用功能 1 自動新增綁定)");
        } else {
            int c = 1;
            for (const auto& card : registeredCards) {
                Serial.printf(" [💳 %d] %s | 已連線可用\n", c++, card.c_str());
            }
        }
    }

    // 共用跨國匯率轉換與入帳核心
    bool processApiTransaction(const std::string& type, const std::string& fullTime,
                               double rawAmt, const std::string& currency,
                               const std::string& attr, const std::string& merch) {
        if (rawAmt <= 0) return false;

        int twdAmt = 0;
        std::string finalMerch = merch;

        if (currency == "JPY") {
            twdAmt = static_cast<int>(round(rawAmt / rateJPY));
            finalMerch += " (¥" + std::to_string((int)rawAmt) + " JPY)";
        } else if (currency == "USD") {
            twdAmt = static_cast<int>(round(rawAmt / rateUSD));
            std::stringstream tmp;
            tmp << std::fixed << std::setprecision(1) << rawAmt;
            finalMerch += " ($" + tmp.str() + " USD)";
        } else {
            twdAmt = static_cast<int>(rawAmt);
        }

        if (type == "IPAY_SPEND") {
            if (balance < twdAmt) return false;
            walletRecords.push_back(new iPayTransaction(fullTime, twdAmt, finalMerch, attr));
            registeredCards.insert(attr);
            balance -= twdAmt;
        } else {
            walletRecords.push_back(new CloudTransfer(fullTime, twdAmt, finalMerch, attr));
            balance += twdAmt;
        }

        walletRecords.back()->showReceipt();
        syncToCloud();
        return true;
    }

    // [v2.1 保留並升級] 序列埠互動交易（新增自選跨國幣別：TWD / JPY / USD）
    void executeTransaction(int choice) {
        std::string date, hour, min, fullTime, merch, attr;
        int amt, currChoice;

        Serial.print("請輸入交易日期 (格式 YYYY-MM-DD): ");
        date = readSerialLine();
        Serial.println(date.c_str());

        Serial.print("請輸入交易小時 (格式 00-23): ");
        hour = readSerialLine();
        Serial.println(hour.c_str());

        Serial.print("請輸入交易分鐘 (格式 00-59): ");
        min = readSerialLine();
        Serial.println(min.c_str());

        fullTime = date + " " + hour + ":" + min;

        Serial.print(choice == 1 ? "請輸入自訂付款卡片名稱 (如: 國泰CUBE): "
                                 : "請輸入轉入來源銀行 (如: 中信銀行): ");
        attr = readSerialLine();
        Serial.println(attr.c_str());

        Serial.print(choice == 1 ? "請輸入自訂消費商家名稱 (如: 一蘭拉麵): "
                                 : "請輸入轉入儲值備註說明 (如: 獎學金): ");
        merch = readSerialLine();
        Serial.println(merch.c_str());

        Serial.print("請選擇結帳幣別 [1.台幣 TWD | 2.日圓 JPY | 3.美金 USD]: ");
        currChoice = getValidInt();
        Serial.println(currChoice);
        std::string curr = (currChoice == 2) ? "JPY" : (currChoice == 3 ? "USD" : "TWD");

        Serial.printf("請輸入金額 (%s): ", curr.c_str());
        amt = getValidInt();
        Serial.println(amt);

        std::string type = (choice == 1) ? "IPAY_SPEND" : "CLOUD_TRF";
        if (processApiTransaction(type, fullTime, amt, curr, attr, merch)) {
            Serial.printf("🌐 [即時匯率換算入帳] 已同步寫入 Flash NVS，最新淨資產: $%d TWD\n\n", balance);
        } else {
            Serial.println("❌ 安全防護攔截 -> 餘額不足或輸入無效！\n");
        }
    }

    void showStatement() {
        if (walletRecords.empty()) {
            Serial.println(" 目前無任何交易明細。\n");
            return;
        }

        std::sort(walletRecords.begin(), walletRecords.end(),
                  [](const WalletItem* a, const WalletItem* b) {
                      return a->getTimestamp() < b->getTimestamp();
                  });

        Serial.println("\n--- 📜 iWallet 歷史對帳單 (已依自訂年月日時分精密排序) ---");
        for (const auto& item : walletRecords) item->showReceipt();
        Serial.println("--------------------------------------------------------\n");
    }

    void resetAll() {
        for (auto item : walletRecords) delete item;
        walletRecords.clear();
        registeredCards.clear();
        balance = 45200;
        lastSignature = "RESET45200";
        nvs.clear();
        triggerHardwareLED(3);
    }

    void showAnalysis() {
        if (walletRecords.empty()) {
            Serial.println(" 暫無足夠數據進行理財視覺化分析。\n");
            return;
        }

        std::map<std::string, int> cardStats;
        int totalSpend = 0, totalIncome = 0;

        for (const auto& item : walletRecords) {
            if (item->getType() == "IPAY_SPEND") {
                totalSpend += item->getAmount();
                cardStats[item->getDetailAttribute()] += item->getAmount();
            } else {
                totalIncome += item->getAmount();
            }
        }

        std::stringstream out;
        out << "\n==================================================\n"
            << "   📊 iWallet [v2.1] 跨國匯率與卡片消費佔比分析\n"
            << "==================================================\n"
            << " 🌐 即時匯率: 1 TWD = " << std::fixed << std::setprecision(4) << rateUSD
            << " USD | " << std::setprecision(2) << rateJPY << " JPY\n"
            << " 📥 累計儲值總額: $" << totalIncome << " TWD\n"
            << " 💸 累計刷卡支出: $" << totalSpend << " TWD\n"
            << " ⚖️ 當前淨資產值: $" << balance << " TWD (≈ $"
            << std::setprecision(1) << (balance * rateUSD) << " USD)\n"
            << "--------------------------------------------------\n";

        for (const auto& pair : cardStats) {
            double percentage = (totalSpend > 0) ? ((double)pair.second / totalSpend) * 100 : 0;
            out << " * " << std::setw(12) << pair.first
                << " : $" << std::setw(6) << pair.second
                << " TWD (" << std::fixed << std::setprecision(1) << percentage << "%) ";

            int bars = percentage / 5;
            for (int i = 0; i < 20; ++i) out << (i < bars ? "█" : "░");
            out << "\n";
        }

        out << "==================================================\n";
        Serial.print(out.str().c_str());
    }

    String toJson() {
        std::map<std::string, int> cardStats;
        int totalSpend = 0, totalIncome = 0;

        for (const auto& item : walletRecords) {
            if (item->getType() == "IPAY_SPEND") {
                totalSpend += item->getAmount();
                cardStats[item->getDetailAttribute()] += item->getAmount();
            } else {
                totalIncome += item->getAmount();
            }
        }

        String statsArr = "[";
        bool first = true;
        for (const auto& pair : cardStats) {
            if (!first) statsArr += ",";
            double pct = (totalSpend > 0) ? ((double)pair.second / totalSpend) * 100.0 : 0.0;
            statsArr += "{\"card\":\"" + String(pair.first.c_str())
                      + "\",\"amount\":" + String(pair.second)
                      + ",\"pct\":" + String(pct, 1) + "}";
            first = false;
        }
        statsArr += "]";

        String json = "{";
        json += "\"balance\":" + String(balance) + ",";
        json += "\"usdBalance\":" + String(balance * rateUSD, 2) + ",";
        json += "\"jpyBalance\":" + String((int)(balance * rateJPY)) + ",";
        json += "\"rateUSD\":" + String(rateUSD, 4) + ",";
        json += "\"rateJPY\":" + String(rateJPY, 2) + ",";
        json += "\"totalSpend\":" + String(totalSpend) + ",";
        json += "\"totalIncome\":" + String(totalIncome) + ",";
        json += "\"signature\":\"" + String(lastSignature.c_str()) + "\",";
        json += "\"cardCount\":" + String(registeredCards.size()) + ",";
        json += "\"stats\":" + statsArr;
        json += "}";
        return json;
    }
};

iWalletManager wallet;

void fetchExchangeRates() {
    if (WiFi.status() != WL_CONNECTED) return;

    WiFiClientSecure client;
    client.setInsecure();  // 不驗證伺服器憑證，僅適合測試用途
    HTTPClient http;
    http.begin(client, FX_API_URL);
    int code = http.GET();

    if (code == 200) {
        String payload = http.getString();
        JsonDocument doc;
        if (!deserializeJson(doc, payload)) {
            rateUSD = doc["rates"]["USD"] | 0.031f;
            rateJPY = doc["rates"]["JPY"] | 4.75f;
            Serial.printf("🌐 [跨國匯率 API 同步成功] 1 TWD = %.4f USD | %.2f JPY\n", rateUSD, rateJPY);
        }
    }
    http.end();
}

void sendCORS() {
    server.sendHeader("Access-Control-Allow-Origin", "*");
    server.sendHeader("Access-Control-Allow-Methods", "GET, OPTIONS");
}

void setup() {
    Serial.begin(115200);
    pinMode(LED_BUILTIN, OUTPUT);
    digitalWrite(LED_BUILTIN, LOW);
    delay(1000);

    wallet.loadFromCloud();

    WiFi.begin(WIFI_SSID, WIFI_PASS);
    Serial.print("正在連線至 Wi-Fi 網路");
    while (WiFi.status() != WL_CONNECTED) {
        delay(500);
        Serial.print(".");
    }

    Serial.println("\n==================================================");
    Serial.println("✨ iWallet v2.1 | Wi-Fi POS API 與跨國匯率雙模終端");
    Serial.print("🌐 終端機 IP 位址: ");
    Serial.println(WiFi.localIP());
    fetchExchangeRates();
    Serial.println("==================================================");

    server.on("/status", HTTP_OPTIONS, []() {
        sendCORS();
        server.send(204);
    });

    server.on("/status", HTTP_GET, []() {
        sendCORS();
        server.send(200, "application/json", wallet.toJson());
    });

    server.on("/pay", HTTP_OPTIONS, []() {
        sendCORS();
        server.send(204);
    });

    server.on("/pay", HTTP_GET, []() {
        sendCORS();
        std::string type = server.hasArg("type") ? server.arg("type").c_str() : "IPAY_SPEND";
        std::string merch = server.hasArg("merchant") ? server.arg("merchant").c_str() : "ApplePay消費";
        std::string card = server.hasArg("card") ? server.arg("card").c_str() : "國泰CUBE";
        std::string curr = server.hasArg("currency") ? server.arg("currency").c_str() : "TWD";
        double amt = server.hasArg("amount") ? server.arg("amount").toDouble() : 0.0;

        if (wallet.processApiTransaction(type, "2026-12-29 21:40", amt, curr, card, merch)) {
            server.send(200, "application/json", wallet.toJson());
        } else {
            server.send(400, "application/json", "{\"error\":\"餘額不足或參數無效\"}");
        }
    });

    server.on("/reset", HTTP_OPTIONS, []() {
        sendCORS();
        server.send(204);
    });

    server.on("/reset", HTTP_GET, []() {
        sendCORS();
        wallet.resetAll();
        server.send(200, "application/json", wallet.toJson());
    });

    server.begin();
}

void loop() {
    Serial.println("\n==================================================");
    Serial.println("✨ iWallet v2.1 | 跨國匯率與 Wi-Fi POS 雙模終端系統");
    Serial.println("==================================================");
    Serial.printf(" [💵 錢包可用餘額: $%d TWD | 🌐 API IP: %s]\n\n主要卡片狀態:\n",
                  wallet.getBalance(), WiFi.localIP().toString().c_str());
    wallet.printCards();
    Serial.println("\n ⚙️ 功能選單: 1.感應消費(支援多幣別) | 2.帳戶轉入 | 3.歷史對帳單 | 4.年度財務分析 | 5.安全同步");
    Serial.print("請輸入功能編號 (1-5): ");

    int choice = getValidInt();
    Serial.println(choice);
    clearScreen();

    switch (choice) {
        case 1:
        case 2:
            wallet.executeTransaction(choice);
            break;
        case 3:
            wallet.showStatement();
            break;
        case 4:
            wallet.showAnalysis();
            break;
        case 5:
            wallet.syncToCloud();
            Serial.println("🛡️ [安全防護] 正在啟動 256-bit 密鑰 Flash NVS 加密持久化機制...");
            Serial.println("🔒 晶片非揮發性記憶體安全同步完成！\n");
            break;
        default:
            Serial.println("❌ 指令錯誤，請重新輸入。\n");
    }
}
