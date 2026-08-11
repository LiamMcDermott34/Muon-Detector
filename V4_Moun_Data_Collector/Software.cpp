#include <Wire.h>
#include <SPI.h>
#include <SD.h>
#include "RTClib.h"
#include <LiquidCrystal_I2C.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include "mbedtls/base64.h" // <-- Swapped to the ESP32 hardware base64 library

// ==========================================
// WIFI & GITHUB SETTINGS
// ==========================================
const char* WIFI_SSID     = "";
const char* WIFI_PASSWORD = "";

const char* GITHUB_TOKEN  = "";
const char* GITHUB_OWNER  = "LiamMcDermott34"; 
const char* GITHUB_REPO   = "Muon_Detector_Data";     

// ==========================================
// PIN DEFINITIONS
// ==========================================
#define PIN_G1_SIG      34
#define PIN_G2_SIG      35
#define PIN_START_BTN   27
#define PIN_SD_CS       5

const unsigned long COINCIDENCE_WINDOW_US = 1000; 

// ==========================================
// OBJECTS
// ==========================================
RTC_DS3231 rtc;
LiquidCrystal_I2C lcd(0x27, 20, 4); 
WiFiClientSecure secureClient;

// ==========================================
// VOLATILE VARIABLES FOR INTERRUPTS
// ==========================================
volatile unsigned long int_d1_counts = 0;
volatile unsigned long int_d2_counts = 0;
volatile unsigned long int_muon_counts = 0;

volatile unsigned long daily_d1_counts = 0;
volatile unsigned long daily_d2_counts = 0;
volatile unsigned long daily_muon_counts = 0;

volatile unsigned long last_g1_micros = 0;
volatile unsigned long last_g2_micros = 0;
volatile unsigned long last_muon_micros = 0;

// ==========================================
// GLOBAL STATE VARIABLES
// ==========================================
bool isWaitingForSync = true;
int currentDay = -1;
unsigned long lastLcdUpdate = 0;
int lcdScreenState = 0; 

// ==========================================
// BASE64 HELPER FUNCTIONS
// ==========================================
String encodeBase64(String text) {
  size_t olen;
  size_t dlen = ((text.length() + 2) / 3) * 4 + 1;
  unsigned char* dst = (unsigned char*)malloc(dlen);
  if(!dst) return "";
  mbedtls_base64_encode(dst, dlen, &olen, (const unsigned char*)text.c_str(), text.length());
  String res = String((char*)dst, olen);
  free(dst);
  return res;
}

String decodeBase64(String text) {
  size_t olen;
  size_t dlen = text.length(); 
  unsigned char* dst = (unsigned char*)malloc(dlen + 1);
  if(!dst) return "";
  mbedtls_base64_decode(dst, dlen, &olen, (const unsigned char*)text.c_str(), text.length());
  dst[olen] = '\0'; 
  String res = String((char*)dst);
  free(dst);
  return res;
}

// ==========================================
// INTERRUPT SERVICE ROUTINES (ISR)
// ==========================================
void IRAM_ATTR isr_G1() {
  unsigned long now_us = micros();
  int_d1_counts++;
  daily_d1_counts++;
  if (now_us - last_g2_micros <= COINCIDENCE_WINDOW_US) {
    if (now_us - last_muon_micros > COINCIDENCE_WINDOW_US) {
      int_muon_counts++;
      daily_muon_counts++;
      last_muon_micros = now_us;
    }
  }
  last_g1_micros = now_us;
}

void IRAM_ATTR isr_G2() {
  unsigned long now_us = micros();
  int_d2_counts++;
  daily_d2_counts++;
  if (now_us - last_g1_micros <= COINCIDENCE_WINDOW_US) {
    if (now_us - last_muon_micros > COINCIDENCE_WINDOW_US) {
      int_muon_counts++;
      daily_muon_counts++;
      last_muon_micros = now_us;
    }
  }
  last_g2_micros = now_us;
}

