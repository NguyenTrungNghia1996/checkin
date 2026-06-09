/*
  ESP32 Timekeeper System - Tự động đối soát chấm công qua API
  Yêu cầu thư viện:
  - ArduinoJson (v6 hoặc v7) - Cài đặt qua Arduino Library Manager
*/

#include <WiFi.h>
#include <WebServer.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <Preferences.h>
#include <time.h>
#include <ArduinoJson.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

// ==================== CẤU HÌNH HỆ THỐNG MẶC ĐỊNH ====================
const char* AP_SSID = "ESP32_Timekeeper_Setup";
const char* AP_PASS = "12345678"; // Mật khẩu WiFi AP phát ra
const char* BASE_URL = "https://timekeeping.thongnh.top/api";
const char* HISTORY_PATH = "/attendance/history";
const char* NTP_SERVER = "pool.ntp.org";
const char* NTP_SERVER_2 = "time.google.com";
const char* NTP_SERVER_3 = "time.cloudflare.com";
const long GMT_OFFSET_SEC = 7 * 3600; // Múi giờ Việt Nam (UTC +7)
const int DAYLIGHT_OFFSET_SEC = 0;
const char* DEFAULT_WIFI_SSID = "Wokwi-GUEST";
const char* DEFAULT_WIFI_PASS = "";
const char* DEFAULT_EMPLOYEE_CODE = "nghiant";
const char* DEFAULT_EMPLOYEE_PASS = "12345678";
const char* DEFAULT_DEVICE_ID = "5cc002950312d843";
const double DEFAULT_LATITUDE = 21.0428519;
const double DEFAULT_LONGITUDE = 105.7845663;
const char* DEFAULT_CI_START = "08:00";
const char* DEFAULT_CI_END = "08:30";
const char* DEFAULT_CO_START = "18:00";
const char* DEFAULT_CO_END = "18:30";
const int OLED_WIDTH = 128;
const int OLED_HEIGHT = 64;
const int OLED_RESET = -1;
const int OLED_SDA_PIN = 21;
const int OLED_SCL_PIN = 22;
const uint8_t OLED_ADDR = 0x3C;
const int BTN_LOGIN_PIN = 25;
const int BTN_CHECKIN_PIN = 26;
const int BTN_CHECKOUT_PIN = 27;
const int BTN_HISTORY_PIN = 32;
const unsigned long BUTTON_DEBOUNCE_MS = 250;

// ==================== KHAI BÁO BIẾN TOÀN CỤC ====================
Preferences preferences;
WebServer server(80);
Adafruit_SSD1306 display(OLED_WIDTH, OLED_HEIGHT, &Wire, OLED_RESET);

// Cấu hình tải từ bộ nhớ flash (Preferences)
String wifiSSID = DEFAULT_WIFI_SSID;
String wifiPass = DEFAULT_WIFI_PASS;
String employeeCode = DEFAULT_EMPLOYEE_CODE;
String password = DEFAULT_EMPLOYEE_PASS;
String deviceId = DEFAULT_DEVICE_ID;
double latitude = DEFAULT_LATITUDE;
double longitude = DEFAULT_LONGITUDE;
String ciStart = DEFAULT_CI_START;
String ciEnd = DEFAULT_CI_END;
String coStart = DEFAULT_CO_START;
String coEnd = DEFAULT_CO_END;

// Trạng thái vận hành
String accessToken = "";
String lastCiDate = "1970-01-01";
String lastCoDate = "1970-01-01";
bool isAPMode = false;
bool oledAvailable = false;
bool timeSynced = false;
String lastStatusMessage = "Khoi dong...";
String historyDate = "";
String historyCheckIn = "";
String historyCheckOut = "";
String historyStatus = "";
bool showHistoryOnOled = false;

// Bộ đệm logs (vòng tròn)
const int MAX_LOGS = 10;
String sysLogs[MAX_LOGS];
int logIndex = 0;

// Các biến thời gian thử lại khi lỗi
unsigned long lastSchedulerCheck = 0;
unsigned long lastCiAttemptTime = 0;
unsigned long lastCoAttemptTime = 0;
unsigned long lastOledUpdate = 0;
unsigned long lastNtpRetryTime = 0;
unsigned long lastLoginButtonTime = 0;
unsigned long lastCheckinButtonTime = 0;
unsigned long lastCheckoutButtonTime = 0;
unsigned long lastHistoryButtonTime = 0;
int lastLoginButtonState = HIGH;
int lastCheckinButtonState = HIGH;
int lastCheckoutButtonState = HIGH;
int lastHistoryButtonState = HIGH;
const unsigned long RETRY_INTERVAL_MS = 5 * 60 * 1000; // Thử lại sau 5 phút nếu lỗi
const unsigned long OLED_UPDATE_INTERVAL_MS = 1000;
const unsigned long NTP_RETRY_INTERVAL_MS = 60 * 1000;

void updateOledStatus(bool force = false);
void setupButtons();
void handleButtonActions();

// ==================== HÀM GHI NHẬT KÝ (LOGS) ====================
void addLog(String message) {
  lastStatusMessage = message;
  time_t now = time(nullptr);
  struct tm timeinfo;
  char timeStr[25] = "[Chưa đồng bộ]";
  if (now > 1000000000) {
    localtime_r(&now, &timeinfo);
    strftime(timeStr, sizeof(timeStr), "[%Y-%m-%d %H:%M:%S]", &timeinfo);
  }
  
  String formattedLog = String(timeStr) + " " + message;
  Serial.println(formattedLog);
  
  sysLogs[logIndex] = formattedLog;
  logIndex = (logIndex + 1) % MAX_LOGS;
}

String getLogsJSON() {
  JsonDocument doc;
  JsonArray logs = doc.to<JsonArray>();
  for (int i = 0; i < MAX_LOGS; i++) {
    int idx = (logIndex + i) % MAX_LOGS;
    if (sysLogs[idx].length() > 0) {
      logs.add(sysLogs[idx]);
    }
  }
  String json;
  serializeJson(doc, json);
  return json;
}

String httpStatusText(HTTPClient& http, int httpCode) {
  if (httpCode > 0) {
    return String(httpCode);
  }
  return String(httpCode) + " (" + http.errorToString(httpCode) + ")";
}

bool isValidTimeHHMM(const String& value) {
  if (value.length() != 5 || value.charAt(2) != ':') return false;
  for (int i = 0; i < 5; i++) {
    if (i == 2) continue;
    if (!isDigit(value.charAt(i))) return false;
  }
  int hour = value.substring(0, 2).toInt();
  int minute = value.substring(3, 5).toInt();
  return hour >= 0 && hour <= 23 && minute >= 0 && minute <= 59;
}

bool isValidTimeRange(const String& startTime, const String& endTime) {
  return isValidTimeHHMM(startTime) && isValidTimeHHMM(endTime) && startTime <= endTime;
}

