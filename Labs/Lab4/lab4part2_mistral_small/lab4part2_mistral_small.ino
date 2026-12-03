/**
 * @file Lab4Part2_AIdraft.ino
 * @brief Dual-Core Light Sensor and Anomaly Detection System using FreeRTOS.
 *
 * Implements a real-time light monitoring system on the ESP32-S3 that uses
 * both cores:
 *   - Core 0: Light Detector task and LCD Display task
 *   - Core 1: Anomaly Alarm task and Prime Calculation task
 *
 * A binary semaphore synchronizes access to the shared light data between
 * the detector, display, and alarm tasks. The alarm uses a hardware timer
 * to pace the pause between LED flashes and LEDC to drive the LED.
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
// Pin and configuration definitions
// ---------------------------------------------------------------------------
#define LDR_PIN           4        ///< ADC1_CH3 on the ESP32-S3
#define LED_PIN           5        ///< Anomaly LED output

#define LEDC_FREQ_HZ      5000     ///< LEDC PWM frequency
#define LEDC_RES_BITS     8        ///< LEDC resolution (duty 0-255)
#define LED_ON_DUTY       255      ///< Full brightness

#define WINDOW_SIZE       5        ///< Simple moving average window size
#define SMA_HIGH_THRESH   3800     ///< Upper anomaly threshold
#define SMA_LOW_THRESH    300      ///< Lower anomaly threshold
#define SAMPLE_PERIOD_MS  100      ///< Light sampling period

#define FLASH_COUNT       3        ///< Number of LED flashes per anomaly
#define FLASH_ON_MS       200      ///< LED on-time for each flash
#define FLASH_PAUSE_MS    2000     ///< Pause between flashes
#define TIMER_FREQ_HZ     10000    ///< Flash timer tick rate (10 kHz, 0.1 ms resolution)

#define PRIME_LIMIT       5000     ///< Upper limit for prime calculation

// ---------------------------------------------------------------------------
// Global objects and shared data
// ---------------------------------------------------------------------------
LiquidCrystal_I2C lcd(0x27, 16, 2);

SemaphoreHandle_t lightSemaphore = NULL;   ///< Protects lightLevel and smaValue
hw_timer_t *flashTimer = NULL;             ///< Paces the pause between flashes

volatile int lightLevel = 0;               ///< Most recent light reading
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
  Serial.println("Timer ISR triggered");
}

/**
 * @brief Initializes peripherals, the semaphore, the flash timer, and tasks.
 */
void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("Serial begin");

  // Initialize I2C
  Wire.begin(14, 13);  // SDA, SCL pins
  Serial.println("I2C initialized");

  // LCD
  lcd.init();
  lcd.backlight();
  lcd.setCursor(0, 0);
  lcd.print("Light Monitor");
  Serial.println("LCD initialized");

  // Light sensor: 11 dB attenuation for the full input range
  analogSetPinAttenuation(LDR_PIN, ADC_11db);
  Serial.println("Light sensor initialized");

  // Alarm LED via LEDC (core 3.x pin-based API)
  ledcAttach(LED_PIN, LEDC_FREQ_HZ, LEDC_RES_BITS);
  ledcWrite(LED_PIN, 0);
  Serial.println("LED initialized");

  // Binary semaphores are created empty; give once so the first take succeeds
  lightSemaphore = xSemaphoreCreateBinary();
  if (lightSemaphore == NULL) {
    Serial.println("Failed to create semaphore!");
    while (true) { delay(1000); }
  }
  xSemaphoreGive(lightSemaphore);
  Serial.println("Semaphore initialized");

  // Flash timer: configured now, started only during an alarm sequence
  flashTimer = timerBegin(TIMER_FREQ_HZ);  // Timer frequency
  timerAttachInterrupt(flashTimer, &onFlashTimer);
  timerAlarm(flashTimer, FLASH_PAUSE_MS * 1000, true, 0);
  timerStop(flashTimer);
  Serial.println("Flash timer initialized");

  // Core 0 tasks
  xTaskCreatePinnedToCore(lightDetectorTask, "LightDetector", 4096, NULL, 3,
                          &lightDetectorHandle, 0);
  xTaskCreatePinnedToCore(lcdTask, "LCDTask", 4096, NULL, 1,
                          &lcdTaskHandle, 0);
  Serial.println("Core 0 tasks created");

  // Core 1 tasks
  xTaskCreatePinnedToCore(anomalyAlarmTask, "AnomalyAlarm", 4096, NULL, 2,
                          &anomalyAlarmHandle, 1);
  xTaskCreatePinnedToCore(primeCalculationTask, "PrimeCalc", 4096, NULL, 1,
                          &primeTaskHandle, 1);
  Serial.println("Core 1 tasks created");
}

