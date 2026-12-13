// Filename: clap_test.ino
// Part 2 of Study Buddy: double-clap detector -> toggles lamp LEDs
//
// How it works:
//   - esp_timer samples SOUND_PIN at 1 kHz and finds rising edges.
//     Edges within CLAP_LOCKOUT_MS of the last accepted one are ignored (clap ringing).
//   - Each accepted edge's timestamp goes into qClaps.
//   - ClapTask blocks on qClaps. If two claps arrive between CLAP_MIN_GAP_MS and
//     CLAP_MAX_GAP_MS apart, it toggles the lamp (MOSFET) and flashes the red LED.
//
// Serial output shows every clap and its gap, so you can tune the window from real data.

#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>
#include "esp_timer.h"

#define SOUND_PIN   39
#define LEDR_PIN    40   // flashes on every accepted clap (feedback)
#define MOSFET_GATE 42   // lamp LEDs, toggled on a double clap

// ---- TUNE THESE FROM YOUR OWN DATA ----
const int      SOUND_ACTIVE_LEVEL = HIGH;  // flip to LOW if your module's DO is inverted
const uint32_t CLAP_LOCKOUT_MS    = 40;
const uint32_t CLAP_MIN_GAP_MS    = 100;
const uint32_t CLAP_MAX_GAP_MS    = 600;

QueueHandle_t qClaps;   // uint32_t timestamps (ms), length 8, drop newest if full

// 1 kHz sampler (esp_timer callback)
void IRAM_ATTR soundISR() {
  static uint32_t lastRise = 0;
  uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);   // ms
  if (now - lastRise >= CLAP_LOCKOUT_MS) {
    lastRise = now;
    BaseType_t w = pdFALSE;
    xQueueSendFromISR(qClaps, &now, &w);
    if (w) portYIELD_FROM_ISR();
  }
}

void clapTask(void *) {
  uint32_t stamp, prevClap = 0;
  bool havePrev = false, lampOn = false;
  for (;;) {
    xQueueReceive(qClaps, &stamp, portMAX_DELAY);

    // feedback flash for every accepted clap
    digitalWrite(LEDR_PIN, HIGH);
    vTaskDelay(pdMS_TO_TICKS(30));
    digitalWrite(LEDR_PIN, LOW);

    if (!havePrev) {
      Serial.printf("[%lu ms] clap (first)\n", stamp);
      prevClap = stamp;
      havePrev = true;
      continue;
    }

    uint32_t gap = stamp - prevClap;
    if (gap >= CLAP_MIN_GAP_MS && gap <= CLAP_MAX_GAP_MS) {
      lampOn = !lampOn;
      digitalWrite(MOSFET_GATE, lampOn ? HIGH : LOW);
      Serial.printf("[%lu ms] DOUBLE CLAP  gap=%lu ms  -> lamp %s\n", stamp, gap, lampOn ? "ON" : "OFF");
      havePrev = false;                      // next clap starts a new pair
    } else {
      Serial.printf("[%lu ms] clap  gap=%lu ms (outside %lu-%lu window, treated as new first clap)\n",
                    stamp, gap, CLAP_MIN_GAP_MS, CLAP_MAX_GAP_MS);
      prevClap = stamp;                      // this clap becomes the new first clap
    }
  }
}

void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("Clap test starting");

  pinMode(SOUND_PIN, INPUT);
  pinMode(LEDR_PIN, OUTPUT);     digitalWrite(LEDR_PIN, LOW);
  pinMode(MOSFET_GATE, OUTPUT);  digitalWrite(MOSFET_GATE, LOW);

  qClaps = xQueueCreate(8, sizeof(uint32_t));
  xTaskCreatePinnedToCore(clapTask, "clap", 3072, NULL, 3, NULL, 1);

  attachInterrupt(digitalPinToInterrupt(SOUND_PIN), soundISR,
                SOUND_ACTIVE_LEVEL == HIGH ? RISING : FALLING);
}

void loop() {
  vTaskDelay(portMAX_DELAY);
}