String clipForOled(String value, int maxChars) {
  if (value.length() <= maxChars) return value;
  if (maxChars <= 3) return value.substring(0, maxChars);
  return value.substring(0, maxChars - 3) + "...";
}

String asciiForOled(String value) {
  value.replace("Đ", "D");
  value.replace("đ", "d");

  String out = "";
  for (size_t i = 0; i < value.length(); i++) {
    unsigned char c = value[i];
    if (c < 128) {
      out += (c >= 32 && c <= 126) ? char(c) : ' ';
      continue;
    }

    if (i + 1 >= value.length()) {
      out += ' ';
      continue;
    }

    unsigned char next = value[i + 1];
    if (c == 0xC3) {
      switch (next) {
        case 0x80: case 0x81: case 0x82: case 0x83: case 0x84: case 0x85: out += 'A'; break;
        case 0x87: out += 'C'; break;
        case 0x88: case 0x89: case 0x8A: case 0x8B: out += 'E'; break;
        case 0x8C: case 0x8D: case 0x8E: case 0x8F: out += 'I'; break;
        case 0x92: case 0x93: case 0x94: case 0x95: case 0x96: out += 'O'; break;
        case 0x99: case 0x9A: case 0x9B: case 0x9C: out += 'U'; break;
        case 0x9D: out += 'Y'; break;
        case 0xA0: case 0xA1: case 0xA2: case 0xA3: case 0xA4: case 0xA5: out += 'a'; break;
        case 0xA7: out += 'c'; break;
        case 0xA8: case 0xA9: case 0xAA: case 0xAB: out += 'e'; break;
        case 0xAC: case 0xAD: case 0xAE: case 0xAF: out += 'i'; break;
        case 0xB2: case 0xB3: case 0xB4: case 0xB5: case 0xB6: out += 'o'; break;
        case 0xB9: case 0xBA: case 0xBB: case 0xBC: out += 'u'; break;
        case 0xBD: case 0xBF: out += 'y'; break;
        default: out += ' '; break;
      }
      i++;
      continue;
    }

    if (c == 0xC4 || c == 0xC5 || c == 0xC6 || c == 0xC7 || c == 0xE1) {
      out += ' ';
      i++;
      continue;
    }

    out += ' ';
  }

  while (out.indexOf("  ") >= 0) {
    out.replace("  ", " ");
  }
  out.trim();
  return out;
}

String oledText(String value, int maxChars) {
  return clipForOled(asciiForOled(value), maxChars);
}

String isoUtcToLocalHHMM(String isoValue) {
  if (isoValue.length() < 16 || isoValue == "null") return "--:--";

  int tIndex = isoValue.indexOf('T');
  if (tIndex < 0 || isoValue.length() < tIndex + 6) return "--:--";

  int hour = isoValue.substring(tIndex + 1, tIndex + 3).toInt();
  int minute = isoValue.substring(tIndex + 4, tIndex + 6).toInt();
  hour = (hour + (GMT_OFFSET_SEC / 3600)) % 24;

  char buffer[6];
  snprintf(buffer, sizeof(buffer), "%02d:%02d", hour, minute);
  return String(buffer);
}

bool syncTimeFromNtp(bool force) {
  if (WiFi.status() != WL_CONNECTED) return false;
  if (!force && timeSynced) return true;

  lastNtpRetryTime = millis();
  configTime(GMT_OFFSET_SEC, DAYLIGHT_OFFSET_SEC, NTP_SERVER, NTP_SERVER_2, NTP_SERVER_3);
  addLog("[*] Dang dong bo thoi gian NTP...");

  struct tm timeinfo;
  for (int i = 0; i < 20; i++) {
    if (getLocalTime(&timeinfo, 500)) {
      timeSynced = true;
      char timeStr[25];
      strftime(timeStr, sizeof(timeStr), "%Y-%m-%d %H:%M:%S", &timeinfo);
      addLog("[+] Da dong bo thoi gian: " + String(timeStr));
      return true;
    }
    updateOledStatus(true);
  }

  timeSynced = false;
  addLog("[-] Chua dong bo duoc thoi gian NTP. Se thu lai sau.");
  return false;
}

void setupOled() {
  Wire.begin(OLED_SDA_PIN, OLED_SCL_PIN);
  oledAvailable = display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR);
  if (!oledAvailable) {
    Serial.println("[-] OLED SSD1306 khong phan hoi tren I2C address 0x3C.");
    return;
  }

  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.println("ESP32 Timekeeper");
  display.println("OLED SSD1306 OK");
  display.println("I2C: SDA21 SCL22");
  display.display();
}

void updateOledStatus(bool force) {
  if (!oledAvailable) return;
  if (!force && millis() - lastOledUpdate < OLED_UPDATE_INTERVAL_MS) return;
  lastOledUpdate = millis();

  time_t now = time(nullptr);
  struct tm timeinfo;
  char timeStr[9] = "--:--:--";
  char dateStr[11] = "----/--/--";
  String today = "1970-01-01";
  if (now > 1000000000) {
    localtime_r(&now, &timeinfo);
    strftime(timeStr, sizeof(timeStr), "%H:%M:%S", &timeinfo);
    strftime(dateStr, sizeof(dateStr), "%Y-%m-%d", &timeinfo);
    today = String(dateStr);
  }

  String modeText = isAPMode ? "AP SETUP" : "STA RUN";
  String ipText = isAPMode ? WiFi.softAPIP().toString() : WiFi.localIP().toString();
  String wifiText = isAPMode ? String(AP_SSID) : wifiSSID;
  if (!isAPMode && WiFi.status() != WL_CONNECTED) {
    modeText = "STA LOST";
    ipText = "No IP";
  }

  String ciText = (lastCiDate == today) ? "Done" : ciStart + "-" + ciEnd;
  String coText = (lastCoDate == today) ? "Done" : coStart + "-" + coEnd;
  String lastLine = lastStatusMessage;
  lastLine.replace("[*] ", "");
  lastLine.replace("[+] ", "");
  lastLine.replace("[-] ", "");
  lastLine.replace("[!] ", "");

  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(1);
  display.setCursor(0, 0);
  if (showHistoryOnOled) {
    display.println(historyDate.length() > 0 ? historyDate : "--");
    display.print(historyCheckIn.length() > 0 ? historyCheckIn : "--:--");
    display.print(" - ");
    display.println(historyCheckOut.length() > 0 ? historyCheckOut : "--:--");
    display.println(oledText(historyStatus, 21));
    display.println(oledText(lastLine, 21));
  } else if (!isAPMode && WiFi.status() == WL_CONNECTED) {
    display.println(timeStr);
    display.println(oledText(ipText, 17));
    display.println(oledText(employeeCode, 17));
    display.print(accessToken.length() > 0 ? "LOGIN OK" : "NO LOGIN");
    display.print(" ");
    display.print((lastCiDate == today) ? "CI OK" : "CI --");
    display.print(" ");
    display.println((lastCoDate == today) ? "CO OK" : "CO --");
    display.println(oledText(lastLine, 21));
  } else {
    display.println(oledText(ipText, 17));
    display.println(oledText(employeeCode, 17));
    display.println(oledText(modeText + " " + wifiText, 21));
    display.println(oledText(lastLine, 21));
  }
  display.display();
}

