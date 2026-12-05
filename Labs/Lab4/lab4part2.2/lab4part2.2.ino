// Filename: lab4part2.2.ino
// Author: Ephraim Tran & Benjamin Hoang
// Date: 12/2/2026
// Description: This program implements a light monitoring
// system using FreeRTOS on an ESP32. It creates four
// tasks: one to detect light levels, one to display the
// light levels on an LCD, one to trigger an alarm for
// anomalies, and one to calculate prime numbers. The
// system uses semaphores for synchronization and ensures
// that each task operates efficiently without blocking
// others on dual cores.

// Version 1.0
// Author: Ephraim Tran & Benjamin Hoang
// Date: 12/2/2026
// Changes: 

// INCLUDES
#include <Arduino.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>

// DEFINES
#define LED_PIN   5
#define SDA_PIN   14
#define SCL_PIN   13
#define LCD_ADDR  0x27
#define LCD_COLS  16
#define LCD_ROWS  2
#define LDR_PIN   4

// GLOBALS
static constexpr uint32_t SAMPLE_PERIOD_MS = 500;
static constexpr uint32_t ALARM_FLASH_MS = 250;
static constexpr uint32_t ALARM_GAP_MS = 2000;
static constexpr uint16_t ANOMALY_HIGH = 3800;
static constexpr uint16_t ANOMALY_LOW = 300;
static constexpr uint32_t PRIME_LIMIT = 5000;

LiquidCrystal_I2C lcd(LCD_ADDR, LCD_COLS, LCD_ROWS);

// Shared sensor data. Access both values only while holding lightDataMutex.
static uint16_t latestLightReading = 0;
static uint16_t latestSMA = 0;
static SemaphoreHandle_t lightDataMutex = nullptr;

// Each consumer has its own event semaphore so the detector can wake both.
static SemaphoreHandle_t displayDataReady = nullptr;
static SemaphoreHandle_t alarmDataReady = nullptr;
static SemaphoreHandle_t serialMutex = nullptr;

// Name: lightDetectorTask
// Description: Detect light levels using an LDR, compute a
// simple moving average (SMA), and notify other tasks
//when new data is available
// Parameters: void *arg - pointer to arguments passed to the task (not used in this case)
// Returns: nothing (void)
void lightDetectorTask(void *arg) {
  uint16_t readings[5] = {0, 0, 0, 0, 0};
  uint8_t nextIndex = 0;
  bool firstReading = true;
  TickType_t lastWakeTime = xTaskGetTickCount();

  for (;;) {
    const uint16_t reading = static_cast<uint16_t>(analogRead(LDR_PIN));

    // Seed the window with real sensor data instead of averaging startup zeros.
    if (firstReading) {
      for (uint8_t i = 0; i < 5; ++i) readings[i] = reading;
      firstReading = false;
    }

    readings[nextIndex] = reading;
    nextIndex = (nextIndex + 1) % 5;

    uint32_t sum = 0;
    for (uint8_t i = 0; i < 5; ++i) sum += readings[i];
    const uint16_t average = static_cast<uint16_t>(sum / 5);

    if (xSemaphoreTake(lightDataMutex, portMAX_DELAY) == pdTRUE) {
      latestLightReading = reading;
      latestSMA = average;
      xSemaphoreGive(lightDataMutex);

      // Separate binary semaphores notify both interested tasks.
      xSemaphoreGive(displayDataReady);
      xSemaphoreGive(alarmDataReady);
    }

    vTaskDelayUntil(&lastWakeTime, pdMS_TO_TICKS(SAMPLE_PERIOD_MS));
  }
}

// Name: lightLevelDisplayTask
// Description: Display the latest light level and SMA on an
// LCD, and log to Serial
// Parameters: void *arg - pointer to arguments passed to the task (not used in this case)
// Returns: nothing (void)
void lightLevelDisplayTask(void *arg) {
  uint16_t lastDisplayedLight = UINT16_MAX;
  uint16_t lastDisplayedSMA = UINT16_MAX;

  for (;;) {
    if (xSemaphoreTake(displayDataReady, portMAX_DELAY) != pdTRUE) continue;

    uint16_t light;
    uint16_t sma;
    if (xSemaphoreTake(lightDataMutex, portMAX_DELAY) != pdTRUE) continue;
    light = latestLightReading;
    sma = latestSMA;
    xSemaphoreGive(lightDataMutex);

    // Update the LCD and log only when at least one displayed value changes.
    if (light == lastDisplayedLight && sma == lastDisplayedSMA) continue;
    lastDisplayedLight = light;
    lastDisplayedSMA = sma;

    lcd.setCursor(0, 0);
    lcd.print("Light: ");
    lcd.print(light);
    lcd.print("      "); // overwrite any leftover characters

    lcd.setCursor(0, 1);
    lcd.print("SMA: ");
    lcd.print(sma);
    lcd.print("       ");

    if (xSemaphoreTake(serialMutex, portMAX_DELAY) == pdTRUE) {
      Serial.print("Light: ");
      Serial.print(light);
      Serial.print(" | SMA: ");
      Serial.println(sma);
      xSemaphoreGive(serialMutex);
    }
  }
}
  
