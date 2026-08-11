#include <Wire.h>
#include <time.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <Adafruit_Sensor.h>
#include "Adafruit_BMP3XX.h"
#include "mbedtls/base64.h"

// ==========================================
// WIFI, GITHUB & API SETTINGS
// ==========================================
const char* WIFI_SSID     = "";
const char* WIFI_PASSWORD = "";

const char* GITHUB_TOKEN  = "";
const char* GITHUB_OWNER  = "LiamMcDermott34"; 
const char* GITHUB_REPO   = "Muon_Detector_Data"; 

// OpenWeather API Settings
const char* OPENWEATHER_API_KEY = "";
const char* CITY_QUERY = ",CA";

// NTP Time Settings
const char* ntpServer = "pool.ntp.org";
const char* tzInfo    = "EST5EDT,M3.2.0,M11.1.0"; // Eastern Time with Daylight Saving Rules

// ==========================================
// OBJECTS
// ==========================================
WiFiClientSecure secureClient;
Adafruit_BMP3XX bmp;

// ==========================================
// GLOBAL STATE VARIABLES
// ==========================================
bool isWaitingForSync = true;
int currentDay = -1;

// Weather Data Variables
float localPressure = 0.0;
float onlineTemp = 0.0;
float onlinePressure = 0.0;
float onlineHumidity = 0.0;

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
// FETCH ONLINE WEATHER
// ==========================================
void fetchOnlineWeather() {
  if (WiFi.status() == WL_CONNECTED) {
    HTTPClient http;
    String url = "http://api.openweathermap.org/data/2.5/weather?q=" + String(CITY_QUERY) + "&appid=" + String(OPENWEATHER_API_KEY) + "&units=metric";
    
    http.begin(url);
    int httpCode = http.GET();
    
    if (httpCode == HTTP_CODE_OK) {
      JsonDocument doc;
      deserializeJson(doc, http.getStream());
      onlineTemp = doc["main"]["temp"];
      onlinePressure = doc["main"]["pressure"];
      onlineHumidity = doc["main"]["humidity"];
      Serial.println("Online weather fetched successfully.");
    } else {
      Serial.println("Weather API failed, code: " + String(httpCode));
    }
    http.end();
  }
}

// ==========================================
// SETUP
// ==========================================
void setup() {
  Serial.begin(115200);
  Wire.begin(21, 22);

  Serial.println("\n--- Weather Station Boot ---");

  // 1. Connect to WiFi
  Serial.print("WiFi: Connecting...");
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  int wifiAttempts = 0;
  while (WiFi.status() != WL_CONNECTED && wifiAttempts < 20) {
    delay(500);
    Serial.print(".");
    wifiAttempts++;
  }
  
  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("\nWiFi: CONNECTED!");
    secureClient.setInsecure(); 
    
    // 2. Sync Time via NTP
    Serial.print("Syncing time via NTP...");
    configTzTime(tzInfo, ntpServer);
    struct tm timeinfo;
    if (getLocalTime(&timeinfo, 10000)) { // 10 second timeout
      Serial.println("\nTime synced successfully!");
    } else {
      Serial.println("\nFailed to sync time.");
    }

  } else {
    Serial.println("\nWiFi: FAILED!");
  }

  // 3. Initialize BMP390
  if (!bmp.begin_I2C()) { 
    Serial.println("BMP390 FAILED! System Halted.");
    while (1);
  }
  Serial.println("BMP390: OK");
  
  // Set up oversampling and filter initialization for BMP390
  bmp.setTemperatureOversampling(BMP3_OVERSAMPLING_8X);
  bmp.setPressureOversampling(BMP3_OVERSAMPLING_4X);
  bmp.setIIRFilterCoeff(BMP3_IIR_FILTER_COEFF_3);
  bmp.setOutputDataRate(BMP3_ODR_50_HZ);

  Serial.println("System Ready. Waiting for the next 5-minute sync mark...");
}

// ==========================================
// MAIN LOOP
// ==========================================
void loop() {
  struct tm timeinfo;
  if (!getLocalTime(&timeinfo)) {
    Serial.println("Failed to obtain time, retrying...");
    delay(2000);
    return;
  }

  if (timeinfo.tm_mday != currentDay) {
    currentDay = timeinfo.tm_mday;
  }

  if (isWaitingForSync) {
    // Wait until minute is a multiple of 5 and seconds hit exactly 00
    if (timeinfo.tm_min % 5 == 0 && timeinfo.tm_sec == 0) {
      isWaitingForSync = false; 
      Serial.println("Clock synced! Performing initial read...");
      
      // Perform initial immediate read
      if(bmp.performReading()) localPressure = bmp.pressure / 100.0; // Convert Pa to hPa
      fetchOnlineWeather();
      uploadData(timeinfo, localPressure, onlineTemp, onlinePressure, onlineHumidity);
      
      delay(1000); // Prevent multi-triggering
    }
  } 
  else {
    if (timeinfo.tm_min % 5 == 0 && timeinfo.tm_sec == 0) {
      Serial.println("5-minute mark reached. Reading Sensors...");
      
      if(bmp.performReading()) {
        localPressure = bmp.pressure / 100.0; 
      }
      fetchOnlineWeather();

      Serial.println("Uploading...");
      uploadData(timeinfo, localPressure, onlineTemp, onlinePressure, onlineHumidity);
      
      delay(1000); 
    }
  }
}

// ==========================================
// DATA HANDLING (GITHUB)
// ==========================================
void uploadData(struct tm t, float locPres, float onTemp, float onPres, float onHum) {
  char filenameBase[32];
  snprintf(filenameBase, sizeof(filenameBase), "%04d-%02d-%02d.csv", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
  
  char dataLine[128];
  // Format: Date, Time, Local_Pressure, Online_Temp, Online_Pressure, Online_Humidity
  snprintf(dataLine, sizeof(dataLine), "%04d-%02d-%02d,%02d:%02d:%02d,%.2f,%.2f,%.2f,%.2f", 
           t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec, 
           locPres, onTemp, onPres, onHum);

  if (WiFi.status() == WL_CONNECTED) {
    pushToGitHub(String(filenameBase), String(dataLine));
  } else {
    Serial.println("WiFi disconnected, skipping GitHub upload.");
  }
}

void pushToGitHub(String filename, String newDataLine) {
  HTTPClient http;
  
  // Pushes to the Weather_Data folder
  String url = "https://api.github.com/repos/" + String(GITHUB_OWNER) + "/" + String(GITHUB_REPO) + "/contents/Weather_Data/" + filename;

  http.begin(secureClient, url);
  http.addHeader("Authorization", "Bearer " + String(GITHUB_TOKEN));
  http.addHeader("User-Agent", "ESP32-Weather-Station");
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
    fileContent = "Date,Time,BMP390_Pressure(hPa),Online_Temp(C),Online_Pressure(hPa),Online_Humidity(%)\n";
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
  http.addHeader("User-Agent", "ESP32-Weather-Station");
  http.addHeader("Accept", "application/vnd.github+json");
  http.addHeader("Content-Type", "application/json");

  JsonDocument putDoc;
  putDoc["message"] = "Auto-update: added weather data";
  putDoc["content"] = newEncoded;
  if (sha != "") {
    putDoc["sha"] = sha; 
  }

  String putPayload;
  serializeJson(putDoc, putPayload);

  int putCode = http.PUT(putPayload);
  if (putCode == HTTP_CODE_OK || putCode == HTTP_CODE_CREATED) {
    Serial.println("GitHub Push Success! Uploaded: " + newDataLine);
  } else {
    Serial.println("GitHub Push Failed: " + String(putCode));
  }
  http.end();
}
