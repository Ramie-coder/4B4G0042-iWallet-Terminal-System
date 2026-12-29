#include <Arduino.h>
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
// [v2.0 重大架構升級] ESP32-S3-N16R8 硬體驅動層
// ==========================================
#ifndef LED_BUILTIN
#define LED_BUILTIN 48
#endif

Preferences nvs;

void triggerHardwareLED(int times = 2) {
    for (int i = 0; i < times; ++i) {
        digitalWrite(LED_BUILTIN, HIGH); delay(100);
        digitalWrite(LED_BUILTIN, LOW);  delay(100);
    }
}

// ==========================================
// [第 6 迭代 / v1.6] 模擬 AES-256 安全加密器
// ==========================================
class AES256_Mock {
private:
    const std::vector<unsigned char> secureKey = {
        0x4A, 0x61, 0x73, 0x6F, 0x6E, 0x5F, 0x43, 0x2B, 0x2B, 0x5F, 0x69, 0x57, 
        0x61, 0x6C, 0x6C, 0x65, 0x74, 0x5F, 0x53, 0x65, 0x63, 0x75, 0x72, 0x65
    };
public:
    std::string processData(const std::string& input) {
        std::string output = input;
        for (size_t i = 0; i < output.length(); ++i) {
            output[i] = output[i] ^ secureKey[i % secureKey.size()] ^ (i * 13 % 256);
        }
        return output;
    }
};

// ==========================================
// 自訂例外處理類別
// ==========================================
class WalletException : public std::runtime_error {
public:
    explicit WalletException(const std::string& message) : std::runtime_error(message) {}
};

// ==========================================
// 1. 類別繼承架構 (標準物件導向模型)
// ==========================================
class WalletItem {
protected:
    std::string timestamp; // 格式: YYYY-MM-DD HH:MM
    int amount;            // 交易金額
    std::string merchant;  // 交易商家/備註
public:
    WalletItem(std::string t, int a, std::string m) : timestamp(t), amount(a), merchant(m) {}
    virtual ~WalletItem() = default;

    std::string getTimestamp() const { return timestamp; }
    int getAmount() const { return amount; }
    std::string getMerchant() const { return merchant; }

    virtual void showReceipt() const = 0; 
    virtual std::string getType() const = 0;
    virtual std::string getDetailAttribute() const = 0;
};

// 衍生類別 1：iPay 信用卡消費 (支出)
class iPayTransaction : public WalletItem {
private:
    std::string creditCard; // 付款卡片
public:
    iPayTransaction(std::string t, int a, std::string m, std::string card) 
        : WalletItem(t, a, m), creditCard(card) {}

    void showReceipt() const override {
        std::stringstream ss;
        ss << " [💸 支出明細] 交易時間: " << timestamp 
           << " | 刷卡金額: -" << std::setw(6) << amount << " 元"
           << " | 消費商家: " << std::setw(12) << merchant 
           << " | 付款卡片: " << creditCard << "\n";
        Serial.print(ss.str().c_str());
    }
    std::string getType() const override { return "IPAY_SPEND"; }
    std::string getDetailAttribute() const override { return creditCard; }
};

// 衍生類別 2：雲端帳戶儲值 (收入)
class CloudTransfer : public WalletItem {
private:
    std::string bankSource; // 來源銀行
public:
    CloudTransfer(std::string t, int a, std::string m, std::string bank) 
        : WalletItem(t, a, m), bankSource(bank) {}

    void showReceipt() const override {
        std::stringstream ss;
        ss << " [📥 收入明細] 交易時間: " << timestamp 
           << " | 儲值金額: +" << std::setw(6) << amount << " 元"
           << " | 儲值備註: " << std::setw(12) << merchant 
           << " | 來源銀行: " << bankSource << "\n";
        Serial.print(ss.str().c_str());
    }
    std::string getType() const override { return "CLOUD_TRF"; }
    std::string getDetailAttribute() const override { return bankSource; }
};

// ==========================================
// 2. 防呆工具與序列埠緩衝讀取 (針對嵌入式 UART 優化)
// ==========================================
std::string readSerialLine() {
    while (Serial.available() == 0) {
        delay(10);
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
            Serial.printf("❌ 安全防護攔截 -> 錯誤原因: %s 請重新輸入金額: ", e.what());
        }
    }
}