// Name: anomalyAlarmTask
// Description: Monitor the SMA for anomalies and trigger an alarm if detected
// Parameters: void *arg - pointer to arguments passed to the task (not used in this case)
// Returns: nothing (void)
void anomalyAlarmTask(void *arg) {
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);

  for (;;) {
    if (xSemaphoreTake(alarmDataReady, portMAX_DELAY) != pdTRUE) continue;

    uint16_t sma;
    if (xSemaphoreTake(lightDataMutex, portMAX_DELAY) != pdTRUE) continue;
    sma = latestSMA;
    xSemaphoreGive(lightDataMutex);

    if (sma > ANOMALY_HIGH || sma < ANOMALY_LOW) {
      if (xSemaphoreTake(serialMutex, portMAX_DELAY) == pdTRUE) {
        Serial.print("Anomaly detected; SMA = ");
        Serial.println(sma);
        xSemaphoreGive(serialMutex);
      }

      for (uint8_t flash = 0; flash < 3; ++flash) {
        digitalWrite(LED_PIN, HIGH);
        vTaskDelay(pdMS_TO_TICKS(ALARM_FLASH_MS));
        digitalWrite(LED_PIN, LOW);
        if (flash < 2) vTaskDelay(pdMS_TO_TICKS(ALARM_GAP_MS));
      }
    }
  }
}

static bool isPrime(uint32_t number) {
  if (number < 2) return false;
  if ((number % 2) == 0) return number == 2;

  for (uint32_t divisor = 3; divisor <= number / divisor; divisor += 2) {
    if ((number % divisor) == 0) return false;
  }
  return true;
}

// Name: primeCalculationTask
// Description: Calculate prime numbers up to a limit and log them to Serial
// Parameters: void *arg - pointer to arguments passed to the task (not used in this case)
// Returns: nothing (void)
void primeCalculationTask(void *arg) {
  for (uint32_t number = 2; number <= PRIME_LIMIT; ++number) {
    if (isPrime(number)) {
      if (xSemaphoreTake(serialMutex, portMAX_DELAY) == pdTRUE) {
        Serial.print("Prime: ");
        Serial.println(number);
        xSemaphoreGive(serialMutex);
      }
    }

    // This is low-priority background work; yield so other tasks can run.
    taskYIELD();
  }

  vTaskDelete(nullptr);
}

void setup() {
  Serial.begin(115200);
  analogReadResolution(12); // ESP32-S3 ADC readings are 0-4095
  pinMode(LDR_PIN, INPUT);
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);

  Wire.begin(SDA_PIN, SCL_PIN);
  lcd.init();
  lcd.backlight();
  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print("Light monitor");

  lightDataMutex = xSemaphoreCreateMutex();
  serialMutex = xSemaphoreCreateMutex();
  displayDataReady = xSemaphoreCreateBinary();
  alarmDataReady = xSemaphoreCreateBinary();

  if (lightDataMutex == nullptr || serialMutex == nullptr ||
      displayDataReady == nullptr || alarmDataReady == nullptr) {
    Serial.println("ERROR: Failed to create FreeRTOS synchronization objects.");
    while (true) delay(1000);
  }

  // Detector and LCD display run on Core 0; alarm and prime work on Core 1.
  const BaseType_t detectorCreated = xTaskCreatePinnedToCore(
      lightDetectorTask, "LightDetector", 4096, nullptr, 3, nullptr, 0);
  const BaseType_t displayCreated = xTaskCreatePinnedToCore(
      lightLevelDisplayTask, "LightDisplay", 4096, nullptr, 2, nullptr, 0);
  const BaseType_t alarmCreated = xTaskCreatePinnedToCore(
      anomalyAlarmTask, "AnomalyAlarm", 4096, nullptr, 3, nullptr, 1);
  const BaseType_t primeCreated = xTaskCreatePinnedToCore(
      primeCalculationTask, "PrimeCalc", 4096, nullptr, 1, nullptr, 1);

  if (detectorCreated != pdPASS || displayCreated != pdPASS ||
      alarmCreated != pdPASS || primeCreated != pdPASS) {
    Serial.println("ERROR: Failed to create one or more FreeRTOS tasks.");
    while (true) delay(1000);
  }
}

void loop() {
  // All work is performed by the pinned FreeRTOS tasks.
  vTaskDelay(portMAX_DELAY);
}
