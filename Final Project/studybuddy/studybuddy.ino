// Filename: studybuddy.ino
// Author: Ephraim Tran & Benjamin Hoang
// Date: 12/9/2026
// Description: A tabletop study aid based on the pomodero study technique. Includes:
// Buttons + LCD + countdown timer + buzzer + double-clap lamp, motion sensor
// UP / DOWN : +1 / -1 minute (only when SET or PAUSED)
// ALARM btn : SET -> start, RUNNING -> pause, PAUSED -> resume, RINGING -> stop buzzer
// Motion Sensor: Tracks any movement to see if the user is still nearby. If not, enter sleep mode
// Double clap : toggle lamp LEDs (ignored while the alarm is ringing)

// Version 3.0
// Author: Ephraim Tran & Benjamin Hoang
// Date: 12/14/2026
// Changes: Adjusted the wiring to match physical board, added a second sound sensor for ambient
// noise level readings, reattatched the LEDR to that reading instead of clap, added
// noise parameters for it.
// Added motion sensing and a sleep mode, so that if theres no motion or sound at the clapping
// threshold detected for 1min, it enters a sleep mode
// Version 4.0
// Date: 12/14/2026
// Changes: loudness is now computed at 50 Hz (20 ms window) and sent through qLoudness to a new
// 64 Hz LedTask (woken by an esp_timer) that smooths it and drives the red LED.
// Added debug pins for scope measurements.

//INCLUDES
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
#define PIR_PIN     1     // motion sensor (HIGH = motion)
#define DBG_NOISE_PIN 7   // toggles once per 50 Hz loudness result (scope: 25 Hz square wave)
#define DBG_LED_PIN   15  // toggles once per 64 Hz LED update (scope: 32 Hz square wave)
//Avoid pins 26-37, 19, 20, 0, 3, 45, 46, 43, 44, 48, 38

//GLOBALS
const uint32_t DEBOUNCE_MS       = 30;
const uint32_t DEFAULT_SEC       = 25 * 60;        // testing value; use 25 * 60 for real, Pomodero study method
const uint32_t MAX_SEC           = 99 * 60;
const uint32_t ALARM_TIMEOUT_S   = 0;        // 0 = ring until the ALARM button is pressed (e.g. 30 for a timeout)
const uint32_t BUZZER_FREQ       = 1976;
const uint8_t  BUZZER_RESOLUTION = 8;

// ---- sleep tuning ----
const uint32_t SLEEP_AFTER_S      = 60;      // inactivity before sleeping (use ~10 for bench testing)

// ---- clap tuning (from your own data) ----
const int      SOUND_ACTIVE_LEVEL = HIGH;
const uint32_t CLAP_LOCKOUT_MS    = 40;
const uint32_t CLAP_MIN_GAP_MS    = 100;
const uint32_t CLAP_MAX_GAP_MS    = 600;
const uint32_t CLAP_UNMUTE_MS     = 700;     // stay deaf this long after the alarm stops

// ---- ambient noise tuning ----
// The noise sensor is binary (HIGH = louder than its pot threshold), so loudness is
// estimated as the fraction of time the output is HIGH (duty cycle) over a short window.
const int      NOISE_ACTIVE_LEVEL = HIGH;
const uint32_t NOISE_WINDOW_MS    = 20;      // 1 sample/ms -> one duty reading every 20 ms (50 Hz)
const uint32_t NOISE_FULL_DUTY    = 60;      // duty % that counts as "max noise" (LED full bright)
const uint32_t NOISE_PWM_FREQ     = 5000;
const uint8_t  NOISE_PWM_RES      = 8;       // 0..255
const uint8_t  NOISE_PWM_CHANNEL  = 4;       // explicit channel so it doesn't share a LEDC timer with the buzzer

// ---- LED update (64 Hz) ----
const uint64_t LED_PERIOD_US      = 15625;   // 1 s / 64
const float    LED_ATTACK         = 0.2f;    // fraction of the gap closed per update when getting louder
const float    LED_DECAY          = 1.0f / 32.0f;   // same, when getting quieter

enum EvType : uint8_t { EV_ALARM, EV_UP, EV_DOWN, EV_TICK, EV_DOUBLE_CLAP, EV_MOTION, EV_SLEEP_TIMEOUT, EV_CLAP };
enum TState : uint8_t { T_SET, T_RUNNING, T_PAUSED, T_RINGING, T_SLEEP };

struct Status { TState state; uint32_t remainingS; };