// ==================== CẤU HÌNH FLASH (PREFERENCES) ====================
void loadConfiguration() {
  preferences.begin("timekeeper", true);
  wifiSSID = preferences.getString("wifi_ssid", DEFAULT_WIFI_SSID);
  wifiPass = preferences.getString("wifi_pass", DEFAULT_WIFI_PASS);
  employeeCode = preferences.getString("emp_code", DEFAULT_EMPLOYEE_CODE);
  password = preferences.getString("emp_pass", DEFAULT_EMPLOYEE_PASS);
  deviceId = preferences.getString("device_id", DEFAULT_DEVICE_ID);
  latitude = preferences.getDouble("lat", DEFAULT_LATITUDE);
  longitude = preferences.getDouble("lon", DEFAULT_LONGITUDE);
  ciStart = preferences.getString("ci_start", DEFAULT_CI_START);
  ciEnd = preferences.getString("ci_end", DEFAULT_CI_END);
  coStart = preferences.getString("co_start", DEFAULT_CO_START);
  coEnd = preferences.getString("co_end", DEFAULT_CO_END);
  lastCiDate = preferences.getString("last_ci_date", "1970-01-01");
  lastCoDate = preferences.getString("last_co_date", "1970-01-01");
  preferences.end();
  
  if (deviceId.length() == 0) {
    // Nếu chưa có Device ID, lấy MAC Address làm Device ID duy nhất
    String mac = WiFi.macAddress();
    mac.replace(":", "");
    deviceId = mac;
  }
}

void saveConfiguration() {
  preferences.begin("timekeeper", false);
  preferences.putString("wifi_ssid", wifiSSID);
  preferences.putString("wifi_pass", wifiPass);
  preferences.putString("emp_code", employeeCode);
  preferences.putString("emp_pass", password);
  preferences.putString("device_id", deviceId);
  preferences.putDouble("lat", latitude);
  preferences.putDouble("lon", longitude);
  preferences.putString("ci_start", ciStart);
  preferences.putString("ci_end", ciEnd);
  preferences.putString("co_start", coStart);
  preferences.putString("co_end", coEnd);
  preferences.end();
  addLog("[+] Đã lưu cấu hình mới vào bộ nhớ Flash.");
}

void saveLastActivityDate(String key, String dateVal) {
  preferences.begin("timekeeper", false);
  preferences.putString(key.c_str(), dateVal);
  preferences.end();
}

// ==================== LOGIC LIÊN KẾT MẠNG (WIFI) ====================
void setupWiFi() {
  loadConfiguration();
  addLog("[*] Đã tải cấu hình. Mã NV: " + (employeeCode.length() > 0 ? employeeCode : String("<trống>")) + ", deviceId: " + deviceId);
  
  if (wifiSSID.length() > 0) {
    addLog("[*] Đang thử kết nối WiFi: " + wifiSSID);
    WiFi.mode(WIFI_STA);
    WiFi.begin(wifiSSID.c_str(), wifiPass.c_str());
    
    int counter = 0;
    while (WiFi.status() != WL_CONNECTED && counter < 30) { // Đợi tối đa 15 giây
      delay(500);
      Serial.print(".");
      updateOledStatus(true);
      counter++;
    }
    Serial.println();
    
    if (WiFi.status() == WL_CONNECTED) {
      isAPMode = false;
      addLog("[+] WiFi đã kết nối thành công.");
      addLog("[+] Địa chỉ IP của ESP32: " + WiFi.localIP().toString());
      addLog("[+] RSSI WiFi: " + String(WiFi.RSSI()) + " dBm");
      
      // Đồng bộ thời gian qua NTP
      syncTimeFromNtp(true);
      return;
    } else {
      addLog("[-] Không thể kết nối với WiFi đã cấu hình.");
    }
  } else {
    addLog("[!] Chưa cấu hình WiFi.");
  }
  
  // Khởi chạy chế độ Access Point cấu hình
  isAPMode = true;
  WiFi.mode(WIFI_AP);
  if (!WiFi.softAP(AP_SSID, AP_PASS)) {
    addLog("[-] Không thể khởi chạy Access Point cấu hình.");
    return;
  }
  IPAddress apIP = WiFi.softAPIP();
  addLog("[*] Đang chạy ở chế độ Phát WiFi (Access Point).");
  addLog("[*] Tên WiFi phát: " + String(AP_SSID));
  addLog("[*] Địa chỉ IP cấu hình mặc định: " + apIP.toString());
}

// ==================== LOGIC API CHẤM CÔNG HỆ THỐNG ====================
bool apiLogin() {
  if (WiFi.status() != WL_CONNECTED) {
    addLog("[-] Mất mạng: Không thể Đăng nhập.");
    return false;
  }
  
  if (employeeCode.length() == 0 || password.length() == 0) {
    addLog("[-] Thiếu thông tin Mã nhân viên hoặc Mật khẩu trong cấu hình.");
    return false;
  }
  
  WiFiClientSecure client;
  client.setInsecure(); // Bỏ qua xác thực chứng chỉ SSL
  
  HTTPClient http;
  String url = String(BASE_URL) + "/auth/login";
  if (!http.begin(client, url)) {
    addLog("[-] Không thể khởi tạo kết nối HTTP login: " + url);
    return false;
  }
  http.addHeader("Content-Type", "application/json");
  http.addHeader("User-Agent", "TimekeepingClient/1.0 (Android; RN; Mobile)");
  
  JsonDocument doc;
  doc["employeeCode"] = employeeCode;
  doc["password"] = password;
  doc["deviceId"] = deviceId;
  
  String payload;
  serializeJson(doc, payload);
  
  addLog("[*] Đang gửi yêu cầu đăng nhập đến Server...");
  int httpCode = http.POST(payload);
  
  if (httpCode == 200) {
    String response = http.getString();
    JsonDocument resDoc;
    DeserializationError error = deserializeJson(resDoc, response);
    if (!error) {
      if (resDoc["token"].is<const char*>()) {
        accessToken = resDoc["token"].as<String>();
      } else if (resDoc["accessToken"].is<const char*>()) {
        accessToken = resDoc["accessToken"].as<String>();
      } else if (resDoc["data"]["token"].is<const char*>()) {
        accessToken = resDoc["data"]["token"].as<String>();
      }
      
      if (accessToken.length() > 0) {
        addLog("[+] Xác thực thành công. Lấy Token thành công.");
        http.end();
        return true;
      }
    }
    addLog("[-] Đăng nhập OK nhưng lỗi phân tích cú pháp Token: " + String(error.c_str()));
    http.end();
    return false;
  } else {
    String response = http.getString();
    if (response.length() > 180) response = response.substring(0, 180) + "...";
    addLog("[-] Đăng nhập thất bại. HTTP: " + httpStatusText(http, httpCode));
    if (response.length() > 0) addLog("[-] Phản hồi login: " + response);
    http.end();
    return false;
  }
}

