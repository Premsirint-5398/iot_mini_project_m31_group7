/* ข้อมูล Blynk Device Info เดิมของคุณ */
#define BLYNK_TEMPLATE_ID           "TMPL6adS8MitV"
#define BLYNK_TEMPLATE_NAME         "Quickstart Template"
#define BLYNK_AUTH_TOKEN            "WQueDsHxxxBfv41AS8XyKQxK0zabPB4g"

#define BLYNK_PRINT Serial

#include <WiFi.h>
#include <WiFiClient.h>
#include <BlynkSimpleEsp32.h>
#include <Wire.h>
#include <U8g2lib.h>
#include <Adafruit_LSM6DS3.h>
#include "MAX30105.h"
#include "heartRate.h"
#include "spo2_algorithm.h"

// ตั้งค่า Wi-Fi ของคุณ
char ssid[] = "PSUWIT WIFI";
char pass[] = "";

// --- กำหนดขาอุปกรณ์ ESP32-C3 Super Mini ---
#define I2C_SDA 6
#define I2C_SCL 7
#define SOS_PIN 3

// --- ตั้งค่าบัฟเฟอร์สำหรับคำนวณ HR และ SpO2 ---
#define BUFFER_SIZE 100

// --- จอ 0.96" OLED (128x64, SSD1306, I2C) ---
U8G2_SSD1306_128X64_NONAME_F_HW_I2C u8g2(U8G2_R0, U8X8_PIN_NONE);
Adafruit_LSM6DS3 lsm6ds3;
MAX30105 particleSensor;
BlynkTimer timer;

uint32_t irBuffer[BUFFER_SIZE];
uint32_t redBuffer[BUFFER_SIZE];

int32_t spo2 = 0;
int8_t validSPO2 = 0;
int32_t heartRate = 0;
int8_t validHeartRate = 0;
int displayHR = 0;
int displaySpO2 = 0;

// --- ตัวแปรสำหรับ LSM6DS3 (นับก้าว & ตรวจจับหกล้ม) ---
int stepCount = 0;
bool isFall = false;
bool imuReady = false;
unsigned long lastStepTime = 0;

bool isSOS = false;
bool sensorReady = false;
bool bufferFilled = false;

// --- ตัวแปรจัดการหน้าจอ OLED ---
bool isScreenOn = true;
unsigned long screenTimer = 0;
const unsigned long SCREEN_TIMEOUT = 10000; // พักหน้าจออัตโนมัติใน 10 วินาที

unsigned long lastSerialPrint = 0;
unsigned long pressStart = 0;
bool isPressing = false;
bool sosToggledThisPress = false;

void wakeScreen() {
  isScreenOn = true;
  u8g2.setPowerSave(0);
  screenTimer = millis();
}

void checkScreenTimeout() {
  if (isScreenOn && !isSOS && !isFall && (millis() - screenTimer > SCREEN_TIMEOUT)) {
    isScreenOn = false;
    u8g2.setPowerSave(1);
  }
}

// --- รับคำสั่งปุ่ม Reset จากแอป Blynk (V6) ---
BLYNK_WRITE(V6) {
  int resetVal = param.asInt();
  if (resetVal == 1) {
    isSOS = false;
    isFall = false;
    Blynk.virtualWrite(V3, 0);
    Blynk.virtualWrite(V4, 0);
    Blynk.virtualWrite(V6, 0);
    wakeScreen();
    Serial.println("ALERT RESET FROM BLYNK");
  }
}

void scanI2C() {
  Serial.println("Scanning I2C bus...");
  int deviceCount = 0;

  for (uint8_t address = 1; address < 127; address++) {
    Wire.beginTransmission(address);
    uint8_t error = Wire.endTransmission();

    if (error == 0) {
      Serial.print("Found I2C device at 0x");
      if (address < 16) Serial.print("0");
      Serial.println(address, HEX);
      deviceCount++;
    }
  }

  if (deviceCount == 0) {
    Serial.println("No I2C devices found! Check SDA/SCL/VIN/GND.");
  }
}

void resetMeasurement() {
  displayHR = 0;
  displaySpO2 = 0;
  bufferFilled = false;
}

