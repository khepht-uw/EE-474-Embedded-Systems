// Filename: lab4part2_GPT_Luna.ino
// Author: Ephraim Tran & Benjamin Hoang & ChatGPT
// Date: 12/2/2026
// Description: 

// Version 1.0
// Author: Ephraim Tran & Benjamin Hoang
// Date: 12/2/2026
// Changes: 

/**
 * @file Lab4Part2_Debugged.ino
 * @brief Dual-core light monitor, anomaly alarm, LCD display, and prime task.
 *
 * Target: ESP32-S3, Arduino-ESP32 core 3.x
 * Required libraries: LiquidCrystal_I2C
 *
 * Core 0: Light detector (priority 3), LCD display (priority 1)
 * Core 1: Anomaly alarm (priority 2), prime calculation (priority 1)
 *
 * The assignment thresholds are raw 12-bit ADC counts (0..4095). A binary
 * semaphore protects the shared sensor snapshot. Separate task notifications
 * wake the LCD task, and an event queue reports each transition into anomaly.
 */

#include <Arduino.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <string.h>

// ---------------------------------------------------------------------------
// Hardware and configuration
// ---------------------------------------------------------------------------
#define LDR_PIN           4
#define LED_PIN           5
#define SDA_PIN           14
#define SCL_PIN           13
#define LCD_ADDRESS       0x27
#define LCD_COLUMNS       16
#define LCD_ROWS          2

#define WINDOW_SIZE       5
#define SMA_HIGH_THRESH   3800
#define SMA_LOW_THRESH    300
#define SAMPLE_PERIOD_MS  100

#define FLASH_COUNT       3
#define FLASH_ON_MS       200
#define FLASH_PAUSE_MS    2000

#define PRIME_LIMIT       5000
#define ANOMALY_QUEUE_LEN 8
#define TASK_STACK_BYTES  4096

LiquidCrystal_I2C lcd(LCD_ADDRESS, LCD_COLUMNS, LCD_ROWS);

// This binary semaphore is used as a short-duration lock for sharedData.
SemaphoreHandle_t sharedDataSemaphore = nullptr;
SemaphoreHandle_t serialSemaphore = nullptr;
QueueHandle_t anomalyQueue = nullptr;

TaskHandle_t lcdTaskHandle = nullptr;
TaskHandle_t anomalyAlarmHandle = nullptr;

struct LightSnapshot {
  int latestRaw;
  int smaRaw;
  uint32_t sampleNumber;
};

LightSnapshot sharedData = {0, 0, 0};

// ---------------------------------------------------------------------------
// Forward declarations
// ---------------------------------------------------------------------------
void lightDetectorTask(void *pvParameters);
void lcdTask(void *pvParameters);
void anomalyAlarmTask(void *pvParameters);
void primeCalculationTask(void *pvParameters);
bool isPrime(int n);

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------
static void fatalStop(const char *message) {
  Serial.println(message);
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(1000));
  }
}

static void printPaddedLcdLine(uint8_t row, const char *text) {
  char line[LCD_COLUMNS + 1];
  memset(line, ' ', LCD_COLUMNS);
  line[LCD_COLUMNS] = '\0';
  const size_t length = strnlen(text, LCD_COLUMNS);
  memcpy(line, text, length);
  lcd.setCursor(0, row);
  lcd.print(line);
}

static void logSample(const char *tag, int first, int second) {
  if (serialSemaphore != nullptr &&
      xSemaphoreTake(serialSemaphore, portMAX_DELAY) == pdTRUE) {
    Serial.printf("%s Light=%d SMA=%d\n", tag, first, second);
    xSemaphoreGive(serialSemaphore);
  }
}

static void runFlashSequence() {
  for (int flash = 0; flash < FLASH_COUNT; ++flash) {
    digitalWrite(LED_PIN, HIGH);
    vTaskDelay(pdMS_TO_TICKS(FLASH_ON_MS));
    digitalWrite(LED_PIN, LOW);

    // The 2-second pause is specifically between flashes, not after the last.
    if (flash + 1 < FLASH_COUNT) {
      vTaskDelay(pdMS_TO_TICKS(FLASH_PAUSE_MS));
    }
  }
}