bool apiCheckin(String note) {
  if (WiFi.status() != WL_CONNECTED) {
    addLog("[-] Mất mạng: Không thể gửi Check-in.");
    return false;
  }
  
  if (accessToken.length() == 0) {
    addLog("[*] Chưa có token. Tự động đăng nhập lại trước...");
    if (!apiLogin()) return false;
  }
  
  WiFiClientSecure client;
  client.setInsecure();
  
  HTTPClient http;
  String url = String(BASE_URL) + "/attendance/check-in";
  if (!http.begin(client, url)) {
    addLog("[-] Không thể khởi tạo kết nối HTTP Check-in: " + url);
    return false;
  }
  http.addHeader("Content-Type", "application/json");
  http.addHeader("Authorization", "Bearer " + accessToken);
  http.addHeader("User-Agent", "TimekeepingClient/1.0 (Android; RN; Mobile)");
  
  JsonDocument doc;
  doc["employeeCode"] = employeeCode;
  doc["deviceId"] = deviceId;
  doc["latitude"] = latitude;
  doc["longitude"] = longitude;
  doc["note"] = note;
  
  String payload;
  serializeJson(doc, payload);
  
  addLog("[*] Đang gửi yêu cầu Check-in...");
  int httpCode = http.POST(payload);
  
  if (httpCode == 200) {
    addLog("[+] Ghi nhận Check-in THÀNH CÔNG!");
    http.end();
    return true;
  } else {
    String response = http.getString();
    if (response.length() > 180) response = response.substring(0, 180) + "...";
    addLog("[-] Gửi Check-in thất bại. HTTP: " + httpStatusText(http, httpCode));
    if (response.length() > 0) addLog("[-] Phản hồi Check-in: " + response);
    // Nếu token hết hạn, xóa token để lần sau tự đăng nhập lại
    if (httpCode == 401) accessToken = "";
    http.end();
    return false;
  }
}

bool apiCheckout(String note) {
  if (WiFi.status() != WL_CONNECTED) {
    addLog("[-] Mất mạng: Không thể gửi Check-out.");
    return false;
  }
  
  if (accessToken.length() == 0) {
    addLog("[*] Chưa có token. Tự động đăng nhập lại trước...");
    if (!apiLogin()) return false;
  }
  
  WiFiClientSecure client;
  client.setInsecure();
  
  HTTPClient http;
  String url = String(BASE_URL) + "/attendance/check-out";
  if (!http.begin(client, url)) {
    addLog("[-] Không thể khởi tạo kết nối HTTP Check-out: " + url);
    return false;
  }
  http.addHeader("Content-Type", "application/json");
  http.addHeader("Authorization", "Bearer " + accessToken);
  http.addHeader("User-Agent", "TimekeepingClient/1.0 (Android; RN; Mobile)");
  
  JsonDocument doc;
  doc["employeeCode"] = employeeCode;
  doc["deviceId"] = deviceId;
  doc["latitude"] = latitude;
  doc["longitude"] = longitude;
  doc["note"] = note;
  
  String payload;
  serializeJson(doc, payload);
  
  addLog("[*] Đang gửi yêu cầu Check-out...");
  int httpCode = http.POST(payload);
  
  if (httpCode == 200) {
    addLog("[+] Ghi nhận Check-out THÀNH CÔNG!");
    http.end();
    return true;
  } else {
    String response = http.getString();
    if (response.length() > 180) response = response.substring(0, 180) + "...";
    addLog("[-] Gửi Check-out thất bại. HTTP: " + httpStatusText(http, httpCode));
    if (response.length() > 0) addLog("[-] Phản hồi Check-out: " + response);
    if (httpCode == 401) accessToken = "";
    http.end();
    return false;
  }
}

bool apiFetchHistory() {
  if (WiFi.status() != WL_CONNECTED) {
    addLog("[-] Mất mạng: Không thể xem lịch sử.");
    return false;
  }

  if (accessToken.length() == 0) {
    addLog("[*] Chưa có token. Tự động đăng nhập trước khi xem lịch sử...");
    if (!apiLogin()) return false;
  }

  WiFiClientSecure client;
  client.setInsecure();

  HTTPClient http;
  String url = String(BASE_URL) + HISTORY_PATH;
  if (!http.begin(client, url)) {
    addLog("[-] Không thể khởi tạo kết nối HTTP lịch sử: " + url);
    return false;
  }
  http.addHeader("Authorization", "Bearer " + accessToken);
  http.addHeader("User-Agent", "TimekeepingClient/1.0 (Android; RN; Mobile)");

  addLog("[*] Đang tải lịch sử chấm công...");
  int httpCode = http.GET();

  if (httpCode == 200) {
    String response = http.getString();
    JsonDocument doc;
    DeserializationError error = deserializeJson(doc, response);
    if (error) {
      addLog("[-] Lỗi đọc JSON lịch sử: " + String(error.c_str()));
      http.end();
      return false;
    }

    JsonArray items = doc["items"].as<JsonArray>();
    if (items.isNull() || items.size() == 0) {
      addLog("[!] Lịch sử chấm công trống.");
      historyDate = "--";
      historyCheckIn = "--:--";
      historyCheckOut = "--:--";
      historyStatus = "EMPTY";
      showHistoryOnOled = true;
      http.end();
      return true;
    }

    JsonObject item = items[0];
    historyDate = item["date"] | "--";
    historyCheckIn = isoUtcToLocalHHMM(item["checkInAt"] | "");
    historyCheckOut = isoUtcToLocalHHMM(item["checkOutAt"] | "");
    historyStatus = asciiForOled(item["status"] | "--");
    showHistoryOnOled = true;

    addLog("[+] Lịch sử gần nhất: " + historyDate + " IN " + historyCheckIn + " OUT " + historyCheckOut);
    http.end();
    return true;
  }

  String response = http.getString();
  if (response.length() > 180) response = response.substring(0, 180) + "...";
  addLog("[-] Tải lịch sử thất bại. HTTP: " + httpStatusText(http, httpCode));
  if (response.length() > 0) addLog("[-] Phản hồi lịch sử: " + response);
  if (httpCode == 401) accessToken = "";
  http.end();
  return false;
}

bool getTodayDate(String& today) {
  time_t now = time(nullptr);
  if (now < 1000000000) return false;

  struct tm timeinfo;
  localtime_r(&now, &timeinfo);
  char dateStr[20];
  strftime(dateStr, sizeof(dateStr), "%Y-%m-%d", &timeinfo);
  today = String(dateStr);
  return true;
}

void markCheckinToday() {
  String today;
  if (getTodayDate(today)) {
    lastCiDate = today;
    saveLastActivityDate("last_ci_date", lastCiDate);
  }
}

void markCheckoutToday() {
  String today;
  if (getTodayDate(today)) {
    lastCoDate = today;
    saveLastActivityDate("last_co_date", lastCoDate);
  }
}

