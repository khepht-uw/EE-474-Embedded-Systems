#include <Wire.h>
#include <LiquidCrystal_I2C.h>

// DEFINES
#define LED_PIN   5
#define SDA_PIN   14
#define SCL_PIN   13
#define LCD_ADDR  0x27
#define LCD_COLS  16
#define LCD_ROWS  2
#define TASK_CORE 0

// Total times for tasks
const TickType_t ledTaskExecutionTime = 500 / portTICK_PERIOD_MS;      // 500 ms
const TickType_t counterTaskExecutionTime = 2000 / portTICK_PERIOD_MS; // 2 seconds
const TickType_t alphabetTaskExecutionTime = 13000 / portTICK_PERIOD_MS; // 13 seconds

// Remaining Execution Times
volatile TickType_t remainingLedTime = ledTaskExecutionTime;
volatile TickType_t remainingCounterTime = counterTaskExecutionTime;
volatile TickType_t remainingAlphabetTime = alphabetTaskExecutionTime;

// Task handles
TaskHandle_t ledTaskHandle = NULL;
TaskHandle_t counterTaskHandle = NULL;
TaskHandle_t alphabetTaskHandle = NULL;
TaskHandle_t schedulerTaskHandle = NULL;

// Initialize the LCD
LiquidCrystal_I2C lcd(LCD_ADDR, LCD_COLS, LCD_ROWS);

// Function prototypes
void ledTask(void *arg);
void counterTask(void *arg);
void alphabetTask(void *arg);
void scheduleTasks(void *arg);

void setup() {
  // Initialize serial communication
  Serial.begin(115200);

  // Initialize the LCD
  Wire.begin(SDA_PIN, SCL_PIN);
  lcd.begin(LCD_COLS, LCD_ROWS);
  lcd.backlight();

  // Create tasks and pin them to core 0
  xTaskCreatePinnedToCore(
    ledTask,
    "LED Task",
    1024,
    NULL,
    1,
    &ledTaskHandle,
    TASK_CORE
  );

  xTaskCreatePinnedToCore(
    counterTask,
    "Counter Task",
    1024,
    NULL,
    1,
    &counterTaskHandle,
    TASK_CORE
  );

  xTaskCreatePinnedToCore(
    alphabetTask,
    "Alphabet Task",
    1024,
    NULL,
    1,
    &alphabetTaskHandle,
    TASK_CORE
  );

  xTaskCreatePinnedToCore(
    scheduleTasks,
    "Scheduler Task",
    1024,
    NULL,
    2,
    &schedulerTaskHandle,
    TASK_CORE
  );
}

void loop() {
  // Empty loop
}

void ledTask(void *arg) {
  pinMode(LED_PIN, OUTPUT);
  while (true) {
    digitalWrite(LED_PIN, HIGH);
    vTaskDelay(remainingLedTime);
    digitalWrite(LED_PIN, LOW);
    vTaskDelay(remainingLedTime);
    remainingLedTime = ledTaskExecutionTime; // Reset remaining time
  }
}

void counterTask(void *arg) {
  int counter = 1;
  while (true) {
    lcd.clear();
    lcd.setCursor(0, 0);
    lcd.print("Counter: ");
    lcd.print(counter);
    counter++;
    if (counter > 20) {
      counter = 1;
    }
    vTaskDelay(remainingCounterTime);
    remainingCounterTime = counterTaskExecutionTime; // Reset remaining time
  }
}

void alphabetTask(void *arg) {
  char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
  while (true) {
    for (int i = 0; i < 26; i++) {
      Serial.print(alphabet[i]);
      vTaskDelay(1000 / portTICK_PERIOD_MS); // Delay for readability
    }
    Serial.println();
    remainingAlphabetTime = alphabetTaskExecutionTime; // Reset remaining time
  }
}

void scheduleTasks(void *arg) {
  while (true) {
    // Determine the task with the shortest remaining time
    if (remainingLedTime <= remainingCounterTime && remainingLedTime <= remainingAlphabetTime) {
      vTaskResume(ledTaskHandle);
      vTaskSuspend(counterTaskHandle);
      vTaskSuspend(alphabetTaskHandle);
    } else if (remainingCounterTime <= remainingLedTime && remainingCounterTime <= remainingAlphabetTime) {
      vTaskResume(counterTaskHandle);
      vTaskSuspend(ledTaskHandle);
      vTaskSuspend(alphabetTaskHandle);
    } else {
      vTaskResume(alphabetTaskHandle);
      vTaskSuspend(ledTaskHandle);
      vTaskSuspend(counterTaskHandle);
    }
    vTaskDelay(100 / portTICK_PERIOD_MS); // Small delay to avoid busy-waiting
  }
}