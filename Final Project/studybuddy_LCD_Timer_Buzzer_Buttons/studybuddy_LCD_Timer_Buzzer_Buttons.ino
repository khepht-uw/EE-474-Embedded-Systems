// Filename: timer_test.ino
// Part 1 of Study Buddy: buttons + LCD + countdown timer + buzzer
//
// UP / DOWN : +1 / -1 minute (only when SET or PAUSED)
// ALARM btn : SET -> start, RUNNING -> pause, PAUSED -> resume, RINGING -> stop buzzer
//
// WIRING ASSUMPTIONS: buttons go to GND (INPUT_PULLUP, pressed = LOW),
// active buzzer (HIGH = on), I2C LCD at 0x27.

#include <Arduino.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include "esp_timer.h"

#define SDA_PIN    14
#define SCL_PIN    13
#define BUZZER_PIN 42
#define ALRM_BTN   17
#define UP_BTN     5
#define DOWN_BTN   4

const uint32_t DEBOUNCE_MS      = 30;
const uint32_t DEFAULT_SEC      = 5//25 * 60;
const uint32_t MAX_SEC          = 99 * 60;
const uint32_t ALARM_TIMEOUT_S  = 30;
const uint32_t BUZZER_FREQ = 1976;
const uint8_t BUZZER_RESOLUTION = 8;

enum EvType : uint8_t { EV_ALARM, EV_UP, EV_DOWN, EV_TICK };
enum TState : uint8_t { T_SET, T_RUNNING, T_PAUSED, T_RINGING };

struct Status { TState state; uint32_t remainingS; };

LiquidCrystal_I2C lcd(0x27, 16, 2);
QueueHandle_t     qEvents;        // EvType, length 16, drop newest if full
SemaphoreHandle_t statusMutex;
Status            gStatus = { T_SET, DEFAULT_SEC };
TaskHandle_t      hInput;
volatile uint32_t gDrops = 0;

// ---------------------------------------------------------------- helpers
static void postEvent(EvType t) {
  if (xQueueSend(qEvents, &t, 0) != pdTRUE) gDrops++;
}

// ---------------------------------------------------------------- 1 Hz timer
void tickCb(void *) { postEvent(EV_TICK); }

// ---------------------------------------------------------------- button ISRs
void IRAM_ATTR alarmISR() { BaseType_t w = pdFALSE; xTaskNotifyFromISR(hInput, 1, eSetBits, &w); portYIELD_FROM_ISR(w); }
void IRAM_ATTR upISR()    { BaseType_t w = pdFALSE; xTaskNotifyFromISR(hInput, 2, eSetBits, &w); portYIELD_FROM_ISR(w); }
void IRAM_ATTR downISR()  { BaseType_t w = pdFALSE; xTaskNotifyFromISR(hInput, 4, eSetBits, &w); portYIELD_FROM_ISR(w); }

// ---------------------------------------------------------------- InputTask
// Woken by a falling edge, waits 30 ms, then checks the button is still pressed.
void inputTask(void *) {
  uint32_t bits;
  for (;;) {
    xTaskNotifyWait(0, 0xFFFFFFFF, &bits, portMAX_DELAY);
    vTaskDelay(pdMS_TO_TICKS(DEBOUNCE_MS));
    xTaskNotifyWait(0, 0xFFFFFFFF, NULL, 0);            // throw away bounce edges
    if ((bits & 1) && digitalRead(ALRM_BTN) == LOW) { Serial.println("btn: ALARM"); postEvent(EV_ALARM); }
    if ((bits & 2) && digitalRead(UP_BTN)   == LOW) { Serial.println("btn: UP");    postEvent(EV_UP); }
    if ((bits & 4) && digitalRead(DOWN_BTN) == LOW) { Serial.println("btn: DOWN");  postEvent(EV_DOWN); }
  }
}

// ---------------------------------------------------------------- ControllerTask
static TState cState = T_SET;
static uint32_t cRemaining = DEFAULT_SEC, cBase = DEFAULT_SEC, cRingS = 0;
static bool cBuzz = false;

static void setBuzzer(bool on) {
  cBuzz = on;

  if (on) {
    ledcWriteTone(BUZZER_PIN, BUZZER_FREQ);
    ledcWrite(BUZZER_PIN, 128);
  } else {
    ledcWrite(BUZZER_PIN, 0);
  }
}

static void publish() {
  if (xSemaphoreTake(statusMutex, pdMS_TO_TICKS(10)) == pdTRUE) {
    gStatus.state = cState;
    gStatus.remainingS = cRemaining;
    xSemaphoreGive(statusMutex);
  }
}

