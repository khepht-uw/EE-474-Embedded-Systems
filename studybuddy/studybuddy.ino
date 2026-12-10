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
#define SDA_PIN   14
#define SCL_PIN   13
#define LCD_ADDR  0x27
#define BUZZER_PIN
#define LEDR_PIN
#define TRANS_LED
#define MORET_BTN
#define LESST_BTN
#define ALRM_BTN


//GLOBALS
LiquidCrystal_I2C lcd(LCD_ADDR, LCD_COLS, LCD_ROWS);

void setup() {
  // put your setup code here, to run once:

}

void loop() {
  // put your main code here, to run repeatedly:

}
