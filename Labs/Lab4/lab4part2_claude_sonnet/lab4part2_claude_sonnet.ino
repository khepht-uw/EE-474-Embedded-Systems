// Filename: lab4part2.ino
// Author: Ephraim Tran & Benjamin Hoang
// Date: 12/1/2026
// Description: 

// Version 1.1
// Author: Ephraim Tran & Benjamin Hoang
// Date: 12/1/2026
// Changes: Added debugging println in setup for testing, adjusted wiring definitions

/**
 * @file Lab4Part2_Fixed.ino
 * @brief Dual-Core Light Sensor and Anomaly Detection System using FreeRTOS.
 *
 *   - Core 0: Light Detector task and LCD Display task
 *   - Core 1: Anomaly Alarm task and Prime Calculation task
 *
 * A binary semaphore guards the shared light data (lightLevel, smaValue)
 * between the detector, display, and alarm tasks. The alarm uses a hardware
 * timer to time the pause between flashes and LEDC to drive the LED.
 *
 * Hardware:
 *   - Photoresistor + 10k resistor voltage divider on LDR_PIN
 *   - LED (with 220 ohm resistor) on LED_PIN
 *   - 16x2 I2C LCD (address 0x27)
 *
 * Target: ESP32-S3, Arduino-ESP32 core 3.x
 */

#include <Arduino.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>

// ---------------------------------------------------------------------------
// Pin and configuration definitions (match these to Figure 3!)
// ---------------------------------------------------------------------------
#define LDR_PIN           4        ///< ADC1_CH3 on the ESP32-S3
#define LED_PIN           5        ///< Anomaly LED output
#define SDA_PIN           14        ///< I2C SDA (change to match your wiring)
#define SCL_PIN           13        ///< I2C SCL (change to match your wiring)

#define LEDC_FREQ_HZ      5000     ///< LEDC PWM frequency
#define LEDC_RES_BITS     8        ///< LEDC resolution (duty 0-255)
#define LED_ON_DUTY       255      ///< Full brightness

#define WINDOW_SIZE       5        ///< Simple moving average window size
#define SMA_HIGH_THRESH   3800     ///< Upper anomaly threshold (raw ADC counts)
#define SMA_LOW_THRESH    300      ///< Lower anomaly threshold (raw ADC counts)
#define SAMPLE_PERIOD_MS  100      ///< Light sampling period

#define FLASH_COUNT       3        ///< Number of LED flashes per anomaly
#define FLASH_ON_MS       200      ///< LED on-time for each flash
#define FLASH_PAUSE_MS    2000     ///< Pause between flashes
#define TIMER_FREQ_HZ     10000    ///< Flash timer tick rate (10 kHz)

#define PRIME_LIMIT       5000     ///< Upper limit for prime calculation

// ---------------------------------------------------------------------------
// Global objects and shared data
// ---------------------------------------------------------------------------
LiquidCrystal_I2C lcd(0x27, 16, 2);

SemaphoreHandle_t lightSemaphore = NULL;   ///< Guards lightLevel, smaValue, dataValid
hw_timer_t *flashTimer = NULL;             ///< Paces the pause between flashes

volatile int lightLevel = 0;               ///< Most recent raw light reading (0-4095)
volatile int smaValue   = 0;               ///< Current simple moving average
volatile bool dataValid = false;           ///< True once the first sample is in

TaskHandle_t lightDetectorHandle = NULL;
TaskHandle_t lcdTaskHandle       = NULL;
TaskHandle_t anomalyAlarmHandle  = NULL;
TaskHandle_t primeTaskHandle     = NULL;

void lightDetectorTask(void *pvParameters);
void lcdTask(void *pvParameters);
void anomalyAlarmTask(void *pvParameters);
void primeCalculationTask(void *pvParameters);
bool isPrime(int n);

/**
 * @brief Flash timer ISR. Notifies the alarm task that the pause has elapsed.
 */