void sendDataToBlynk() {
  if (Blynk.connected()) {
    Blynk.virtualWrite(V0, displayHR);
    Blynk.virtualWrite(V1, displaySpO2);
    Blynk.virtualWrite(V2, stepCount);
    Blynk.virtualWrite(V3, isFall ? 1 : 0);
    Blynk.virtualWrite(V4, isSOS ? 1 : 0);
  }
}

void updateDisplay() {
  if (!isScreenOn) return;

  u8g2.clearBuffer();

  if (isSOS) {
    u8g2.setFont(u8g2_font_ncenB14_tr);
    u8g2.drawStr(18, 28, "!! SOS !!");
    u8g2.setFont(u8g2_font_7x13B_tf);
    u8g2.drawStr(24, 52, "HELP SENT");
  } else if (isFall) {
    u8g2.setFont(u8g2_font_ncenB14_tr);
    u8g2.drawStr(14, 28, "! FALL !");
    u8g2.setFont(u8g2_font_7x13B_tf);
    u8g2.drawStr(20, 52, "ALERT SENT");
  } else {
    u8g2.setFont(u8g2_font_6x10_tf);
    u8g2.drawStr(0, 10, "HEALTH MONITOR");
    u8g2.drawStr(92, 10, (WiFi.status() == WL_CONNECTED) ? "WiFi:ON" : "WiFi:--");
    u8g2.drawHLine(0, 13, 128);

    u8g2.setFont(u8g2_font_7x13B_tf);
    char buf1[24], buf2[24], buf3[24];
    sprintf(buf1, "HR   : %d bpm", displayHR);
    sprintf(buf2, "SpO2 : %d %%", displaySpO2);
    sprintf(buf3, "STEPS: %d", stepCount);

    u8g2.drawStr(0, 29, buf1);
    u8g2.drawStr(0, 45, buf2);
    u8g2.drawStr(0, 61, buf3);
  }

  u8g2.sendBuffer();
}

void setup() {
  Serial.begin(115200);
  delay(1000);

  Wire.begin(I2C_SDA, I2C_SCL);
  pinMode(SOS_PIN, INPUT_PULLUP);

  // 1. เริ่มต้นจอ 0.96" OLED (128x64)
  u8g2.begin();
  wakeScreen();
  u8g2.clearBuffer();
  u8g2.setFont(u8g2_font_7x13B_tf);
  u8g2.drawStr(18, 36, "Starting...");
  u8g2.sendBuffer();

  scanI2C();

  // 2. เริ่มต้นเซ็นเซอร์ LSM6DS3 (ลองทั้ง Address 0x6A และ 0x6B)
  if (!lsm6ds3.begin_I2C(0x6A, &Wire) && !lsm6ds3.begin_I2C(0x6B, &Wire)) {
    Serial.println("LSM6DS3 failed");
    imuReady = false;
  } else {
    lsm6ds3.setAccelRange(LSM6DS_ACCEL_RANGE_8_G);
    lsm6ds3.setGyroRange(LSM6DS_GYRO_RANGE_500_DPS);
    imuReady = true;
    Serial.println("LSM6DS3 initialized");
  }

  // 3. เริ่มต้นเซ็นเซอร์ MAX30102
  if (!particleSensor.begin(Wire, I2C_SPEED_FAST)) {
    Serial.println("MAX30102 failed");
    sensorReady = false;
  } else {
    byte ledBrightness = 60;
    byte sampleAverage = 4;
    byte ledMode = 2;
    byte sampleRate = 100;
    int pulseWidth = 411;
    int adcRange = 4096;

    particleSensor.setup(ledBrightness, sampleAverage, ledMode, sampleRate, pulseWidth, adcRange);
    sensorReady = true;
    Serial.println("MAX30102 initialized");
  }

  // 4. เชื่อมต่อ Wi-Fi และ Blynk
  WiFi.begin(ssid, pass);
  Blynk.config(BLYNK_AUTH_TOKEN);
  Blynk.connect(3000);

  timer.setInterval(2000L, sendDataToBlynk);
  timer.setInterval(500L, updateDisplay);

  Serial.println("System Ready");
}

void loop() {
  if (WiFi.status() == WL_CONNECTED) {
    Blynk.run();
  }
  timer.run();

  handleSOSButton();
  updateMotion();
  updateVitals();
  checkScreenTimeout();

  if (millis() - lastSerialPrint >= 2000) {
    lastSerialPrint = millis();
    printSerialData();
  }
}

