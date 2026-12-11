// Filename: studybuddy.ino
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
#include <freertos/semphr.h>
#include "esp_timer.h"

// DEFINES
#define SDA_PIN     14
#define SCL_PIN     13
#define BUZZER_PIN  1
#define LEDR_PIN    19
#define MOSFET_GATE 42
#define ALRM_BTN    4
#define UP_BTN      5
#define DOWN_BTN    6


//GLOBALS
const uint8_t LCD_ADDR = 0x27; // I2C address of the LCD
const uint8_t LCD_COLS = 16;
const uint8_t LCD_ROWS = 2;

LiquidCrystal_I2C lcd(LCD_ADDR, LCD_COLS, LCD_ROWS);

void setup() {
  // put your setup code here, to run once:
  pinMode(MOSFET_GATE, OUTPUT);

  // Start with the MOSFET OFF
  digitalWrite(MOSFET_GATE, LOW);

  Serial.begin(115200);
  Serial.println("MOSFET LED Test Starting!");
}

void loop() {
digitalWrite(MOSFET_GATE, HIGH);
delay(1000);

digitalWrite(MOSFET_GATE, LOW);
delay(1000);
}