void ARDUINO_ISR_ATTR onFlashTimer() {
  BaseType_t higherPriorityTaskWoken = pdFALSE;
  vTaskNotifyGiveFromISR(anomalyAlarmHandle, &higherPriorityTaskWoken);
  portYIELD_FROM_ISR(higherPriorityTaskWoken);
}

/**
 * @brief Initializes peripherals, the semaphore, the flash timer, and tasks.
 */
void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("Serial begin!"); //Added tester

  // LCD
  Wire.begin(SDA_PIN, SCL_PIN);
  lcd.init();
  lcd.backlight();
  lcd.setCursor(0, 0);
  lcd.print("Light Monitor");

  // Light sensor: 12-bit raw counts, 11 dB attenuation for the full range
  analogReadResolution(12);
  analogSetPinAttenuation(LDR_PIN, ADC_11db);

  // Alarm LED via LEDC (core 3.x pin-based API)
  ledcAttach(LED_PIN, LEDC_FREQ_HZ, LEDC_RES_BITS);
  ledcWrite(LED_PIN, 0);

  // Binary semaphores are created empty; give once so the first take succeeds
  lightSemaphore = xSemaphoreCreateBinary();
  if (lightSemaphore == NULL) {
    Serial.println("Failed to create semaphore!");
    while (true) { delay(1000); }
  }
  xSemaphoreGive(lightSemaphore);

  // Flash timer: alarm value is in TICKS (20000 ticks at 10 kHz = 2 s)
  flashTimer = timerBegin(TIMER_FREQ_HZ);
  timerAttachInterrupt(flashTimer, &onFlashTimer);
  timerAlarm(flashTimer, (uint64_t)FLASH_PAUSE_MS * TIMER_FREQ_HZ / 1000, true, 0);
  timerStop(flashTimer);

  // Core 0 tasks
  xTaskCreatePinnedToCore(lightDetectorTask, "LightDetector", 4096, NULL, 3,
                          &lightDetectorHandle, 0);
  xTaskCreatePinnedToCore(lcdTask, "LCDTask", 4096, NULL, 1,
                          &lcdTaskHandle, 0);

  // Core 1 tasks (alarm must exist before the timer can notify it)
  xTaskCreatePinnedToCore(anomalyAlarmTask, "AnomalyAlarm", 4096, NULL, 2,
                          &anomalyAlarmHandle, 1);
  xTaskCreatePinnedToCore(primeCalculationTask, "PrimeCalc", 4096, NULL, 1,
                          &primeTaskHandle, 1);
}

/**
 * @brief Empty loop; all work is performed by FreeRTOS tasks.
 */
void loop() {
  vTaskDelay(portMAX_DELAY);
}

/**
 * @brief Reads the photoresistor and maintains a simple moving average.
 *
 * Runs on Core 0. Each sample is added to a circular buffer while holding
 * the semaphore, which protects the shared data.
 */
void lightDetectorTask(void *pvParameters) {
  int readings[WINDOW_SIZE] = {0};
  int readIndex = 0;
  int sampleCount = 0;
  long total = 0;

  for (;;) {
    int reading = analogRead(LDR_PIN);   // raw 0-4095, matches the thresholds

    if (xSemaphoreTake(lightSemaphore, portMAX_DELAY) == pdTRUE) {
      total -= readings[readIndex];
      readings[readIndex] = reading;
      total += reading;
      readIndex = (readIndex + 1) % WINDOW_SIZE;
      if (sampleCount < WINDOW_SIZE) {
        sampleCount++;
      }

      lightLevel = reading;
      smaValue = total / sampleCount;    // average over samples collected so far
      dataValid = true;

      xSemaphoreGive(lightSemaphore);
    }

    vTaskDelay(pdMS_TO_TICKS(SAMPLE_PERIOD_MS));
  }
}

/**
 * @brief Displays the light level and SMA on the LCD only when they change.
 *
 * Runs on Core 0. Copies the shared data under the semaphore, then updates
 * the LCD outside the critical section.
 */