void handleSOSButton() {
  int buttonState = digitalRead(SOS_PIN);

  if (buttonState == LOW) {
    if (!isPressing) {
      isPressing = true;
      pressStart = millis();
      sosToggledThisPress = false;
      wakeScreen();
    } else if (!sosToggledThisPress && (millis() - pressStart >= 2000)) {
      isSOS = !isSOS;
      if (!isSOS) isFall = false;
      sosToggledThisPress = true;
      wakeScreen();
      updateDisplay();
      Serial.println(isSOS ? "SOS ACTIVATED" : "ALERT CANCELLED");

      if (Blynk.connected()) {
        Blynk.virtualWrite(V4, isSOS ? 1 : 0);
        Blynk.virtualWrite(V3, isFall ? 1 : 0);
        if (isSOS) {
          Blynk.logEvent("sos_alert", "ฉุกเฉิน! ผู้สูงอายุกดปุ่ม SOS");
        }
      }
    }
  } else {
    isPressing = false;
    sosToggledThisPress = false;
  }
}

void updateMotion() {
  if (!imuReady) return;

  sensors_event_t accel, gyro, temp;
  lsm6ds3.getEvent(&accel, &gyro, &temp);

  float totalAccel = sqrt(
    sq(accel.acceleration.x) +
    sq(accel.acceleration.y) +
    sq(accel.acceleration.z)
  );

  if (totalAccel > 12.5 && totalAccel < 22.0 && (millis() - lastStepTime > 300)) {
    stepCount++;
    lastStepTime = millis();
  }

  if (totalAccel > 25.5 && !isFall) {
    isFall = true;
    wakeScreen();
    updateDisplay();
    Serial.println("FALL DETECTED!");

    if (Blynk.connected()) {
      Blynk.virtualWrite(V3, 1);
      Blynk.logEvent("fall_alert", "ฉุกเฉิน! ตรวจพบการหกล้มของผู้สูงอายุ");
    }
  }
}

void updateVitals() {
  if (!sensorReady) {
    displayHR = 0;
    displaySpO2 = 0;
    return;
  }

  long currentIR = particleSensor.getIR();
  if (currentIR < 50000) {
    resetMeasurement();
    return;
  }

  if (!bufferFilled) {
    for (byte i = 0; i < BUFFER_SIZE; i++) {
      while (!particleSensor.available()) {
        particleSensor.check();
        handleSOSButton();
      }
      redBuffer[i] = particleSensor.getRed();
      irBuffer[i] = particleSensor.getIR();
      particleSensor.nextSample();
    }

    maxim_heart_rate_and_oxygen_saturation(
      irBuffer, BUFFER_SIZE, redBuffer,
      &spo2, &validSPO2, &heartRate, &validHeartRate
    );
    bufferFilled = true;
  } else {
    for (byte i = 25; i < BUFFER_SIZE; i++) {
      redBuffer[i - 25] = redBuffer[i];
      irBuffer[i - 25] = irBuffer[i];
    }

    for (byte i = 75; i < BUFFER_SIZE; i++) {
      while (!particleSensor.available()) {
        particleSensor.check();
        handleSOSButton();
      }
      redBuffer[i] = particleSensor.getRed();
      irBuffer[i] = particleSensor.getIR();
      particleSensor.nextSample();
    }

    maxim_heart_rate_and_oxygen_saturation(
      irBuffer, BUFFER_SIZE, redBuffer,
      &spo2, &validSPO2, &heartRate, &validHeartRate
    );
  }

  if (validHeartRate && heartRate > 40 && heartRate < 200) {
    displayHR = heartRate;
  }
  if (validSPO2 && spo2 >= 70 && spo2 <= 100) {
    displaySpO2 = spo2;
  }
}

void printSerialData() {
  Serial.print("WiFi: ");
  Serial.print(WiFi.status() == WL_CONNECTED ? "OK" : "NO");
  Serial.print(" | HR: ");
  Serial.print(displayHR);
  Serial.print(" | SpO2: ");
  Serial.print(displaySpO2);
  Serial.print(" | Steps: ");
  Serial.print(stepCount);
  Serial.print(" | Fall: ");
  Serial.print(isFall ? "YES" : "NO");
  Serial.print(" | SOS: ");
  Serial.println(isSOS ? "YES" : "NO");
}