void setupButtons() {
  pinMode(BTN_LOGIN_PIN, INPUT_PULLUP);
  pinMode(BTN_CHECKIN_PIN, INPUT_PULLUP);
  pinMode(BTN_CHECKOUT_PIN, INPUT_PULLUP);
  pinMode(BTN_HISTORY_PIN, INPUT_PULLUP);
  addLog("[*] Nút bấm sẵn sàng: Login GPIO25, Check-in GPIO26, Check-out GPIO27, History GPIO32.");
}

bool buttonPressed(int pin, int& lastState, unsigned long& lastPressTime) {
  int currentState = digitalRead(pin);
  bool pressed = currentState == LOW && lastState == HIGH && millis() - lastPressTime > BUTTON_DEBOUNCE_MS;
  if (pressed) {
    lastPressTime = millis();
  }
  lastState = currentState;
  return pressed;
}

void handleButtonActions() {
  if (buttonPressed(BTN_LOGIN_PIN, lastLoginButtonState, lastLoginButtonTime)) {
    showHistoryOnOled = false;
    addLog("[*] Nút Login được nhấn.");
    if (apiLogin()) {
      addLog("[+] Login bằng nút thành công.");
    } else {
      addLog("[-] Login bằng nút thất bại.");
    }
    updateOledStatus(true);
  }

  if (buttonPressed(BTN_CHECKIN_PIN, lastCheckinButtonState, lastCheckinButtonTime)) {
    showHistoryOnOled = false;
    addLog("[*] Nút Check-in được nhấn.");
    if (apiCheckin("Check-in thu cong bang nut ESP32")) {
      markCheckinToday();
      addLog("[+] Check-in bằng nút thành công.");
    } else {
      addLog("[-] Check-in bằng nút thất bại.");
    }
    updateOledStatus(true);
  }

  if (buttonPressed(BTN_CHECKOUT_PIN, lastCheckoutButtonState, lastCheckoutButtonTime)) {
    showHistoryOnOled = false;
    addLog("[*] Nút Check-out được nhấn.");
    if (apiCheckout("Check-out thu cong bang nut ESP32")) {
      markCheckoutToday();
      addLog("[+] Check-out bằng nút thành công.");
    } else {
      addLog("[-] Check-out bằng nút thất bại.");
    }
    updateOledStatus(true);
  }

  if (buttonPressed(BTN_HISTORY_PIN, lastHistoryButtonState, lastHistoryButtonTime)) {
    addLog("[*] Nút History được nhấn.");
    if (apiFetchHistory()) {
      addLog("[+] Đã tải lịch sử chấm công.");
    } else {
      addLog("[-] Tải lịch sử bằng nút thất bại.");
    }
    updateOledStatus(true);
  }
}

