// Filename: study_buddy_part1_2.ino
// Buttons + LCD + countdown timer + buzzer + double-clap lamp
//
// UP / DOWN : +1 / -1 minute (only when SET or PAUSED)
// ALARM btn : SET -> start, RUNNING -> pause, PAUSED -> resume, RINGING -> stop buzzer
// Double clap : toggle lamp LEDs (ignored while the alarm is ringing)
//
// WIRING ASSUMPTIONS: buttons go to GND (INPUT_PULLUP, pressed = LOW),
// buzzer driven by LEDC tone, I2C LCD at 0x27.

#include <Arduino.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include "esp_timer.h"

#define SDA_PIN     14
#define SCL_PIN     13
#define BUZZER_PIN  2
#define ALRM_BTN    4
#define UP_BTN      5
#define DOWN_BTN    6
#define SOUND_PIN   39
#define LEDR_PIN    40   // flashes on every accepted clap (feedback)
#define MOSFET_GATE 42   // lamp LEDs

const uint32_t DEBOUNCE_MS       = 30;
const uint32_t DEFAULT_SEC       = 5;        // testing value; use 25 * 60 for real
const uint32_t MAX_SEC           = 99 * 60;
const uint32_t ALARM_TIMEOUT_S   = 30;
const uint32_t BUZZER_FREQ       = 1976;
const uint8_t  BUZZER_RESOLUTION = 8;

// ---- clap tuning (from your own data) ----
const int      SOUND_ACTIVE_LEVEL = HIGH;
const uint32_t CLAP_LOCKOUT_MS    = 40;
const uint32_t CLAP_MIN_GAP_MS    = 100;
const uint32_t CLAP_MAX_GAP_MS    = 600;
const uint32_t CLAP_UNMUTE_MS     = 700;     // stay deaf this long after the alarm stops

enum EvType : uint8_t { EV_ALARM, EV_UP, EV_DOWN, EV_TICK, EV_DOUBLE_CLAP };
enum TState : uint8_t { T_SET, T_RUNNING, T_PAUSED, T_RINGING };

struct Status { TState state; uint32_t remainingS; };

LiquidCrystal_I2C lcd(0x27, 16, 2);
QueueHandle_t     qEvents;        // EvType, length 16, drop newest if full
QueueHandle_t     qClaps;         // uint32_t timestamps (ms), length 8, drop newest if full
SemaphoreHandle_t statusMutex;
Status            gStatus = { T_SET, DEFAULT_SEC };
TaskHandle_t      hInput;
volatile uint32_t gDrops = 0;
volatile bool     gAlarmActive = false;   // written by ControllerTask, read by soundISR
volatile uint32_t gMuteUntil = 0;         // ms; stay deaf until this time

// ---------------------------------------------------------------- helpers
static void postEvent(EvType t) {
  if (xQueueSend(qEvents, &t, 0) != pdTRUE) gDrops++;
}

// ---------------------------------------------------------------- timers
void tickCb(void *) { postEvent(EV_TICK); }

// ---------------------------------------------------------------- button ISRs
void IRAM_ATTR alarmISR() { BaseType_t w = pdFALSE; xTaskNotifyFromISR(hInput, 1, eSetBits, &w); portYIELD_FROM_ISR(w); }
void IRAM_ATTR upISR()    { BaseType_t w = pdFALSE; xTaskNotifyFromISR(hInput, 2, eSetBits, &w); portYIELD_FROM_ISR(w); }
void IRAM_ATTR downISR()  { BaseType_t w = pdFALSE; xTaskNotifyFromISR(hInput, 4, eSetBits, &w); portYIELD_FROM_ISR(w); }

// ---------------------------------------------------------------- sound ISR
// Hardware catches short comparator pulses that 1 ms polling could miss.
void IRAM_ATTR soundISR() {
  static uint32_t lastEdge = 0;
  uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);   // ms

  bool quiet = (now - lastEdge >= CLAP_LOCKOUT_MS);
  lastEdge = now;                      // every edge restarts the lockout (clap ringing)
  if (!quiet) return;

  if (gAlarmActive || (int32_t)(gMuteUntil - now) > 0) return;   // ignore the buzzer

  BaseType_t w = pdFALSE;
  xQueueSendFromISR(qClaps, &now, &w);
  portYIELD_FROM_ISR(w);
}

// ---------------------------------------------------------------- InputTask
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

// ---------------------------------------------------------------- ClapTask
// Pairs claps and reports a double clap to the controller.
void clapTask(void *) {
  uint32_t stamp, prevClap = 0;
  bool havePrev = false;
  for (;;) {
    xQueueReceive(qClaps, &stamp, portMAX_DELAY);

    digitalWrite(LEDR_PIN, HIGH);
    vTaskDelay(pdMS_TO_TICKS(30));
    digitalWrite(LEDR_PIN, LOW);

    uint32_t gap = stamp - prevClap;
    if (havePrev && gap >= CLAP_MIN_GAP_MS && gap <= CLAP_MAX_GAP_MS) {
      Serial.printf("[%lu ms] DOUBLE CLAP gap=%lu ms\n", (unsigned long)stamp, (unsigned long)gap);
      postEvent(EV_DOUBLE_CLAP);
      havePrev = false;
    } else {
      if (havePrev) Serial.printf("[%lu ms] clap gap=%lu ms (outside window)\n", (unsigned long)stamp, (unsigned long)gap);
      else          Serial.printf("[%lu ms] clap (first)\n", (unsigned long)stamp);
      prevClap = stamp;
      havePrev = true;
    }
  }
}