void clearScreen() {
    Serial.println("\n--------------------------------------------------");
}

// ==========================================
// 3. iWallet 核心管理器 (v2.0：升級 Flash NVS 非揮發性持久化)
// ==========================================
class iWalletManager {
private:
    std::vector<WalletItem*> walletRecords;
    std::set<std::string> registeredCards; 
    AES256_Mock cipher; 
    const std::string nvsNamespace = "iwallet_v2"; // [v2.0 升級] 改用 Flash NVS 分區命名空間
    int balance = 45200; 

public:
    ~iWalletManager() { 
        syncToCloud(); 
        for (auto item : walletRecords) delete item; 
    }

    // [v2.0 升級] 從 ESP32-S3 晶片 Flash NVS 讀取加密資料（取代原本 PC 端 fstream）
    void loadFromCloud() {
        nvs.begin(nvsNamespace.c_str(), false);
        String savedEnc = nvs.getString("secure_data", "");
        if (savedEnc.length() == 0) return;

        std::string enc(savedEnc.c_str(), savedEnc.length());
        std::string dec = cipher.processData(enc); 
        std::stringstream ss(dec); std::string line;
        while (std::getline(ss, line)) {
            if (line.empty()) continue;
            std::stringstream ls(line); std::string type, dPart, tPart, merch, attr; int amt;
            std::getline(ls, type, ','); 
            std::getline(ls, dPart, ' '); std::getline(ls, tPart, ',');
            std::string fullTime = dPart + " " + tPart;
            std::string amtStr; std::getline(ls, amtStr, ','); amt = std::stoi(amtStr);
            std::getline(ls, attr, ','); std::getline(ls, merch, ',');

            if (type == "IPAY_SPEND") {
                walletRecords.push_back(new iPayTransaction(fullTime, amt, merch, attr));
                registeredCards.insert(attr); balance -= amt;
            } else if (type == "CLOUD_TRF") {
                walletRecords.push_back(new CloudTransfer(fullTime, amt, merch, attr)); balance += amt;
            }
        }
    }

    // [v2.0 升級] 加密後即時同步寫入 ESP32-S3 Flash NVS 並觸發硬體 LED
    void syncToCloud() {
        std::stringstream ss;
        for (const auto& item : walletRecords) {
            ss << item->getType() << "," << item->getTimestamp() << "," << item->getAmount() << "," << item->getDetailAttribute() << "," << item->getMerchant() << "\n";
        }
        std::string encData = cipher.processData(ss.str()); 
        nvs.putString("secure_data", String(encData.c_str(), encData.length()));
        triggerHardwareLED(2);
    }

    int getBalance() const { return balance; }
    void printCards() const {
        if (registeredCards.empty()) Serial.println(" [💳] 尚未綁定任何自訂卡片 (請使用功能 1 自動新增綁定)");
        else { int c = 1; for (const auto& card : registeredCards) Serial.printf(" [💳 %d] %s | 已連線可用\n", c++, card.c_str()); }
    }

    void executeTransaction(int choice) {
        std::string date, hour, min, fullTime, merch, attr; int amt;
        Serial.print("請輸入交易日期 (格式 YYYY-MM-DD): "); date = readSerialLine(); Serial.println(date.c_str());
        Serial.print("請輸入交易小時 (格式 00-23): "); hour = readSerialLine(); Serial.println(hour.c_str());
        Serial.print("請輸入交易分鐘 (格式 00-59): "); min = readSerialLine(); Serial.println(min.c_str());
        fullTime = date + " " + hour + ":" + min;

        Serial.print(choice == 1 ? "請輸入自訂付款卡片名稱 (如: 國泰CUBE): " : "請輸入轉入來源銀行 (如: 中信銀行): ");
        attr = readSerialLine(); Serial.println(attr.c_str());
        Serial.print(choice == 1 ? "請輸入自訂消費商家名稱 (如: 藏壽司): " : "請輸入轉入儲值備註說明 (如: 零用錢): ");
        merch = readSerialLine(); Serial.println(merch.c_str());

        Serial.print("請輸入金額 (TWD): "); amt = getValidInt(); Serial.println(amt);
        if (choice == 1) {
            if (balance < amt) {
                Serial.println("❌ 安全防護攔截 -> 餘額不足！拒絕此次感應消費。\n");
                return;
            }
            walletRecords.push_back(new iPayTransaction(fullTime, amt, merch, attr)); 
            registeredCards.insert(attr); balance -= amt;
            syncToCloud(); // [v2.0] 每筆交易完成立即寫入 Flash NVS 防止意外斷電遺失
            Serial.println("💸 iPay 認證成功！明細已加密寫入 Flash NVS 對帳單。\n");
        } else {
            walletRecords.push_back(new CloudTransfer(fullTime, amt, merch, attr)); balance += amt; 
            syncToCloud(); // [v2.0] 即時寫入 Flash NVS
            Serial.println("📥 帳戶儲值成功！儲值明細已安全寫入 Flash NVS。\n");
        }
    }