void controllerTask(void *) {
  EvType e;
  publish();
  for (;;) {
    xQueueReceive(qEvents, &e, portMAX_DELAY);
    switch (e) {
      case EV_ALARM:
        if (cState == T_SET) {
          if (cRemaining > 0) { cBase = cRemaining; cState = T_RUNNING; }
        } else if (cState == T_RUNNING) {
          cState = T_PAUSED;
        } else if (cState == T_PAUSED) {
          cState = T_RUNNING;
        } else if (cState == T_RINGING) {
          setBuzzer(false);
          cRemaining = cBase;          // reset to the time you originally set
          cState = T_SET;
        }
        break;

      case EV_UP:
        if ((cState == T_SET || cState == T_PAUSED) && cRemaining + 60 <= MAX_SEC) {
          cRemaining += 60;
          if (cState == T_SET) cBase = cRemaining;
        }
        break;

      case EV_DOWN:
        if ((cState == T_SET || cState == T_PAUSED) && cRemaining > 60) {
          cRemaining -= 60;
          if (cState == T_SET) cBase = cRemaining;
        }
        break;

      case EV_TICK:
        if (cState == T_RUNNING) {
          if (cRemaining > 0) cRemaining--;
          if (cRemaining == 0) { cState = T_RINGING; cRingS = 0; setBuzzer(true); }
        } else if (cState == T_RINGING) {
          setBuzzer(!cBuzz);                                   // beep on/off each second
          if (++cRingS >= ALARM_TIMEOUT_S) { setBuzzer(false); cRemaining = cBase; cState = T_SET; }
        }
        break;
    }
    publish();
  }
}

// ---------------------------------------------------------------- DisplayTask (4 Hz)
void displayTask(void *) {
  TickType_t last = xTaskGetTickCount();
  char l0[20], l1[20];
  for (;;) {
    vTaskDelayUntil(&last, pdMS_TO_TICKS(250));
    Status s = gStatus;
    if (xSemaphoreTake(statusMutex, pdMS_TO_TICKS(10)) == pdTRUE) {
      s = gStatus;
      xSemaphoreGive(statusMutex);
    }
    snprintf(l0, sizeof(l0), "Timer   %02lu:%02lu   ",
             (unsigned long)(s.remainingS / 60), (unsigned long)(s.remainingS % 60));
    switch (s.state) {
      case T_SET:     snprintf(l1, sizeof(l1), "SET  Up/Dn,Start"); break;
      case T_RUNNING: snprintf(l1, sizeof(l1), "RUNNING         "); break;
      case T_PAUSED:  snprintf(l1, sizeof(l1), "PAUSED          "); break;
      default:        snprintf(l1, sizeof(l1), "TIME'S UP! Press"); break;
    }
    lcd.setCursor(0, 0); lcd.print(l0);
    lcd.setCursor(0, 1); lcd.print(l1);
  }
}

// ---------------------------------------------------------------- setup / loop
void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("Timer test starting");

  pinMode(ALRM_BTN, INPUT_PULLUP);
  pinMode(UP_BTN, INPUT_PULLUP);
  pinMode(DOWN_BTN, INPUT_PULLUP);
  ledcAttach(BUZZER_PIN, BUZZER_FREQ, BUZZER_RESOLUTION);
  ledcWrite(BUZZER_PIN, 0);

  Wire.begin(SDA_PIN, SCL_PIN);
  lcd.init();
  Wire.begin(SDA_PIN, SCL_PIN);   // some LCD libraries reset the I2C pins inside init()
  lcd.backlight();
  lcd.setCursor(0, 0);
  lcd.print("LCD OK");
  Serial.println("LCD init done");

  qEvents     = xQueueCreate(16, sizeof(EvType));
  statusMutex = xSemaphoreCreateMutex();

  xTaskCreatePinnedToCore(inputTask,      "input",   3072, NULL, 4, &hInput, 1);
  xTaskCreatePinnedToCore(controllerTask, "ctrl",    3072, NULL, 3, NULL,    1);
  xTaskCreatePinnedToCore(displayTask,    "display", 4096, NULL, 1, NULL,    1);

  attachInterrupt(digitalPinToInterrupt(ALRM_BTN), alarmISR, FALLING);
  attachInterrupt(digitalPinToInterrupt(UP_BTN),   upISR,    FALLING);
  attachInterrupt(digitalPinToInterrupt(DOWN_BTN), downISR,  FALLING);

  esp_timer_handle_t tick;
  esp_timer_create_args_t args = {};
  args.callback = tickCb;
  args.name = "tick1Hz";
  esp_timer_create(&args, &tick);
  esp_timer_start_periodic(tick, 1000000);   // 1 Hz
}

void loop() {
  vTaskDelay(portMAX_DELAY);
}