// ---------------------------------------------------------------- ControllerTask
static TState cState = T_SET;
static uint32_t cRemaining = DEFAULT_SEC, cBase = DEFAULT_SEC, cRingS = 0;
static bool cBuzz = false;
static bool cLampOn = false;

static void setBuzzer(bool on) {
  cBuzz = on;
  if (on) {
    ledcWriteTone(BUZZER_PIN, BUZZER_FREQ);
    ledcWrite(BUZZER_PIN, 128);
  } else {
    ledcWrite(BUZZER_PIN, 0);
  }
}

static void startAlarm() {
  gAlarmActive = true;      // mute BEFORE the first beep
  cState = T_RINGING;
  cRingS = 0;
  setBuzzer(true);
}

static void stopAlarm() {
  setBuzzer(false);         // silence BEFORE unmuting
  gMuteUntil = (uint32_t)(esp_timer_get_time() / 1000) + CLAP_UNMUTE_MS;
  gAlarmActive = false;
  cRemaining = cBase;       // reset to the time you originally set
  cState = T_SET;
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
          stopAlarm();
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
          if (cRemaining == 0) startAlarm();
        } else if (cState == T_RINGING) {
          setBuzzer(!cBuzz);                  // beep on/off each second
          if (++cRingS >= ALARM_TIMEOUT_S) stopAlarm();
        }
        break;

      case EV_DOUBLE_CLAP:
        if (cState != T_RINGING) {
          cLampOn = !cLampOn;
          digitalWrite(MOSFET_GATE, cLampOn ? HIGH : LOW);
          Serial.printf("lamp %s\n", cLampOn ? "ON" : "OFF");
        }
        break;
    }
    publish();
  }
}

// ---------------------------------------------------------------- DisplayTask (4 Hz)
void displayTask(void *) {
  TickType_t last = xTaskGetTickCount();
  Status s = { T_SET, DEFAULT_SEC };   // keeps the last good copy
  char l0[20], l1[20];
  for (;;) {
    vTaskDelayUntil(&last, pdMS_TO_TICKS(250));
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
static void startTimer(esp_timer_cb_t cb, const char *name, uint64_t periodUs) {
  esp_timer_handle_t h;
  esp_timer_create_args_t args = {};
  args.callback = cb;
  args.name = name;
  esp_timer_create(&args, &h);
  esp_timer_start_periodic(h, periodUs);
}

void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("Study Buddy parts 1+2 starting");

  pinMode(ALRM_BTN, INPUT_PULLUP);
  pinMode(UP_BTN, INPUT_PULLUP);
  pinMode(DOWN_BTN, INPUT_PULLUP);
  pinMode(SOUND_PIN, INPUT);
  pinMode(LEDR_PIN, OUTPUT);     digitalWrite(LEDR_PIN, LOW);
  pinMode(MOSFET_GATE, OUTPUT);  digitalWrite(MOSFET_GATE, LOW);
  ledcAttach(BUZZER_PIN, BUZZER_FREQ, BUZZER_RESOLUTION);
  ledcWrite(BUZZER_PIN, 0);

  Wire.begin(SDA_PIN, SCL_PIN);
  lcd.init();
  Wire.begin(SDA_PIN, SCL_PIN);   // some LCD libraries reset the I2C pins inside init()
  lcd.backlight();

  qEvents     = xQueueCreate(16, sizeof(EvType));
  qClaps      = xQueueCreate(8, sizeof(uint32_t));
  statusMutex = xSemaphoreCreateMutex();

  xTaskCreatePinnedToCore(clapTask,       "clap",    3072, NULL, 3, NULL,    0);
  xTaskCreatePinnedToCore(inputTask,      "input",   3072, NULL, 4, &hInput, 1);
  xTaskCreatePinnedToCore(controllerTask, "ctrl",    3072, NULL, 3, NULL,    1);
  xTaskCreatePinnedToCore(displayTask,    "display", 4096, NULL, 1, NULL,    1);

  attachInterrupt(digitalPinToInterrupt(ALRM_BTN), alarmISR, FALLING);
  attachInterrupt(digitalPinToInterrupt(UP_BTN),   upISR,    FALLING);
  attachInterrupt(digitalPinToInterrupt(DOWN_BTN), downISR,  FALLING);

  startTimer(tickCb,    "tick1Hz",   1000000);
  attachInterrupt(digitalPinToInterrupt(SOUND_PIN), soundISR,
                  SOUND_ACTIVE_LEVEL == HIGH ? RISING : FALLING);
}

void loop() {
  vTaskDelay(portMAX_DELAY);
}