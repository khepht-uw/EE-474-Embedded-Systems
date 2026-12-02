// Filename: lab4part1.ino
// Author: Ephraim Tran & Benjamin Hoang
// Date: 12/1/2026
// Description: 

// Version 1.0
// Author: Ephraim Tran & Benjamin Hoang
// Date: 12/1/2026
// Changes:

//INCLUDES
#include <Wire.h>
#include <LiquidCrystal_I2C.h>

//DEFINES
#define LED_PIN   5
#define SDA_PIN   14
#define SCL_PIN   13
#define LCD_ADDR  0x27
#define LCD_COLS  16
#define LCD_ROWS  2

//GLOBALS
LiquidCrystal_I2C lcd(LCD_ADDR, LCD_COLS, LCD_ROWS);
bool ledState = false;

// Total times for tasks
const TickType_t ledTaskExecutionTime = 500 / portTICK_PERIOD_MS;      // 500 ms
const TickType_t counterTaskExecutionTime = 2000 / portTICK_PERIOD_MS; // 2 seconds
const TickType_t alphabetTaskExecutionTime = 13000 / portTICK_PERIOD_MS; // 13 seconds
// Remaining Execution Times
volatile TickType_t remainingLedTime = ledTaskExecutionTime;
volatile TickType_t remainingCounterTime = counterTaskExecutionTime;
volatile TickType_t remainingAlphabetTime = alphabetTaskExecutionTime;

const TickType_t executionInterval = 100 / portTICK_PERIOD_MS; //Runtime before suspension (slice/quantum)

TaskHandle_t ledTaskHandle;
TaskHandle_t counterTaskHandle;
TaskHandle_t alphabetTaskHandle;


void ledTask(void *arg) {
   // TODO: Blink an LED and update remaining time for this task
   while (1) {
      ledState = !ledState;
      digitalWrite(LED_PIN, ledState);

      // Update remaining time
      if (remainingLedTime >= executionInterval) {
         remainingLedTime -= executionInterval;
      } else {
         remainingLedTime = 0;
      }
      vTaskDelay(executionInterval);
      vTaskSuspend(NULL);
   }
}


void counterTask(void *arg) {
 // TODO: Print out an incrementing counter to your LCD, and 
 //       update remaining time for this task
   int count = 1;
   while (1) {
      lcd.clear();
      lcd.setCursor(0, 0);
      lcd.print(count);
      count++;

      if (remainingCounterTime >= executionInterval) {
         remainingCounterTime -= executionInterval;
      } else {
         remainingCounterTime = 0;
      }
      vTaskDelay(executionInterval);
      vTaskSuspend(NULL);
   }
}


void alphabetTask(void *arg) {
 // TODO: Print out the alphabet to Serial, and update remaining
 //       time for this task
   while (1) {
      if (remainingAlphabetTime >= executionInterval) {

      }
   }
}


void scheduleTasks(void *arg) {
   // TODO: Implement SRTF scheduling logic. This function should select the task with 
   //       the shortest remaining time and run it. Once a task completes it should 
   //       reset its remaining time.
}


void setup() {
   Serial.begin(115200);

   pinMode(LED_PIN, OUTPUT);
   digitalWrite(LED_PIN, LOW);

   Wire.begin(SDA_PIN, SCL_PIN);
   lcd.init();
   lcd.backlight();
   lcd.clear();
   // TODO: Create 4 tasks and pin them to core 0:
   //          1. A scheduler that handles the scheduling of the other three tasks
   //          2. Blink an LED
   //          3. Print a counter to the LCD
   //          4. Print the alphabet to Serial
   
}
void loop() {}