// ==========================================
// SETUP
// ==========================================
void setup() {
  Serial.begin(115200);
  Wire.begin(21, 22);

  lcd.init();
  lcd.backlight();
  lcd.setCursor(0, 0);
  lcd.print("Muon Detector Boot");

  pinMode(PIN_START_BTN, INPUT_PULLUP);

  // 1. Connect to WiFi
  lcd.setCursor(0, 1);
  lcd.print("WiFi: Connecting...");
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  int wifiAttempts = 0;
  while (WiFi.status() != WL_CONNECTED && wifiAttempts < 20) {
    delay(500);
    wifiAttempts++;
  }
  lcd.setCursor(0, 1);
  if (WiFi.status() == WL_CONNECTED) {
    lcd.print("WiFi: CONNECTED!   ");
    secureClient.setInsecure(); 
  } else {
    lcd.print("WiFi: FAILED!      ");
  }

  // 2. Check RTC
  lcd.setCursor(0, 2);
  if (!rtc.begin()) {
    lcd.print("RTC: FAILED! Halt.");
    while (1);
  }
  lcd.print("RTC: OK");
  if (rtc.lostPower()) rtc.adjust(DateTime(F(__DATE__), F(__TIME__)));

  // 3. Check SD Card
  lcd.setCursor(0, 3);
  SPI.begin(18, 19, 23, PIN_SD_CS); 
  if (!SD.begin(PIN_SD_CS)) {
    lcd.print("SD Card: FAILED! Hlt");
    while (1);
  }
  lcd.print("SD Card: OK");

  delay(2000);
  lcd.clear();

  // Wait for START Button
  lcd.setCursor(0, 0); lcd.print("System Ready.");
  lcd.setCursor(0, 2); lcd.print("Press START Button");
  
  while (digitalRead(PIN_START_BTN) == HIGH) { delay(50); }

  lcd.clear();
  lcd.print("Starting...");
  delay(1000);
  lcd.clear();

  pinMode(PIN_G1_SIG, INPUT_PULLUP);
  pinMode(PIN_G2_SIG, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(PIN_G1_SIG), isr_G1, FALLING); 
  attachInterrupt(digitalPinToInterrupt(PIN_G2_SIG), isr_G2, FALLING);

  DateTime now = rtc.now();
  currentDay = now.day();
}

// ==========================================
// MAIN LOOP
// ==========================================
void loop() {
  DateTime now = rtc.now();

  if (now.day() != currentDay) {
    noInterrupts();
    daily_d1_counts = 0;
    daily_d2_counts = 0;
    daily_muon_counts = 0;
    interrupts();
    currentDay = now.day();
  }

  if (isWaitingForSync) {
    if (now.minute() % 5 == 0 && now.second() == 0) {
      noInterrupts();
      int_d1_counts = 0; int_d2_counts = 0; int_muon_counts = 0;
      interrupts();
      isWaitingForSync = false; 
      delay(1000); 
    }
  } 
  else {
    if (now.minute() % 5 == 0 && now.second() == 0) {
      noInterrupts();
      unsigned long d1 = int_d1_counts;
      unsigned long d2 = int_d2_counts;
      unsigned long muons = int_muon_counts;
      int_d1_counts = 0; int_d2_counts = 0; int_muon_counts = 0;
      interrupts();

      lcd.clear();
      lcd.setCursor(0,1);
      lcd.print("Saving & Uploading..");
      
      saveAndUploadData(now, d1, d2, muons);
      
      delay(1000); 
    }
  }

  if (millis() - lastLcdUpdate > 2500 && !isWaitingForSync) {
    updateLCD(now);
    lastLcdUpdate = millis();
  }
}

// ==========================================
// DATA HANDLING (SD + GITHUB)
// ==========================================
void saveAndUploadData(DateTime t, unsigned long d1, unsigned long d2, unsigned long muons) {
  char filenameBase[16];
  snprintf(filenameBase, sizeof(filenameBase), "%04d-%02d-%02d.csv", t.year(), t.month(), t.day());
  
  char dataLine[64];
  snprintf(dataLine, sizeof(dataLine), "%04d-%02d-%02d,%02d:%02d:%02d,%lu,%lu,%lu", 
           t.year(), t.month(), t.day(), t.hour(), t.minute(), t.second(), d1, d2, muons);

  // --- 1. SAVE TO SD CARD ---
  String sdFilename = "/" + String(filenameBase);
  bool fileExists = SD.exists(sdFilename);
  File dataFile = SD.open(sdFilename, FILE_APPEND);
  
  if (dataFile) {
    if (!fileExists) dataFile.println("Date,Time,D1_Counts,D2_Counts,Coincidences");
    dataFile.println(dataLine);
    dataFile.close();
    Serial.println("Saved to SD: " + String(dataLine));
  } else {
    Serial.println("SD Write Error!");
  }

  // --- 2. UPLOAD TO GITHUB ---
  if (WiFi.status() == WL_CONNECTED) {
    pushToGitHub(String(filenameBase), String(dataLine));
  } else {
    Serial.println("WiFi disconnected, skipping GitHub.");
  }
}