// ==================== GIAO DIỆN WEB SERVER CỦA ESP32 ====================
const char INDEX_HTML[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html lang="vi">
<head>
  <meta charset="UTF-8">
  <meta name="viewport" content="width=device-width, initial-scale=1.0">
  <title>Bảng Điều Khiển ESP32 Timekeeper</title>
  <style>
    :root {
      --bg-color: #0f172a;
      --panel-bg: #1e293b;
      --text-color: #f8fafc;
      --text-muted: #94a3b8;
      --border-color: #334155;
      --primary-color: #3b82f6;
      --success-color: #10b981;
      --danger-color: #ef4444;
      --accent-color: #f59e0b;
    }
    body {
      background-color: var(--bg-color);
      color: var(--text-color);
      font-family: 'Segoe UI', system-ui, -apple-system, sans-serif;
      margin: 0;
      padding: 15px;
      line-height: 1.5;
    }
    .container {
      max-width: 800px;
      margin: 0 auto;
    }
    .header {
      text-align: center;
      margin-bottom: 25px;
      padding-bottom: 15px;
      border-bottom: 1px solid var(--border-color);
    }
    .header h1 {
      margin: 0 0 5px 0;
      font-size: 22px;
      color: var(--primary-color);
    }
    .header p {
      color: var(--text-muted);
      margin: 0;
      font-size: 13px;
    }
    .nav-tabs {
      display: flex;
      border-bottom: 1px solid var(--border-color);
      margin-bottom: 20px;
    }
    .nav-tab {
      padding: 10px 20px;
      cursor: pointer;
      border-bottom: 3px solid transparent;
      color: var(--text-muted);
      font-weight: 600;
      transition: all 0.2s;
    }
    .nav-tab.active {
      border-bottom-color: var(--primary-color);
      color: var(--text-color);
    }
    .tab-content {
      display: none;
    }
    .tab-content.active {
      display: block;
    }
    .card {
      background-color: var(--panel-bg);
      border: 1px solid var(--border-color);
      border-radius: 8px;
      padding: 20px;
      margin-bottom: 20px;
    }
    .card h2 {
      margin-top: 0;
      margin-bottom: 15px;
      font-size: 16px;
      border-left: 4px solid var(--primary-color);
      padding-left: 8px;
    }
    .grid {
      display: grid;
      grid-template-columns: repeat(auto-fit, minmax(220px, 1fr));
      gap: 15px;
    }
    .stat-box {
      background-color: rgba(15, 23, 42, 0.4);
      border: 1px solid var(--border-color);
      border-radius: 6px;
      padding: 12px;
    }
    .stat-label {
      font-size: 11px;
      color: var(--text-muted);
      margin-bottom: 3px;
      text-transform: uppercase;
      letter-spacing: 0.5px;
    }
    .stat-val {
      font-size: 15px;
      font-weight: bold;
    }
    .badge {
      display: inline-block;
      padding: 2px 6px;
      border-radius: 4px;
      font-size: 11px;
      font-weight: bold;
    }
    .badge-success { background-color: var(--success-color); color: white; }
    .badge-warn { background-color: var(--accent-color); color: white; }
    .text-success { color: var(--success-color); }
    .text-danger { color: var(--danger-color); }
    
    .log-console {
      background-color: #0b0f19;
      border: 1px solid var(--border-color);
      border-radius: 6px;
      padding: 15px;
      font-family: 'Consolas', monospace;
      font-size: 12px;
      height: 200px;
      overflow-y: auto;
      white-space: pre-wrap;
      color: #e2e8f0;
    }
    .btn-group {
      display: flex;
      gap: 10px;
      margin-top: 15px;
    }
    .btn {
      flex: 1;
      padding: 10px 15px;
      border: none;
      border-radius: 6px;
      font-weight: bold;
      font-size: 13px;
      cursor: pointer;
      text-align: center;
      transition: opacity 0.2s;
      color: white;
    }
    .btn:disabled {
      opacity: 0.5;
      cursor: not-allowed;
    }
    .btn:hover:not(:disabled) {
      opacity: 0.9;
    }
    .btn-primary { background-color: var(--primary-color); }
    .btn-success { background-color: var(--success-color); }
    .btn-danger { background-color: var(--danger-color); }
    
    .form-group {
      margin-bottom: 12px;
    }
    .form-group label {
      display: block;
      font-size: 13px;
      margin-bottom: 5px;
      color: var(--text-muted);
    }
    .form-control {
      width: 100%;
      padding: 8px 12px;
      background-color: rgba(15, 23, 42, 0.6);
      border: 1px solid var(--border-color);
      border-radius: 6px;
      color: var(--text-color);
      box-sizing: border-box;
      font-size: 13px;
    }
    .form-control:focus {
      border-color: var(--primary-color);
      outline: none;
    }
    .form-row {
      display: grid;
      grid-template-columns: 1fr 1fr;
      gap: 15px;
    }
    .btn-submit {
      width: 100%;
      padding: 12px;
      margin-top: 10px;
      font-size: 14px;
    }
  </style>
</head>
<body>
  <div class="container">
    <div class="header">
      <h1>HỆ THỐNG ĐỐI SOÁT CHẤM CÔNG ESP32</h1>
      <p>Bảng quản lý WiFi, NTP Time & Cấu hình dịch vụ tự động</p>
    </div>
    
    <div class="nav-tabs">
      <div class="nav-tab active" onclick="showTab('tab-status', this)">Bảng giám sát</div>
      <div class="nav-tab" onclick="showTab('tab-settings', this)">Cấu hình hệ thống</div>
    </div>
    
    <!-- TAB STATUS -->
    <div id="tab-status" class="tab-content active">
      <div class="card">
        <h2>Trạng thái hoạt động</h2>
        <div class="grid">
          <div class="stat-box">
            <div class="stat-label">Thời gian hệ thống</div>
            <div id="sys-time" class="stat-val">Đang tải...</div>
          </div>
          <div class="stat-box">
            <div class="stat-label">Chế độ vận hành</div>
            <div class="stat-val"><span id="mode-badge" class="badge">Đang tải...</span></div>
          </div>
          <div class="stat-box">
            <div class="stat-label">Tên mạng Wi-Fi</div>
            <div id="wifi-ssid" class="stat-val">Đang tải...</div>
          </div>
          <div class="stat-box">
            <div class="stat-label">Địa chỉ IP thiết bị</div>
            <div id="wifi-ip" class="stat-val">Đang tải...</div>
          </div>
          <div class="stat-box">
            <div class="stat-label">Cường độ Wi-Fi</div>
            <div id="wifi-rssi" class="stat-val">Đang tải...</div>
          </div>
          <div class="stat-box">
            <div class="stat-label">Mã nhân viên</div>
            <div id="emp-code-val" class="stat-val">Đang tải...</div>
          </div>
          <div class="stat-box">
            <div class="stat-label">Mã thiết bị (deviceId)</div>
            <div id="device-id-val" class="stat-val" style="font-size:11px; word-break: break-all;">Đang tải...</div>
          </div>
          <div class="stat-box">
            <div class="stat-label">Check-in hôm nay</div>
            <div id="ci-status" class="stat-val">Đang tải...</div>
          </div>
          <div class="stat-box">
            <div class="stat-label">Check-out hôm nay</div>
            <div id="co-status" class="stat-val">Đang tải...</div>
          </div>
        </div>
      </div>
      
      <div class="card">
        <h2>Nhật ký hệ thống (Hành động gần đây)</h2>
        <div id="log-console" class="log-console">Đang tải nhật ký...</div>
        
        <div class="btn-group">
          <button id="btn-manual-checkin" class="btn btn-success" onclick="manualCheck('checkin')">Chấm công vào (Check-in)</button>
          <button id="btn-manual-checkout" class="btn btn-danger" onclick="manualCheck('checkout')">Chấm công ra (Check-out)</button>
        </div>
      </div>
    </div>
    
    <!-- TAB SETTINGS -->
    <div id="tab-settings" class="tab-content">
      <form id="config-form" class="card">
        <h2>Cài đặt kết nối & Chấm công</h2>
        
        <div class="form-row">
          <div class="form-group">
            <label for="ssid">Tên WiFi (SSID):</label>
            <input type="text" id="ssid" name="ssid" class="form-control" required placeholder="Nhập SSID WiFi">
          </div>
          <div class="form-group">
            <label for="pass">Mật khẩu WiFi:</label>
            <input type="password" id="pass" name="pass" class="form-control" placeholder="Để trống nếu không đổi">
          </div>
        </div>
        
        <div class="form-row">
          <div class="form-group">
            <label for="empCode">Mã nhân viên:</label>
            <input type="text" id="empCode" name="empCode" class="form-control" required placeholder="Ví dụ: nghiant">
          </div>
          <div class="form-group">
            <label for="empPass">Mật khẩu tài khoản:</label>
            <input type="password" id="empPass" name="empPass" class="form-control" placeholder="Để trống nếu không đổi">
          </div>
        </div>
        
        <div class="form-group">
          <label for="devId">Mã thiết bị (deviceId) - Để trống để tự lấy MAC Address:</label>
          <input type="text" id="devId" name="devId" class="form-control" placeholder="Mã UUID duy nhất">
        </div>
        
        <div class="form-row">
          <div class="form-group">
            <label for="lat">Vĩ độ GPS (Latitude):</label>
            <input type="number" step="any" id="lat" name="lat" class="form-control" required>
          </div>
          <div class="form-group">
            <label for="lon">Kinh độ GPS (Longitude):</label>
            <input type="number" step="any" id="lon" name="lon" class="form-control" required>
          </div>
        </div>
        
        <div class="form-row">
          <div class="form-group">
            <label>Khung giờ tự động Check-in:</label>
            <div style="display:flex; gap: 5px;">
              <input type="text" id="ciStart" name="ciStart" class="form-control" style="text-align:center" placeholder="Bắt đầu ví dụ: 08:00" required>
              <input type="text" id="ciEnd" name="ciEnd" class="form-control" style="text-align:center" placeholder="Kết thúc ví dụ: 08:30" required>
            </div>
          </div>
          <div class="form-group">
            <label>Khung giờ tự động Check-out:</label>
            <div style="display:flex; gap: 5px;">
              <input type="text" id="coStart" name="coStart" class="form-control" style="text-align:center" placeholder="Bắt đầu ví dụ: 18:00" required>
              <input type="text" id="coEnd" name="coEnd" class="form-control" style="text-align:center" placeholder="Kết thúc ví dụ: 18:30" required>
            </div>
          </div>
        </div>
        
        <button type="submit" id="btn-submit" class="btn btn-primary btn-submit">Lưu cấu hình & Khởi động lại</button>
      </form>
    </div>
  </div>

  <script>
    function showTab(tabId, tabEl) {
      document.querySelectorAll('.tab-content').forEach(el => el.classList.remove('active'));
      document.querySelectorAll('.nav-tab').forEach(el => el.classList.remove('active'));
      document.getElementById(tabId).classList.add('active');
      tabEl.classList.add('active');
      
      if (tabId === 'tab-settings') {
        // Tải các giá trị hiện tại vào Form
        fetch('/status')
          .then(res => res.json())
          .then(data => {
            document.getElementById('ssid').value = data.wifi_ssid || '';
            document.getElementById('empCode').value = data.emp_code || '';
            document.getElementById('devId').value = data.device_id || '';
            document.getElementById('lat').value = data.latitude || 0;
            document.getElementById('lon').value = data.longitude || 0;
            document.getElementById('ciStart').value = data.ci_start || '08:00';
            document.getElementById('ciEnd').value = data.ci_end || '08:30';
            document.getElementById('coStart').value = data.co_start || '18:00';
            document.getElementById('coEnd').value = data.co_end || '18:30';
          });
      }
    }
    
    function updateStatus() {
      fetch('/status')
        .then(res => res.json())
        .then(data => {
          document.getElementById('sys-time').innerText = data.time;
          document.getElementById('wifi-ssid').innerText = data.wifi_ssid || 'Chưa cấu hình';
          document.getElementById('wifi-ip').innerText = data.wifi_ip;
          document.getElementById('emp-code-val').innerText = data.emp_code || 'Chưa cấu hình';
          document.getElementById('device-id-val').innerText = data.device_id || 'Chưa cấu hình';
          
          let rssi = data.wifi_rssi;
          document.getElementById('wifi-rssi').innerText = data.ap_mode ? 'N/A' : (rssi + ' dBm');
          
          document.getElementById('mode-badge').innerText = data.ap_mode ? 'WiFi Setup AP (Cục bộ)' : 'WiFi Station (Chạy ngầm)';
          document.getElementById('mode-badge').className = 'badge ' + (data.ap_mode ? 'badge-warn' : 'badge-success');
          
          const today = data.date;
          const isCiDone = data.last_ci_date === today;
          document.getElementById('ci-status').innerText = isCiDone ? 'Đã chấm công vào' : 'Chưa gửi';
          document.getElementById('ci-status').className = 'stat-val ' + (isCiDone ? 'text-success' : 'text-danger');
          
          const isCoDone = data.last_co_date === today;
          document.getElementById('co-status').innerText = isCoDone ? 'Đã chấm công ra' : 'Chưa gửi';
          document.getElementById('co-status').className = 'stat-val ' + (isCoDone ? 'text-success' : 'text-danger');
          
          // Đọc logs
          const logConsole = document.getElementById('log-console');
          const isScrolledToBottom = logConsole.scrollHeight - logConsole.clientHeight <= logConsole.scrollTop + 30;
          logConsole.innerText = data.logs.join('\n');
          if (isScrolledToBottom) {
            logConsole.scrollTop = logConsole.scrollHeight;
          }
        })
        .catch(err => console.error('Lỗi khi tải trạng thái:', err));
    }
    
    function manualCheck(type) {
      const btn = document.getElementById('btn-manual-' + type);
      btn.disabled = true;
      const originalText = btn.innerText;
      btn.innerText = 'Đang gửi lệnh...';
      
      fetch('/manual-' + type)
        .then(res => res.text())
        .then(text => {
          alert(text);
          updateStatus();
        })
        .catch(err => alert('Lỗi kết nối thiết bị: ' + err))
        .finally(() => {
          btn.disabled = false;
          btn.innerText = originalText;
        });
    }
    
    document.getElementById('config-form').addEventListener('submit', function(e) {
      e.preventDefault();
      
      const submitBtn = document.getElementById('btn-submit');
      submitBtn.disabled = true;
      submitBtn.innerText = 'Đang gửi lưu cấu hình...';
      
      const params = new URLSearchParams();
      for (const pair of new FormData(this)) {
        params.append(pair[0], pair[1]);
      }
      
      fetch('/save', {
        method: 'POST',
        headers: {
          'Content-Type': 'application/x-www-form-urlencoded'
        },
        body: params
      })
      .then(res => res.text())
      .then(text => {
        alert('Cấu hình đã lưu thành công! ESP32 sẽ khởi động lại và kết nối Wi-Fi mới sau 3 giây.');
        setTimeout(() => {
          window.location.reload();
        }, 5000);
      })
      .catch(err => {
        alert('Lỗi lưu cấu hình: ' + err);
        submitBtn.disabled = false;
        submitBtn.innerText = 'Lưu cấu hình & Khởi động lại';
      });
    });
    
    // Tự động quét trạng thái sau mỗi 3 giây
    updateStatus();
    setInterval(updateStatus, 3000);
  </script>
</body>
</html>
)rawliteral";