// ---------------------------------------------------------------------------
// Setup
// ---------------------------------------------------------------------------
void setup() {
  Serial.begin(115200);
  delay(300);

  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);
  Wire.begin(SDA_PIN, SCL_PIN);
  lcd.init();
  lcd.backlight();
  printPaddedLcdLine(0, "Light Monitor");
  printPaddedLcdLine(1, "Starting...");

  analogReadResolution(12);
  analogSetPinAttenuation(LDR_PIN, ADC_11db);

  sharedDataSemaphore = xSemaphoreCreateBinary();
  serialSemaphore = xSemaphoreCreateMutex();
  anomalyQueue = xQueueCreate(ANOMALY_QUEUE_LEN, sizeof(int));
  if (sharedDataSemaphore == nullptr || serialSemaphore == nullptr ||
      anomalyQueue == nullptr) {
    fatalStop("ERROR: Failed to create synchronization objects");
  }
  // Binary semaphores start empty; seed it once so it can act as a lock.
  xSemaphoreGive(sharedDataSemaphore);

  // Start consumers first so their handles exist before the detector publishes.
  if (xTaskCreatePinnedToCore(lcdTask, "LCDTask", TASK_STACK_BYTES, nullptr,
                              1, &lcdTaskHandle, 0) != pdPASS) {
    fatalStop("ERROR: Could not create LCD task");
  }
  if (xTaskCreatePinnedToCore(anomalyAlarmTask, "AnomalyAlarm",
                              TASK_STACK_BYTES, nullptr, 2,
                              &anomalyAlarmHandle, 1) != pdPASS) {
    fatalStop("ERROR: Could not create anomaly alarm task");
  }
  if (xTaskCreatePinnedToCore(primeCalculationTask, "PrimeCalc",
                              TASK_STACK_BYTES, nullptr, 1, nullptr, 1) != pdPASS) {
    fatalStop("ERROR: Could not create prime calculation task");
  }
  if (xTaskCreatePinnedToCore(lightDetectorTask, "LightDetector",
                              TASK_STACK_BYTES, nullptr, 3, nullptr, 0) != pdPASS) {
    fatalStop("ERROR: Could not create light detector task");
  }
}

void loop() {
  // All application work is performed by FreeRTOS tasks.
  vTaskDelay(portMAX_DELAY);
}

// ---------------------------------------------------------------------------
// Core 0: sensor sampling, moving average, and publication
// ---------------------------------------------------------------------------
void lightDetectorTask(void *pvParameters) {
  (void)pvParameters;
  int readings[WINDOW_SIZE] = {0};
  int nextIndex = 0;
  int sampleCount = 0;
  int64_t runningTotal = 0;
  bool wasAnomalous = false;
  TickType_t lastWakeTime = xTaskGetTickCount();
  uint32_t sampleNumber = 0;

  for (;;) {
    const int reading = analogRead(LDR_PIN);  // Raw ADC counts: 0..4095

    runningTotal -= readings[nextIndex];
    readings[nextIndex] = reading;
    runningTotal += reading;
    nextIndex = (nextIndex + 1) % WINDOW_SIZE;
    if (sampleCount < WINDOW_SIZE) {
      ++sampleCount;
    }

    const int sma = static_cast<int>(runningTotal / sampleCount);
    ++sampleNumber;

    if (xSemaphoreTake(sharedDataSemaphore, portMAX_DELAY) == pdTRUE) {
      sharedData.latestRaw = reading;
      sharedData.smaRaw = sma;
      sharedData.sampleNumber = sampleNumber;
      xSemaphoreGive(sharedDataSemaphore);
    }

    // A task notification wakes the display independently of the alarm queue.
    xTaskNotifyGive(lcdTaskHandle);

    const bool isAnomalous = (sma > SMA_HIGH_THRESH || sma < SMA_LOW_THRESH);
    if (isAnomalous && !wasAnomalous) {
      // Queue one alarm event per transition into the out-of-range state.
      // Do not block the 100 ms sampling loop if the alarm queue is full.
      if (xQueueSend(anomalyQueue, &sma, 0) != pdPASS) {
        if (xSemaphoreTake(serialSemaphore, portMAX_DELAY) == pdTRUE) {
          Serial.println("[WARN] Alarm event queue full; event was dropped");
          xSemaphoreGive(serialSemaphore);
        }
      }
    }
    wasAnomalous = isAnomalous;

    vTaskDelayUntil(&lastWakeTime, pdMS_TO_TICKS(SAMPLE_PERIOD_MS));
  }
}