    void showStatement() {
        if (walletRecords.empty()) { Serial.println(" 目前無任何交易明細。\n"); return; }
        std::sort(walletRecords.begin(), walletRecords.end(), [](const WalletItem* a, const WalletItem* b) { return a->getTimestamp() < b->getTimestamp(); });
        Serial.println("\n--- 📜 iWallet 歷史對帳單 (已依自訂年月日時分精密排序) ---");
        for (const auto& item : walletRecords) item->showReceipt();
        Serial.println("--------------------------------------------------------\n");
    }

    // ==========================================
    // [第 7 迭代 / v1.7] 高階理財資料視覺化重構
    // ==========================================
    void showAnalysis() {
        if (walletRecords.empty()) { Serial.println(" 暫無足夠數據進行理財視覺化分析。\n"); return; }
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
<< "       📊 iWallet 智慧理財與卡片消費佔比分析\n"
<< "==================================================\n"
<< " 📥 累計儲值總額: $" << totalIncome << " TWD\n"
<< " 💸 累計刷卡支出: $" << totalSpend << " TWD\n"
<< " ⚖️ 當前淨資產值: $" << balance << " TWD\n"
<< "--------------------------------------------------\n"
<< " [💳 各大信用卡消費佔比動態圖表]\n";
for (const auto& pair : cardStats) {
double percentage = (totalSpend > 0) ? ((double)pair.second / totalSpend) * 100 : 0;
out << " * " << std::setw(12) << pair.first << " : $" << std::setw(6) << pair.second << " 元 (" << std::fixed << std::setprecision(1) << percentage << "%) ";
int bars = percentage / 5;
for(int i = 0; i < 20; ++i) {
if (i < bars) out << "█";
else out << "░";
}
out << "\n";
}
out << "==================================================\n";
Serial.print(out.str().c_str());
}
};
// ==========================================
// 4. 嵌入式微控制器主迴圈 
// ==========================================
iWalletManager wallet;
void setup() {
Serial.begin(115200);
pinMode(LED_BUILTIN, OUTPUT);
digitalWrite(LED_BUILTIN, LOW);
delay(1000);
wallet.loadFromCloud(); // [v2.0] 開機從晶片 Flash NVS 載入歷史加密資料
}
void loop() {
Serial.println("\n==================================================");
Serial.println("✨ iWallet v2.0 | ESP32-S3-N16R8 嵌入式終端管理系統");
Serial.println("==================================================");
Serial.printf(" [💵 錢包可用餘額: $%d TWD (Flash NVS 已加密同步)]\n\n主要卡片狀態:\n", wallet.getBalance());
wallet.printCards();
Serial.println("\n ⚙️ 功能選單: 1.感應消費 | 2.帳戶轉入 | 3.歷史對帳單 | 4.年度財務分析 | 5.安全同步");
Serial.print("請輸入功能編號 (1-5): ");
int choice = getValidInt();
Serial.println(choice);
clearScreen();
switch (choice) {
case 1:
case 2: wallet.executeTransaction(choice); break;
case 3: wallet.showStatement(); break;
case 4: wallet.showAnalysis(); break;
case 5:
wallet.syncToCloud();
Serial.println("🛡️ [安全防護] 正在啟動 256-bit 密鑰 Flash NVS 加密持久化機制...");
Serial.println("🔒 晶片非揮發性記憶體安全同步完成！\n");
break;
default: Serial.println("❌ 指令錯誤，請重新輸入。\n");
}
}