/**
 * @brief Empty loop; all work is performed by FreeRTOS tasks.
 */
void loop() {}

/**
 * @brief Reads the photoresistor and maintains a simple moving average.
 *
 * Runs on Core 0. Each sample is added to a circular buffer under the
 * semaphore; the semaphore is then given to signal that new data is ready.
 */
void lightDetectorTask(void *pvParameters) {
  int readings[WINDOW_SIZE] = {0};
  int readIndex = 0;
  int sampleCount = 0;
  long total = 0;

  for (;;) {
    // analogReadMilliVolts() applies the factory eFuse calibration, giving
    // more consistent readings across ESP32-S3 boards than raw analogRead().
    int reading = analogReadMilliVolts(LDR_PIN);

    if (xSemaphoreTake(lightSemaphore, portMAX_DELAY) == pdTRUE) {
      total -= readings[readIndex];
      readings[readIndex] = reading;
      total += reading;
      readIndex = (readIndex + 1) % WINDOW_SIZE;
      if (sampleCount < WINDOW_SIZE) {
        sampleCount++;
      }

      lightLevel = reading;
      smaValue = total / sampleCount;   // average over the samples collected so far
      dataValid = true;

      xSemaphoreGive(lightSemaphore);   // signal that new data is ready
      Serial.printf("Light Detector: Light Level = %d, SMA = %d\n", lightLevel, smaValue);
    }

    vTaskDelay(pdMS_TO_TICKS(SAMPLE_PERIOD_MS));
  }
}

/**
 * @brief Displays the light level and SMA on the LCD when they change.
 *
 * Runs on Core 0. Copies the shared data under the semaphore, then updates
 * the LCD outside the critical section so the semaphore is held briefly.
 */
void lcdTask(void *pvParameters) {
  int prevLight = -1;
  int prevSMA = -1;
  char line[17];

  for (;;) {
    // xSemaphoreTake() blocks until the detector gives the semaphore, so this
    // loop is paced by the detector and needs no delay of its own.
    if (xSemaphoreTake(lightSemaphore, portMAX_DELAY) == pdTRUE) {
      int light = lightLevel;
      int sma = smaValue;
      xSemaphoreGive(lightSemaphore);

      if (light != prevLight || sma != prevSMA) {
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
    }
  }
}

/**
 * @brief Flashes the LED FLASH_COUNT times, using vTaskDelay to time
 *        the pause between flashes.
 */
static void runFlashSequence() {
  for (int i = 0; i < FLASH_COUNT; i++) {
    ledcWrite(LED_PIN, LED_ON_DUTY);
    vTaskDelay(pdMS_TO_TICKS(FLASH_ON_MS));
    ledcWrite(LED_PIN, 0);

    if (i < FLASH_COUNT - 1) {
      vTaskDelay(pdMS_TO_TICKS(FLASH_PAUSE_MS));   // wait for the pause period
    }
  }

  Serial.println("Flash sequence completed");
}

/**
 * @brief Monitors the SMA and runs the flash sequence on an anomaly.
 *
 * Runs on Core 1. Copies the SMA under the semaphore and releases it before
 * flashing, so the alarm never blocks the detector or display.
 */
void anomalyAlarmTask(void *pvParameters) {
  for (;;) {
    int sma = 0;
    bool valid = false;

    if (xSemaphoreTake(lightSemaphore, portMAX_DELAY) == pdTRUE) {
      sma = smaValue;
      valid = dataValid;
      xSemaphoreGive(lightSemaphore);
    }

    if (valid && (sma > SMA_HIGH_THRESH || sma < SMA_LOW_THRESH)) {
      Serial.printf("[ALARM] Anomaly detected! SMA=%d\n", sma);
      runFlashSequence();
    }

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
    }
    vTaskDelay(pdMS_TO_TICKS(1));   // Add a small delay to avoid interruptions
  }
  Serial.printf("[PRIME] Done: %d primes found.\n", count);
  vTaskDelete(NULL);
}

/**
 * @brief Checks whether a number is prime using trial division.
 * @param n The number to test.
 * @return true if n is prime, false otherwise.
 */
bool isPrime(int n) {
  if (n < 2) return false;
  if (n == 2) return true;
  if (n % 2 == 0) return false;
  for (int i = 3; i * i <= n; i += 2) {
    if (n % i == 0) return false;
  }
  return true;
}