// ==================== CÁC XỬ LÝ YÊU CẦU WEB SERVER ====================
void handleIndex() {
  server.send_P(200, "text/html", INDEX_HTML);
}

void handleStatus() {
  time_t now = time(nullptr);
  struct tm timeinfo;
  char timeStr[30] = "Chưa đồng bộ giờ";
  char dateStr[20] = "1970-01-01";
  
  if (now > 1000000000) {
    localtime_r(&now, &timeinfo);
    strftime(timeStr, sizeof(timeStr), "%Y-%m-%d %H:%M:%S", &timeinfo);
    strftime(dateStr, sizeof(dateStr), "%Y-%m-%d", &timeinfo);
  }

  JsonDocument doc;
  doc["time"] = timeStr;
  doc["date"] = dateStr;
  doc["wifi_ssid"] = wifiSSID;
  doc["wifi_ip"] = isAPMode ? WiFi.softAPIP().toString() : WiFi.localIP().toString();
  doc["wifi_rssi"] = isAPMode ? 0 : WiFi.RSSI();
  doc["ap_mode"] = isAPMode;
  doc["emp_code"] = employeeCode;
  doc["device_id"] = deviceId;
  doc["latitude"] = latitude;
  doc["longitude"] = longitude;
  doc["ci_start"] = ciStart;
  doc["ci_end"] = ciEnd;
  doc["co_start"] = coStart;
  doc["co_end"] = coEnd;
  doc["last_ci_date"] = lastCiDate;
  doc["last_co_date"] = lastCoDate;

  JsonArray logs = doc["logs"].to<JsonArray>();
  for (int i = 0; i < MAX_LOGS; i++) {
    int idx = (logIndex + i) % MAX_LOGS;
    if (sysLogs[idx].length() > 0) {
      logs.add(sysLogs[idx]);
    }
  }

  String json;
  serializeJson(doc, json);
  server.send(200, "application/json", json);
}