LiquidCrystal_I2C lcd(0x27, 16, 2);
QueueHandle_t     qEvents;        // EvType, length 16, drop newest if full
QueueHandle_t     qClaps;         // uint32_t timestamps (ms), length 8, drop newest if full
QueueHandle_t     qLoudness;      // uint8_t duty 0..100, length 1, newest value overwrites
SemaphoreHandle_t statusMutex;
Status            gStatus = { T_SET, DEFAULT_SEC };
TaskHandle_t      hInput;
TaskHandle_t      hLed;
esp_timer_handle_t hSleepTimer;           // one-shot inactivity timer, restarted on every activity
volatile uint32_t gDrops = 0;
volatile bool     gAlarmActive = false;   // written by ControllerTask, read by soundISR
volatile uint32_t gMuteUntil = 0;         // ms; stay deaf until this time
volatile uint8_t  gNoise = 0;             // smoothed noise level 0..100, written by LedTask (for LCD etc.)
volatile bool     gAsleep = false;        // written by ControllerTask, read by NoiseTask and LedTask

// ---------------------------------------------------------------- helpers
static void postEvent(EvType t) {
  if (xQueueSend(qEvents, &t, 0) != pdTRUE) gDrops++;
}

// ---------------------------------------------------------------- timers
void tickCb(void *) { postEvent(EV_TICK); }
void sleepCb(void *) { postEvent(EV_SLEEP_TIMEOUT); }   // inactivity period elapsed
void ledCb(void *)  { xTaskNotifyGive(hLed); }          // 64 Hz wake-up for LedTask

// ---------------------------------------------------------------- button ISRs
void IRAM_ATTR alarmISR() { BaseType_t w = pdFALSE; xTaskNotifyFromISR(hInput, 1, eSetBits, &w); portYIELD_FROM_ISR(w); }
void IRAM_ATTR upISR()    { BaseType_t w = pdFALSE; xTaskNotifyFromISR(hInput, 2, eSetBits, &w); portYIELD_FROM_ISR(w); }
void IRAM_ATTR downISR()  { BaseType_t w = pdFALSE; xTaskNotifyFromISR(hInput, 4, eSetBits, &w); portYIELD_FROM_ISR(w); }

// ---------------------------------------------------------------- PIR ISR
// Rising edge = motion started. (In retrigger mode the pin stays HIGH during continuous motion,
// so the controller also checks the pin level when the sleep timer expires.)
void IRAM_ATTR pirISR() {
  EvType t = EV_MOTION;
  BaseType_t w = pdFALSE;
  if (xQueueSendFromISR(qEvents, &t, &w) != pdTRUE) gDrops++;
  portYIELD_FROM_ISR(w);
}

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
    postEvent(EV_CLAP);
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

// ---------------------------------------------------------------- NoiseTask (1 kHz sampling, 50 Hz result)
// Samples the binary noise sensor every 1 ms. Every 20 ms the fraction of HIGH samples
// (duty cycle, 0..100) is published to qLoudness. Sampling slows to a crawl while asleep.
void noiseTask(void *) {
  TickType_t last = xTaskGetTickCount();
  uint32_t highCount = 0, n = 0;
  bool dbg = false;
  for (;;) {
    if (gAsleep) {
      uint8_t zero = 0;
      xQueueOverwrite(qLoudness, &zero);           // no stale value left over for wake-up
      highCount = 0; n = 0;
      vTaskDelay(pdMS_TO_TICKS(100));
      last = xTaskGetTickCount();                  // restart the 1 kHz schedule cleanly on wake
      continue;
    }
    if (digitalRead(NOISE_PIN) == NOISE_ACTIVE_LEVEL) highCount++;
    n++;
    if (n >= NOISE_WINDOW_MS) {
      uint8_t duty = (uint8_t)((highCount * 100) / n);
      xQueueOverwrite(qLoudness, &duty);
      dbg = !dbg;
      digitalWrite(DBG_NOISE_PIN, dbg);
      highCount = 0; n = 0;
    }
    vTaskDelayUntil(&last, pdMS_TO_TICKS(1));
  }
}

// ---------------------------------------------------------------- LedTask (64 Hz)
// Smooths the latest loudness (fast attack, slow decay), applies a rough gamma curve and
// drives the red LED. LED is off while asleep.
void ledTask(void *) {
  float level = 0.0f;                              // smoothed 0..100
  uint8_t duty = 0;
  bool dbg = false;
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);       // woken by the 64 Hz esp_timer
    xQueuePeek(qLoudness, &duty, 0);               // keeps the old value if nothing is there yet

    float target = (duty * 100.0f) / NOISE_FULL_DUTY;
    if (target > 100.0f) target = 100.0f;

    if (gAsleep)             level = 0.0f;
    else if (target > level) level += (target - level) * LED_ATTACK;
    else                     level += (target - level) * LED_DECAY;

    gNoise = (uint8_t)level;
    ledcWrite(LEDR_PIN, (uint32_t)(level * level * 255.0f / 10000.0f));   // gamma ~2

    dbg = !dbg;
    digitalWrite(DBG_LED_PIN, dbg);
  }
}

