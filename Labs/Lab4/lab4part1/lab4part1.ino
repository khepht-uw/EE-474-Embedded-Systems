// Filename: lab4part1.ino
// Author: Ephraim Tran & Benjamin Hoang
// Date: 12/1/2026
// Description: This program implements a simple task
// scheduler using FreeRTOS on an ESP32. It creates
// three tasks: one to blink an LED, one to print a
// counter to an LCD, and one to print the alphabet to
// Serial. The scheduler manages the execution of these
// tasks based on their remaining execution time,
// ensuring that each task gets a fair share of CPU time (SRTF).

// Version 2.2
// Author: Ephraim Tran & Benjamin Hoang
// Date: 12/1/2026
// Changes: Added addresses to tasks created in setup, added TaskSuspend at the top of
//          each task, create scheduler last in setup, changed task priority to be
//          lower than scheduler, implemented notifcations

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
int count = 1;
char letter = 'A';

// Total times for tasks
const TickType_t ledTaskExecutionTime = 500 / portTICK_PERIOD_MS;      // 500 ms
const TickType_t counterTaskExecutionTime = 2000 / portTICK_PERIOD_MS; // 2 seconds
const TickType_t alphabetTaskExecutionTime = 13000 / portTICK_PERIOD_MS; // 13 seconds
// Remaining Execution Times
volatile TickType_t remainingLedTime = ledTaskExecutionTime;
volatile TickType_t remainingCounterTime = counterTaskExecutionTime;
volatile TickType_t remainingAlphabetTime = alphabetTaskExecutionTime;

const TickType_t executionInterval = 100 / portTICK_PERIOD_MS; //Runtime before suspension (slice/quantum)

TaskHandle_t ledTaskHandle = NULL;
TaskHandle_t counterTaskHandle = NULL;
TaskHandle_t alphabetTaskHandle = NULL;
TaskHandle_t scheduleTasksHandle = NULL;

// Name: ledTask
// Description: Blink an LED and update remaining time for this task
// Parameters: void *arg - pointer to arguments passed to the task (not used in this case)
// Returns: nothing (void)
void ledTask(void *arg) {
   // TODO: Blink an LED and update remaining time for this task
   vTaskSuspend(NULL);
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
      xTaskNotifyGive(scheduleTasksHandle);
      vTaskSuspend(NULL);
   }
}

// Name: counterTask
// Description: Print out an incrementing counter to your LCD, and update remaining time for this task
// Parameters: void *arg - pointer to arguments passed to the task (not used in this case)
// Returns: nothing (void)
void counterTask(void *arg) {
 // TODO: Print out an incrementing counter to your LCD, and 
 //       update remaining time for this task
   vTaskSuspend(NULL);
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
      xTaskNotifyGive(scheduleTasksHandle);
      vTaskSuspend(NULL);
   }
}

// Name: alphabetTask
// Description: Print out the alphabet to Serial, and update remaining
//       time for this task
// Parameters: void *arg - pointer to arguments passed to the task (not used in this case)
// Returns: nothing (void)
void alphabetTask(void *arg) {
   vTaskSuspend(NULL);
   while (1) {
      Serial.println(letter);
      letter++;
      if (letter > 'Z') {
         letter = 'A';
         Serial.println();
         }

      if (remainingAlphabetTime >= executionInterval*5) {
         remainingAlphabetTime -= executionInterval*5; // Alphabet task takes 5x longer
      } else {                                         // than the other 2 because it's
         remainingAlphabetTime = 0;                    // alloted so much more time.
      }
      vTaskDelay(executionInterval*5);
      xTaskNotifyGive(scheduleTasksHandle);
      vTaskSuspend(NULL);
   }
}

// Name: scheduleTasks
// Description: Schedule the execution of the three tasks based on their remaining time
// Parameters: void *arg - pointer to arguments passed to the task (not used in this case)
// Returns: nothing (void)
void scheduleTasks(void *arg) {
    while (1) {
        if (remainingLedTime == 0 && remainingCounterTime == 0 && remainingAlphabetTime == 0) {
            remainingLedTime = ledTaskExecutionTime;
            remainingCounterTime = counterTaskExecutionTime;
            remainingAlphabetTime = alphabetTaskExecutionTime;

            count = 1;
            letter = 'A';
        }

        // Find task with shortest remaining time
        TaskHandle_t nextTask = NULL;
        TickType_t minTime = portMAX_DELAY;

        if (remainingLedTime > 0 && remainingLedTime < minTime) {
            minTime = remainingLedTime;
            nextTask = ledTaskHandle;
        }

        if (remainingCounterTime > 0 && remainingCounterTime < minTime) {
            minTime = remainingCounterTime;
            nextTask = counterTaskHandle;
        }

        if (remainingAlphabetTime > 0 && remainingAlphabetTime < minTime) {
            minTime = remainingAlphabetTime;
            nextTask = alphabetTaskHandle;
        }

        // Resume selected task
        if (nextTask != NULL) {
            vTaskResume(nextTask);

            // Wait until worker notifies scheduler
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        }
    }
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
   xTaskCreatePinnedToCore(ledTask, "LED Task", 2048, NULL, 1, &ledTaskHandle, 0);
   xTaskCreatePinnedToCore(counterTask, "Counter Task", 2048, NULL, 1, &counterTaskHandle, 0);
   xTaskCreatePinnedToCore(alphabetTask, "Alphabet Task", 2048, NULL, 1, &alphabetTaskHandle, 0);
   xTaskCreatePinnedToCore(scheduleTasks, "Scheduler", 2048, NULL, 2, &scheduleTasksHandle, 0);
}
void loop() {}