void pushToGitHub(String filename, String newDataLine) {
  HTTPClient http;
  String url = "https://api.github.com/repos/" + String(GITHUB_OWNER) + "/" + String(GITHUB_REPO) + "/contents/Moun_Data/" + filename;

  http.begin(secureClient, url);
  http.addHeader("Authorization", "Bearer " + String(GITHUB_TOKEN));
  http.addHeader("User-Agent", "ESP32-Muon-Detector");
  http.addHeader("Accept", "application/vnd.github+json");

  int httpCode = http.GET();
  String sha = "";
  String fileContent = "";

  if (httpCode == HTTP_CODE_OK) {
    JsonDocument doc;
    deserializeJson(doc, http.getStream());
    sha = doc["sha"].as<String>();
    String encodedContent = doc["content"].as<String>();
    
    encodedContent.replace("\n", ""); 
    fileContent = decodeBase64(encodedContent);
  } else if (httpCode == HTTP_CODE_NOT_FOUND) {
    fileContent = "Date,Time,D1_Counts,D2_Counts,Coincidences\n";
  } else {
    Serial.println("GitHub GET failed: " + String(httpCode));
    http.end();
    return; 
  }
  http.end();

  fileContent += newDataLine + "\n";
  String newEncoded = encodeBase64(fileContent);

  http.begin(secureClient, url);
  http.addHeader("Authorization", "Bearer " + String(GITHUB_TOKEN));
  http.addHeader("User-Agent", "ESP32-Muon-Detector");
  http.addHeader("Accept", "application/vnd.github+json");
  http.addHeader("Content-Type", "application/json");

  JsonDocument putDoc;
  putDoc["message"] = "Auto-update: added muon data";
  putDoc["content"] = newEncoded;
  if (sha != "") {
    putDoc["sha"] = sha; 
  }

  String putPayload;
  serializeJson(putDoc, putPayload);

  int putCode = http.PUT(putPayload);
  if (putCode == HTTP_CODE_OK || putCode == HTTP_CODE_CREATED) {
    Serial.println("GitHub Push Success!");
  } else {
    Serial.println("GitHub Push Failed: " + String(putCode));
  }
  http.end();
}

// ==========================================
// LCD UPDATE 
// ==========================================
void updateLCD(DateTime t) {
  noInterrupts();
  unsigned long i_d1 = int_d1_counts;
  unsigned long i_d2 = int_d2_counts;
  unsigned long i_muons = int_muon_counts;
  unsigned long d_d1 = daily_d1_counts;
  unsigned long d_d2 = daily_d2_counts;
  unsigned long d_muons = daily_muon_counts;
  interrupts();

  char timeStr[9];
  snprintf(timeStr, sizeof(timeStr), "%02d:%02d:%02d", t.hour(), t.minute(), t.second());

  lcd.clear();
  if (isWaitingForSync) {
    lcd.setCursor(0, 0); lcd.print("Syncing Clock...");
    lcd.setCursor(0, 1); lcd.print("Time: "); lcd.print(timeStr);
    lcd.setCursor(0, 3); lcd.print("Waiting for XX:05...");
  } 
  else {
    if (lcdScreenState == 0) {
      lcd.setCursor(0, 0); lcd.print("--- 5 MIN DATA ---");
      lcd.setCursor(0, 1); lcd.print("Time: "); lcd.print(timeStr);
      lcd.setCursor(0, 2); lcd.print("G1: "); lcd.print(i_d1);
      lcd.print(" G2: "); lcd.print(i_d2);
      lcd.setCursor(0, 3); lcd.print("MUONS DETECTED: "); lcd.print(i_muons);
    } else {
      char dateStr[11];
      snprintf(dateStr, sizeof(dateStr), "%04d-%02d-%02d", t.year(), t.month(), t.day());
      lcd.setCursor(0, 0); lcd.print("--- DAILY TOTAL ---");
      lcd.setCursor(0, 1); lcd.print("Date: "); lcd.print(dateStr);
      lcd.setCursor(0, 2); lcd.print("G1: "); lcd.print(d_d1);
      lcd.setCursor(10, 2); lcd.print("G2: "); lcd.print(d_d2);
      lcd.setCursor(0, 3); lcd.print("TOTAL MUONS: "); lcd.print(d_muons);
    }
    lcdScreenState = !lcdScreenState;
  }
}