// ---------------------------------------------------------------- ControllerTask
static TState cState = T_SET;
static TState cPrevState = T_SET;     // state to return to after waking (RUNNING comes back as PAUSED)
static uint32_t cRemaining = DEFAULT_SEC, cBase = DEFAULT_SEC, cRingS = 0;
static uint32_t cLastActivityMs = 0;
static bool cBuzz = false;
static bool cLampOn = false;
static bool cNoMotionPrinted = false;   // "NO MOTION" is printed once per quiet period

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

// Restart the inactivity countdown (one-shot esp_timer). Only the controller calls this
// (and setup, before the tasks run), so stop+start can't race with itself.
static void noteActivity() {
  cLastActivityMs = (uint32_t)(esp_timer_get_time() / 1000);
  cNoMotionPrinted = false;                          // new quiet period starts after this
  esp_timer_stop(hSleepTimer);                       // error if not running: fine
  esp_timer_start_once(hSleepTimer, (uint64_t)SLEEP_AFTER_S * 1000000ULL);
}

static void enterSleep() {
  cPrevState = cState;
  cState = T_SLEEP;
  gAsleep = true;                                    // LedTask turns the red LED off
  cLampOn = false;
  digitalWrite(MOSFET_GATE, LOW);                    // lamp off (stays off after waking)
  Serial.printf("[%lu ms] SLEEP - no activity for %lu s\n", (unsigned long)millis(), (unsigned long)SLEEP_AFTER_S);
}

static void wakeUp() {
  cState = cPrevState;
  gAsleep = false;
  Serial.println("WAKE");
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

    // Any real activity restarts the inactivity timer and wakes the device.
    // The waking input only wakes; it is not also executed as a command.
    if (e == EV_ALARM || e == EV_UP || e == EV_DOWN || e == EV_DOUBLE_CLAP || e == EV_MOTION || e == EV_CLAP) {
      if (e == EV_MOTION) Serial.printf("[%lu ms] MOTION detected\n", (unsigned long)millis());
      noteActivity();
      if (cState == T_SLEEP) { wakeUp(); publish(); continue; }
    }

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
          if (ALARM_TIMEOUT_S > 0 && ++cRingS >= ALARM_TIMEOUT_S) stopAlarm();
        }
        // PIR watch (1 Hz): while the pin is HIGH (continuous motion) the sleep countdown keeps
        // restarting; once it is LOW, report NO MOTION a single time until something happens again.
        if (cState != T_RINGING && cState != T_SLEEP) {
          if (digitalRead(PIR_PIN) == HIGH) {
            noteActivity();
          } else if (!cNoMotionPrinted) {
            uint32_t nowMs  = (uint32_t)(esp_timer_get_time() / 1000);
            uint32_t idleS  = (nowMs - cLastActivityMs) / 1000;
            uint32_t leftS  = (idleS < SLEEP_AFTER_S) ? (SLEEP_AFTER_S - idleS) : 0;
            Serial.printf("[%lu ms] NO MOTION - sleeping in ~%lu s unless there is activity\n",
                          (unsigned long)nowMs, (unsigned long)leftS);
            cNoMotionPrinted = true;
          }
        }
        break;

      case EV_DOUBLE_CLAP:
        if (cState != T_RINGING) {
          cLampOn = !cLampOn;
          digitalWrite(MOSFET_GATE, cLampOn ? HIGH : LOW);
          Serial.printf("lamp %s\n", cLampOn ? "ON" : "OFF");
        }
        break;

      case EV_MOTION:
      case EV_CLAP:
        break;                                // activity already handled above

      case EV_SLEEP_TIMEOUT: {
        uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
        if (cState == T_RINGING || cState == T_SLEEP) break;               // the alarm never sleeps
        if (now - cLastActivityMs < SLEEP_AFTER_S * 1000UL) break;         // stale: activity happened since
        if (digitalRead(PIR_PIN) == HIGH) { noteActivity(); break; }       // still moving: stay awake
        enterSleep();
        break;
      }
    }
    publish();
  }
}