void handleSave() {
  String newCiStart = server.hasArg("ciStart") ? server.arg("ciStart") : ciStart;
  String newCiEnd = server.hasArg("ciEnd") ? server.arg("ciEnd") : ciEnd;
  String newCoStart = server.hasArg("coStart") ? server.arg("coStart") : coStart;
  String newCoEnd = server.hasArg("coEnd") ? server.arg("coEnd") : coEnd;

  if (!isValidTimeRange(newCiStart, newCiEnd) || !isValidTimeRange(newCoStart, newCoEnd)) {
    addLog("[-] Cấu hình giờ không hợp lệ. Vui lòng nhập dạng HH:MM và đảm bảo giờ bắt đầu <= giờ kết thúc.");
    server.send(400, "text/plain", "Khung giờ không hợp lệ. Vui lòng nhập dạng HH:MM, ví dụ 08:00.");
    return;
  }

  if (server.hasArg("ssid")) {
    wifiSSID = server.arg("ssid");
  }
  if (server.hasArg("pass") && server.arg("pass").length() > 0) {
    wifiPass = server.arg("pass");
  }
  if (server.hasArg("empCode")) {
    employeeCode = server.arg("empCode");
  }
  if (server.hasArg("empPass") && server.arg("empPass").length() > 0) {
    password = server.arg("empPass");
  }
  if (server.hasArg("devId")) {
    deviceId = server.arg("devId");
    if (deviceId.length() == 0) {
      String mac = WiFi.macAddress();
      mac.replace(":", "");
      deviceId = mac;
    }
  }
  if (server.hasArg("lat")) {
    latitude = server.arg("lat").toDouble();
  }
  if (server.hasArg("lon")) {
    longitude = server.arg("lon").toDouble();
  }
  if (server.hasArg("ciStart")) {
    ciStart = server.arg("ciStart");
  }
  if (server.hasArg("ciEnd")) {
    ciEnd = server.arg("ciEnd");
  }
  if (server.hasArg("coStart")) {
    coStart = server.arg("coStart");
  }
  if (server.hasArg("coEnd")) {
    coEnd = server.arg("coEnd");
  }
  
  saveConfiguration();
  server.send(200, "text/plain", "OK");
  
  delay(1000);
  addLog("[*] Thiết bị đang khởi động lại...");
  delay(1000);
  ESP.restart();
}

void handleManualCheckin() {
  addLog("[*] Check-in thủ công được kích hoạt từ Web.");
  if (apiCheckin("Check-in thu cong tu Web Server ESP32")) {
    markCheckinToday();
    server.send(200, "text/plain", "Chấm công Check-in THÀNH CÔNG!");
  } else {
    server.send(500, "text/plain", "Check-in thất bại. Vui lòng xem nhật ký Serial/Web console.");
  }
}

void handleManualCheckout() {
  addLog("[*] Check-out thủ công được kích hoạt từ Web.");
  if (apiCheckout("Check-out thu cong tu Web Server ESP32")) {
    markCheckoutToday();
    server.send(200, "text/plain", "Chấm công Check-out THÀNH CÔNG!");
  } else {
    server.send(500, "text/plain", "Check-out thất bại. Vui lòng xem nhật ký Serial/Web console.");
  }
}

// ==================== BỘ TỰ ĐỘNG LẬP LỊCH CHẤM CÔNG (AUTO SCHEDULER) ====================
void checkScheduler() {
  time_t now = time(nullptr);
  if (now < 1000000000) {
    // Chưa đồng bộ được giờ thì chưa chạy Scheduler
    return;
  }
  
  struct tm timeinfo;
  localtime_r(&now, &timeinfo);
  
  char dateStr[20];
  strftime(dateStr, sizeof(dateStr), "%Y-%m-%d", &timeinfo);
  String today = String(dateStr);
  
  char timeStr[10];
  strftime(timeStr, sizeof(timeStr), "%H:%M", &timeinfo);
  String currentTime = String(timeStr);
  
  // 1. TỰ ĐỘNG CHECK-IN
  if (lastCiDate != today) {
    if (currentTime >= ciStart && currentTime <= ciEnd) {
      // Đảm bảo không thử liên tục nếu trước đó vừa lỗi (khoảng cách 5 phút)
      if (lastCiAttemptTime == 0 || millis() - lastCiAttemptTime > RETRY_INTERVAL_MS) {
        addLog("[*] Bắt đầu tự động gửi API Check-in (Khung giờ " + ciStart + " - " + ciEnd + ")...");
        lastCiAttemptTime = millis();
        if (apiCheckin("Check-in tu dong tu thiet bi ESP32")) {
          lastCiDate = today;
          saveLastActivityDate("last_ci_date", lastCiDate);
          addLog("[+] Đã cập nhật trạng thái Check-in hoàn tất trong ngày: " + today);
        } else {
          addLog("[-] Tự động Check-in thất bại. Sẽ thử lại sau 5 phút nếu vẫn trong khung giờ.");
        }
      }
    }
  }
  
  // 2. TỰ ĐỘNG CHECK-OUT
  if (lastCoDate != today) {
    if (currentTime >= coStart && currentTime <= coEnd) {
      // Đảm bảo không thử liên tục nếu trước đó vừa lỗi (khoảng cách 5 phút)
      if (lastCoAttemptTime == 0 || millis() - lastCoAttemptTime > RETRY_INTERVAL_MS) {
        addLog("[*] Bắt đầu tự động gửi API Check-out (Khung giờ " + coStart + " - " + coEnd + ")...");
        lastCoAttemptTime = millis();
        if (apiCheckout("Check-out tu dong tu thiet bi ESP32")) {
          lastCoDate = today;
          saveLastActivityDate("last_co_date", lastCoDate);
          addLog("[+] Đã cập nhật trạng thái Check-out hoàn tất trong ngày: " + today);
        } else {
          addLog("[-] Tự động Check-out thất bại. Sẽ thử lại sau 5 phút nếu vẫn trong khung giờ.");
        }
      }
    }
  }
}

// ==================== CÁC HÀM CƠ BẢN CỦA ARDUINO ====================
void setup() {
  Serial.begin(115200);
  delay(1000);
  
  Serial.println("\n==================================================");
  Serial.println("         ESP32 TIMEKEEPER WEB-AP SYSTEM           ");
  Serial.println("==================================================");
  setupOled();
  setupButtons();
  
  // 1. Kết nối WiFi / Tạo AP
  setupWiFi();
  
  // 2. Cấu hình các Endpoint của Web Server
  server.on("/", handleIndex);
  server.on("/status", handleStatus);
  server.on("/save", HTTP_POST, handleSave);
  server.on("/manual-checkin", handleManualCheckin);
  server.on("/manual-checkout", handleManualCheckout);
  
  server.begin();
  addLog("[+] Web Server đã khởi chạy ở Port 80.");
  updateOledStatus(true);
}

void loop() {
  // Xử lý các kết nối mạng tới Web Server
  server.handleClient();
  handleButtonActions();
  if (!isAPMode && WiFi.status() == WL_CONNECTED && !timeSynced && millis() - lastNtpRetryTime > NTP_RETRY_INTERVAL_MS) {
    syncTimeFromNtp(true);
  }
  updateOledStatus();
  
  // Chạy lập lịch tự động mỗi 10 giây một lần
  if (millis() - lastSchedulerCheck > 10000) {
    lastSchedulerCheck = millis();
    if (!isAPMode) {
      checkScheduler();
    }
  }
  
  // Giải phóng CPU nhúng
  delay(1);
}