void lcdTask(void *pvParameters) {
  int prevLight = -1;
  int prevSMA = -1;
  char line[17];

  for (;;) {
    int light = 0;
    int sma = 0;
    bool valid = false;

    if (xSemaphoreTake(lightSemaphore, portMAX_DELAY) == pdTRUE) {
      light = lightLevel;
      sma = smaValue;
      valid = dataValid;
      xSemaphoreGive(lightSemaphore);
    }

    if (valid && (light != prevLight || sma != prevSMA)) {
      snprintf(line, sizeof(line), "Light: %-9d", light);
      lcd.setCursor(0, 0);
      lcd.print(line);
      snprintf(line, sizeof(line), "SMA:   %-9d", sma);
      lcd.setCursor(0, 1);
      lcd.print(line);

      Serial.printf("[LCD] Light=%d SMA=%d\n", light, sma);
      prevLight = light;
      prevSMA = sma;
    }

    vTaskDelay(pdMS_TO_TICKS(SAMPLE_PERIOD_MS));   // yield so IDLE0 can run
  }
}

/**
 * @brief Flashes the LED FLASH_COUNT times, using the hardware timer to time
 *        the pause between flashes (measured from LED-off to next LED-on).
 */
static void runFlashSequence() {
  for (int i = 0; i < FLASH_COUNT; i++) {
    ledcWrite(LED_PIN, LED_ON_DUTY);
    vTaskDelay(pdMS_TO_TICKS(FLASH_ON_MS));
    ledcWrite(LED_PIN, 0);

    if (i < FLASH_COUNT - 1) {
      ulTaskNotifyTake(pdTRUE, 0);   // discard stale notifications
      timerRestart(flashTimer);      // pause starts now, at LED-off
      timerStart(flashTimer);
      // Wait for the timer ISR; timeout guards against a missed notification
      ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(FLASH_PAUSE_MS + 500));
      timerStop(flashTimer);
    }
  }
}

/**
 * @brief Monitors the SMA and runs the flash sequence on an anomaly.
 *
 * Runs on Core 1. Triggers once per anomaly event (on the transition into
 * an anomalous state), and releases the semaphore before flashing so the
 * alarm never blocks the detector or display.
 */
void anomalyAlarmTask(void *pvParameters) {
  bool wasAnomalous = false;

  for (;;) {
    int sma = 0;
    bool valid = false;

    if (xSemaphoreTake(lightSemaphore, portMAX_DELAY) == pdTRUE) {
      sma = smaValue;
      valid = dataValid;
      xSemaphoreGive(lightSemaphore);
    }

    bool anomalous = valid && (sma > SMA_HIGH_THRESH || sma < SMA_LOW_THRESH);

    if (anomalous && !wasAnomalous) {
      Serial.printf("[ALARM] Anomaly detected! SMA=%d\n", sma);
      runFlashSequence();
    }
    wasAnomalous = anomalous;

    vTaskDelay(pdMS_TO_TICKS(SAMPLE_PERIOD_MS));
  }
}

/**
 * @brief Computes and prints all primes from 2 to PRIME_LIMIT, then exits.
 *
 * Runs on Core 1 as a background computation.
 */
void primeCalculationTask(void *pvParameters) {
  int count = 0;
  for (int n = 2; n <= PRIME_LIMIT; n++) {
    if (isPrime(n)) {
      Serial.printf("[PRIME] %d\n", n);
      count++;
      vTaskDelay(1);   // yield so the watchdog and lower-priority tasks run
    }
  }
  Serial.printf("[PRIME] Done: %d primes found.\n", count);   // expect 669
  vTaskDelete(NULL);
}

/**
 * @brief Checks whether a number is prime using trial division.
 * @param n The number to test.
 * @return true if n is prime, false otherwise.
 */
bool isPrime(int n) {
  if (n < 2) return false;
  if (n % 2 == 0) return n == 2;
  for (int i = 3; i * i <= n; i += 2) {
    if (n % i == 0) return false;
  }
  return true;
}