// ---------------------------------------------------------------- DisplayTask (4 Hz)
void displayTask(void *) {
  TickType_t last = xTaskGetTickCount();
  Status s = { T_SET, DEFAULT_SEC };   // keeps the last good copy
  char l0[20], l1[20];
  bool lightOn = true;                 // backlight state we last set
  bool sleepDrawn = false;             // "Resting" already on screen, nothing more to draw
  for (;;) {
    vTaskDelayUntil(&last, pdMS_TO_TICKS(250));
    if (xSemaphoreTake(statusMutex, pdMS_TO_TICKS(10)) == pdTRUE) {
      s = gStatus;
      xSemaphoreGive(statusMutex);
    }
    if (s.state == T_SLEEP && sleepDrawn) continue;      // nothing changes while asleep
    snprintf(l0, sizeof(l0), "Timer   %02lu:%02lu   ",
             (unsigned long)(s.remainingS / 60), (unsigned long)(s.remainingS % 60));
    switch (s.state) {
      case T_SET:     snprintf(l1, sizeof(l1), "SET  Up/Dn,Start"); break;
      case T_RUNNING: snprintf(l1, sizeof(l1), "RUNNING         "); break;
      case T_PAUSED:  snprintf(l1, sizeof(l1), "PAUSED          "); break;
      case T_SLEEP:   snprintf(l1, sizeof(l1), "Resting... zZ   "); break;
      default:        snprintf(l1, sizeof(l1), "TIME'S UP! Press"); break;
    }
    lcd.setCursor(0, 0); lcd.print(l0);
    lcd.setCursor(0, 1); lcd.print(l1);

    bool wantLight = (s.state != T_SLEEP);               // backlight off while resting
    if (wantLight != lightOn) {
      if (wantLight) lcd.backlight(); else lcd.noBacklight();
      lightOn = wantLight;
    }
    sleepDrawn = (s.state == T_SLEEP);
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
  Serial.println("Study Buddy v4 starting");

  pinMode(ALRM_BTN, INPUT_PULLUP);
  pinMode(UP_BTN, INPUT_PULLUP);
  pinMode(DOWN_BTN, INPUT_PULLUP);
  pinMode(SOUND_PIN, INPUT);
  pinMode(NOISE_PIN, INPUT);
  pinMode(PIR_PIN, INPUT);
  pinMode(DBG_NOISE_PIN, OUTPUT);
  pinMode(DBG_LED_PIN, OUTPUT);
  pinMode(MOSFET_GATE, OUTPUT);  digitalWrite(MOSFET_GATE, LOW);
  ledcAttach(BUZZER_PIN, BUZZER_FREQ, BUZZER_RESOLUTION);
  ledcWrite(BUZZER_PIN, 0);
  ledcAttachChannel(LEDR_PIN, NOISE_PWM_FREQ, NOISE_PWM_RES, NOISE_PWM_CHANNEL);   // red LED PWM
  ledcWrite(LEDR_PIN, 0);

  Wire.begin(SDA_PIN, SCL_PIN);
  lcd.init();
  Wire.begin(SDA_PIN, SCL_PIN);   // some LCD libraries reset the I2C pins inside init()
  lcd.backlight();

  qEvents     = xQueueCreate(16, sizeof(EvType));
  qClaps      = xQueueCreate(8, sizeof(uint32_t));
  qLoudness   = xQueueCreate(1, sizeof(uint8_t));
  statusMutex = xSemaphoreCreateMutex();

  // one-shot inactivity timer; started by noteActivity()
  esp_timer_create_args_t sargs = {};
  sargs.callback = sleepCb;
  sargs.name = "sleep1shot";
  esp_timer_create(&sargs, &hSleepTimer);
  noteActivity();                 // boot counts as activity: first sleep is SLEEP_AFTER_S from now

  xTaskCreatePinnedToCore(clapTask,       "clap",    3072, NULL, 3, NULL,    0);
  xTaskCreatePinnedToCore(noiseTask,      "noise",   3072, NULL, 2, NULL,    0);
  xTaskCreatePinnedToCore(ledTask,        "led",     3072, NULL, 1, &hLed,   0);
  xTaskCreatePinnedToCore(inputTask,      "input",   3072, NULL, 4, &hInput, 1);
  xTaskCreatePinnedToCore(controllerTask, "ctrl",    3072, NULL, 3, NULL,    1);
  xTaskCreatePinnedToCore(displayTask,    "display", 4096, NULL, 1, NULL,    1);

  attachInterrupt(digitalPinToInterrupt(ALRM_BTN), alarmISR, FALLING);
  attachInterrupt(digitalPinToInterrupt(UP_BTN),   upISR,    FALLING);
  attachInterrupt(digitalPinToInterrupt(DOWN_BTN), downISR,  FALLING);
  attachInterrupt(digitalPinToInterrupt(PIR_PIN),  pirISR,   RISING);

  startTimer(tickCb,    "tick1Hz",   1000000);
  startTimer(ledCb,     "led64Hz",   LED_PERIOD_US);       // hLed is set by now
  attachInterrupt(digitalPinToInterrupt(SOUND_PIN), soundISR,
                  SOUND_ACTIVE_LEVEL == HIGH ? RISING : FALLING);
}

void loop() {
  vTaskDelay(portMAX_DELAY);
}