// ---------------------------------------------------------------------------
// Core 0: LCD display, awakened by each new sensor sample
// ---------------------------------------------------------------------------
void lcdTask(void *pvParameters) {
  (void)pvParameters;
  int previousLight = -1;
  int previousSma = -1;
  char line[LCD_COLUMNS + 1];

  for (;;) {
    // Notifications may coalesce while the LCD is being updated; the task
    // reads and displays the newest snapshot after waking.
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

    LightSnapshot snapshot;
    if (xSemaphoreTake(sharedDataSemaphore, portMAX_DELAY) != pdTRUE) {
      continue;
    }
    snapshot = sharedData;
    xSemaphoreGive(sharedDataSemaphore);

    if (snapshot.sampleNumber == 0 ||
        (snapshot.latestRaw == previousLight && snapshot.smaRaw == previousSma)) {
      continue;
    }

    snprintf(line, sizeof(line), "Light: %d", snapshot.latestRaw);
    printPaddedLcdLine(0, line);
    snprintf(line, sizeof(line), "SMA: %d", snapshot.smaRaw);
    printPaddedLcdLine(1, line);
    logSample("[LCD]", snapshot.latestRaw, snapshot.smaRaw);

    previousLight = snapshot.latestRaw;
    previousSma = snapshot.smaRaw;
  }
}

// ---------------------------------------------------------------------------
// Core 1: consume anomaly events and flash the LED
// ---------------------------------------------------------------------------
void anomalyAlarmTask(void *pvParameters) {
  (void)pvParameters;
  int eventSma = 0;

  for (;;) {
    if (xQueueReceive(anomalyQueue, &eventSma, portMAX_DELAY) == pdPASS) {
      // The queue preserves each transition event; use the shared-data
      // semaphore as well when the alarm reads the current sensor snapshot.
      LightSnapshot snapshot;
      if (xSemaphoreTake(sharedDataSemaphore, portMAX_DELAY) == pdTRUE) {
        snapshot = sharedData;
        xSemaphoreGive(sharedDataSemaphore);
      } else {
        continue;
      }

      if (xSemaphoreTake(serialSemaphore, portMAX_DELAY) == pdTRUE) {
        Serial.printf("[ALARM] Anomaly event SMA=%d; current Light=%d SMA=%d\n",
                      eventSma, snapshot.latestRaw, snapshot.smaRaw);
        xSemaphoreGive(serialSemaphore);
      }
      runFlashSequence();
    }
  }
}

// ---------------------------------------------------------------------------
// Core 1: background prime calculation
// ---------------------------------------------------------------------------
void primeCalculationTask(void *pvParameters) {
  (void)pvParameters;
  int count = 0;

  for (int number = 2; number <= PRIME_LIMIT; ++number) {
    if (isPrime(number)) {
      if (xSemaphoreTake(serialSemaphore, portMAX_DELAY) == pdTRUE) {
        Serial.printf("[PRIME] %d\n", number);
        xSemaphoreGive(serialSemaphore);
      }
      ++count;
    }
    // Yield periodically so this background task does not monopolize Core 1.
    if ((number & 0x3F) == 0) {
      vTaskDelay(1);
    }
  }

  if (xSemaphoreTake(serialSemaphore, portMAX_DELAY) == pdTRUE) {
    Serial.printf("[PRIME] Done: %d primes found through %d.\n",
                  count, PRIME_LIMIT);
    xSemaphoreGive(serialSemaphore);
  }
  vTaskDelete(nullptr);
}

bool isPrime(int n) {
  if (n < 2) {
    return false;
  }
  if ((n % 2) == 0) {
    return n == 2;
  }
  for (int divisor = 3; divisor <= n / divisor; divisor += 2) {
    if ((n % divisor) == 0) {
      return false;
    }
  }
  return true;
}
