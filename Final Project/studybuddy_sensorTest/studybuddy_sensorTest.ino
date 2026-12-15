// Filename: studybuddy_sensorTest.ino
// Author: Ephraim Tran & Benjamin Hoang
// Date: 12/9/2026
// Description: 

// Version 1.0
// Author: Ephraim Tran & Benjamin Hoang
// Date: 12/9/2026
// Changes: 

// INCLUDES
#include <Arduino.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include "esp_timer.h"

//DEFINES
#define SDA_PIN     14
#define SCL_PIN     13
#define BUZZER_PIN  42
#define ALRM_BTN    17
#define UP_BTN      5
#define DOWN_BTN    4
#define SOUND_PIN   39    // Clap sensor
#define NOISE_PIN   8     // Ambient noise tracker
#define LEDR_PIN    41    // brightness follows ambient noise level (PWM)
#define MOSFET_GATE 2     // lamp LEDs
#define DEBUG_SOUND 0   // 1 = print sound sensor output, 0 = PIR only
#define PIR_PIN     1
//Avoid pins 26-37, 19, 20, 0, 3, 45, 46, 43, 44, 48, 38


#define WINDOW_MS  100  // duty-cycle window (1 sample per ms)


//GLOBALS

const uint8_t LCD_ADDR = 0x27; // I2C address of the LCD
const uint8_t LCD_COLS = 16;
const uint8_t LCD_ROWS = 2;

struct PinEvent {
  uint8_t  src;         // 0 = PIR, 1 = SOUND
  uint8_t  level;       // 1 = HIGH, 0 = LOW
  uint32_t t_ms;
};

QueueHandle_t qEvents;


LiquidCrystal_I2C lcd(LCD_ADDR, LCD_COLS, LCD_ROWS);

static inline void IRAM_ATTR postEvent(uint8_t src, uint8_t pin) {
  PinEvent e = { src, (uint8_t)digitalRead(pin), millis() };
  BaseType_t woken = pdFALSE;
  xQueueSendFromISR(qEvents, &e, &woken);   // dropped if queue is full
  if (woken) portYIELD_FROM_ISR();
}
void IRAM_ATTR pirISR()   { postEvent(0, PIR_PIN); }
void IRAM_ATTR soundISR() { postEvent(1, SOUND_PIN); }

// Prints every edge. For the sound pin it also prints the gap since the
// last rising edge, which is what you'll use to tune the double-clap window.
void eventTask(void *arg) {
  PinEvent e;
  uint32_t lastSoundRise = 0;
  while(1) {
    if (xQueueReceive(qEvents, &e, portMAX_DELAY) != pdTRUE) continue;

    if (e.src == 0) {                                               //Currently in retrigger mode (yellow cap on H)
      Serial.printf("[%lu ms] PIR   -> %s%s\n", e.t_ms,             //Middle pot is sensitivity distance. All the way CCW is ~3m, CW is ~7m. Set to 3m
                    e.level ? "HIGH (motion)" : "LOW (no motion)",  //Outside pot is HIGH time. If triggered, it sends high and starts countdown. Another motion retriggers high
                    e.t_ms < 60000 ? "  [warm-up, ignore]" : "");   //so the countdown resets; Only LOW after countdown finishes without a HIGH.
     } else {
       if (e.level) {
         uint32_t gap = lastSoundRise ? (e.t_ms - lastSoundRise) : 0;
         Serial.printf("[%lu ms] SOUND -> HIGH  (gap since last rise: %lu ms)\n",
                       e.t_ms, gap);
         lastSoundRise = e.t_ms;
       } else {
         Serial.printf("[%lu ms] SOUND -> LOW\n", e.t_ms);
       }
    }
  }
}

// Samples SOUND_PIN at 1 kHz; every 100 ms reports what % of samples were HIGH.
void dutyTask(void *arg) {
  TickType_t last = xTaskGetTickCount();
  int highCount = 0, n = 0;
  for (;;) {
    if (digitalRead(SOUND_PIN)) highCount++;
    n++;
    if (n >= WINDOW_MS) {
      int duty = (highCount * 100) / n;
      int bars = duty / 5;                       // 0..20 chars
      char bar[21];
      for (int i = 0; i < bars; i++) bar[i] = '#';
      bar[bars] = '\0';
      if (duty > 0) {                            // only print when there is sound
        Serial.printf("   duty=%3d%% |%s\n", duty, bar);
      }
      highCount = 0; n = 0;
    }
    vTaskDelayUntil(&last, pdMS_TO_TICKS(1));
  }
}

// Prints the raw PIR level once per second: separates "pin stuck" from "ISR not firing"
void pirPollTask(void *arg) {
  TickType_t last = xTaskGetTickCount();
  for (;;) {
    Serial.printf("[%lu ms] PIR raw=%d\n", millis(), digitalRead(PIR_PIN));
    vTaskDelayUntil(&last, pdMS_TO_TICKS(1000));
  }
}

void setup() {
  Serial.begin(115200);
  delay(1000);
  Serial.println("Study Buddy sensor test");

  pinMode(PIR_PIN, INPUT);
  pinMode(SOUND_PIN, INPUT);
  Serial.printf("Idle level at boot: PIR=%d\n", digitalRead(PIR_PIN));

  qEvents = xQueueCreate(32, sizeof(PinEvent));
  attachInterrupt(digitalPinToInterrupt(PIR_PIN), pirISR, CHANGE);
  

#if DEBUG_SOUND
  attachInterrupt(digitalPinToInterrupt(SOUND_PIN), soundISR, CHANGE);
  xTaskCreatePinnedToCore(dutyTask, "duty", 3072, NULL, 2, NULL, 0);
#endif
  xTaskCreatePinnedToCore(eventTask, "events", 4096, NULL, 3, NULL, 1);
  xTaskCreatePinnedToCore(pirPollTask, "pirpoll", 3072, NULL, 1, NULL, 0);
}

void loop() {
  vTaskDelay(portMAX_DELAY);
}