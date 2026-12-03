# ESP32-S3 FreeRTOS Light Monitor (lab4part2.2)

## Overview

This project samples a light-dependent resistor (LDR) on an ESP32-S3 every 500 ms, computes a 5-sample simple moving average (SMA), shows the raw reading and the SMA on a 16x2 I2C LCD, logs changes to the serial port, and flashes an LED three times when the SMA is above 3800 or below 300. A low-priority background task also searches for primes from 2 to 5000 and prints each one to the serial port. Work is split across the two cores with FreeRTOS tasks pinned by `xTaskCreatePinnedToCore`: Core 0 runs the light detector and the LCD display task, and Core 1 runs the anomaly alarm and the prime calculation task. The detector shares its latest values with the other tasks through a mutex-protected pair of variables and wakes the display and alarm tasks with one binary semaphore each.

## Architecture

```mermaid
flowchart TB
    LDR["LDR sensor (GPIO 4)"]
    LCD["LCD 16x2 (I2C address 0x27)"]
    LED["LED (GPIO 5)"]
    UART["Serial port (115200 baud)"]

    subgraph Core0["Core 0"]
        Det["lightDetectorTask (priority 3)"]
        Disp["lightLevelDisplayTask (priority 2)"]
    end

    subgraph Core1["Core 1"]
        Alarm["anomalyAlarmTask (priority 3)"]
        Prime["primeCalculationTask (priority 1)"]
    end

    Data["Shared data: latestLightReading, latestSMA"]
    DataMx["lightDataMutex"]
    DispSem["displayDataReady (binary semaphore)"]
    AlarmSem["alarmDataReady (binary semaphore)"]
    SerMx["serialMutex"]

    Det -->|"reads"| LDR
    Det -->|"waits"| DataMx
    Det -->|"writes"| Data
    Det -->|"signals"| DispSem
    Det -->|"signals"| AlarmSem

    Disp -->|"waits"| DispSem
    Disp -->|"waits"| DataMx
    Disp -->|"reads"| Data
    Disp -->|"writes"| LCD

    Alarm -->|"waits"| AlarmSem
    Alarm -->|"waits"| DataMx
    Alarm -->|"reads"| Data
    Alarm -->|"writes"| LED

    Disp & Alarm & Prime -->|"waits"| SerMx
    Disp & Alarm & Prime -->|"writes"| UART
```

The code uses no task notifications and no timer ISRs. The only synchronization primitives are the four FreeRTOS semaphore or mutex objects shown above.

## Tasks

| Task | Core | Priority | Stack (bytes) | How it is paced (delay / notification / semaphore / ISR) | Shared data used |
|------|------|----------|---------------|-----------------------------------------------------------|------------------|
| `lightDetectorTask` (name "LightDetector") | 0 | 3 | 4096 | Delay: `vTaskDelayUntil` with a 500 ms period | Writes `latestLightReading` and `latestSMA` under `lightDataMutex`; gives `displayDataReady` and `alarmDataReady` |
| `lightLevelDisplayTask` (name "LightDisplay") | 0 | 2 | 4096 | Semaphore: blocks on `displayDataReady` | Reads `latestLightReading` and `latestSMA` under `lightDataMutex`; uses `serialMutex` |
| `anomalyAlarmTask` (name "AnomalyAlarm") | 1 | 3 | 4096 | Semaphore: blocks on `alarmDataReady`; also `vTaskDelay` of 250 ms and 2000 ms while flashing | Reads `latestSMA` under `lightDataMutex`; uses `serialMutex` |
| `primeCalculationTask` (name "PrimeCalc") | 1 | 1 | 4096 | None: runs continuously and calls `taskYIELD()` after each number; deletes itself after 5000 | Uses `serialMutex` only |

!!! note "Arduino loop task"
    `setup()` and `loop()` run in the Arduino core's own `loopTask`, which this code does not create. Its core and priority come from the Arduino-ESP32 build configuration and cannot be determined from this file. After `setup()` finishes, `loop()` only calls `vTaskDelay(portMAX_DELAY)`.

## Synchronization

```mermaid
sequenceDiagram
    participant Det as lightDetectorTask
    participant LDR as LDR on GPIO 4
    participant Mx as lightDataMutex
    participant DS as displayDataReady
    participant AS as alarmDataReady
    participant Disp as lightLevelDisplayTask
    participant LCD as LCD
    participant Alarm as anomalyAlarmTask
    participant LED as LED on GPIO 5
    participant SMx as serialMutex

    Det->>LDR: analogRead
    Det->>Det: update 5-sample window and compute SMA
    Det->>Mx: take
    Det->>Det: write latestLightReading and latestSMA
    Det->>Mx: give
    Det->>DS: give (signals display task)
    Det->>AS: give (signals alarm task)
    Det->>Det: vTaskDelayUntil 500 ms

    DS-->>Disp: take succeeds
    Disp->>Mx: take
    Disp->>Disp: copy light and SMA
    Disp->>Mx: give
    alt light or SMA differs from last displayed values
        Disp->>LCD: setCursor and print both rows
        Disp->>SMx: take
        Disp->>Disp: Serial print Light and SMA
        Disp->>SMx: give
    else values unchanged
        Disp->>Disp: skip LCD and serial output
    end

    AS-->>Alarm: take succeeds
    Alarm->>Mx: take
    Alarm->>Alarm: copy SMA
    Alarm->>Mx: give
    alt SMA above 3800 or below 300
        Alarm->>SMx: take
        Alarm->>Alarm: Serial print Anomaly detected
        Alarm->>SMx: give
        loop 3 flashes
            Alarm->>LED: HIGH for 250 ms then LOW
            Alarm->>Alarm: wait 2000 ms after flashes 1 and 2 only
        end
    else SMA in range
        Alarm->>Alarm: go back to waiting on alarmDataReady
    end
```

`lightDataMutex` protects the pair `latestLightReading` and `latestSMA` so a reader never sees a reading from one sample paired with an SMA from another. `displayDataReady` and `alarmDataReady` are separate binary semaphores, each used as an event flag, so the detector can wake both consumers after every sample; a binary semaphore holds at most one pending signal, so repeated gives before a take are merged into one. `serialMutex` ensures that each multi-part `Serial.print` sequence from the display, alarm, and prime tasks is written without another task's output interleaved in the middle of it.

## Measured Behavior

| Quantity | Value | Unit | Source |
|----------|-------|------|--------|
| Sample period | 500 | ms | `SAMPLE_PERIOD_MS` in code |
| Alarm flash on-time | 250 | ms | `ALARM_FLASH_MS` in code |
| Alarm pause between flashes | 2000 | ms | `ALARM_GAP_MS` in code |
| Alarm total duration per trigger | 4750 | ms | 3 x 250 ms flashes + 2 x 2000 ms pauses, from the code's delays |
| Anomaly thresholds | SMA > 3800 or SMA < 300 | ADC counts (12-bit, 0 to 4095) | `ANOMALY_HIGH` and `ANOMALY_LOW` in code |
| SMA window size | 5 | samples | Array size in `lightDetectorTask` |
| Prime search range | 2 to 5000 | integers | `PRIME_LIMIT` in code |
| Actual measured sample-to-sample jitter | Not measured | n/a | n/a |
| LCD update latency | Not measured | n/a | n/a |
| Stack high-water marks | Not measured | n/a | n/a |
| CPU load per core | Not measured | n/a | n/a |
| Time for the prime task to finish | Not measured | n/a | n/a |

!!! note "Derived values"
    The 4750 ms alarm duration is computed from the delays in the code, not measured with an instrument.

## Function Reference

### lightDetectorTask

- **Purpose:** Reads the LDR once per period, maintains a 5-element circular window, computes the integer average (SMA), stores both values in the shared variables, and signals the display and alarm tasks. On the first pass it fills the whole window with the first real reading so the SMA does not include startup zeros.
- **Parameters:** `void *arg`, unused.
- **Return value:** None. The function never returns.
- **Called by:** FreeRTOS, as the entry point of the "LightDetector" task created in `setup()` on Core 0.
- **Thread-safety notes:** Takes `lightDataMutex` before writing the shared values and releases it before giving the two semaphores. The window array is local to the task and is not shared. The mutex take uses `portMAX_DELAY`; the semaphore gives only happen if the take succeeded.

### lightLevelDisplayTask

- **Purpose:** Waits for a new sample, copies the latest values, and updates both LCD rows and the serial log only if the raw reading or the SMA differs from what was last displayed.
- **Parameters:** `void *arg`, unused.
- **Return value:** None. The function never returns.
- **Called by:** FreeRTOS, as the entry point of the "LightDisplay" task on Core 0.
- **Thread-safety notes:** Copies the shared values while holding `lightDataMutex` and releases it before touching the LCD or serial port. Serial output is wrapped in `serialMutex`. The LCD is not protected by a mutex; after `setup()` finishes this task is the only one that uses it.

### anomalyAlarmTask

- **Purpose:** Waits for a new sample, copies the latest SMA, and if it is above 3800 or below 300, prints an anomaly message and flashes the LED three times (250 ms on, 2000 ms off between flashes).
- **Parameters:** `void *arg`, unused.
- **Return value:** None. The function never returns.
- **Called by:** FreeRTOS, as the entry point of the "AnomalyAlarm" task on Core 1.
- **Thread-safety notes:** Reads the SMA under `lightDataMutex` and prints under `serialMutex`. The LED pin is configured as an output at the start of this task, and also in `setup()`. While the task is flashing (4750 ms) it is not waiting on `alarmDataReady`, so new signals are merged into at most one pending signal.

### isPrime

- **Purpose:** Tests whether a 32-bit unsigned integer is prime by trial division by odd divisors up to the square root (written as `divisor <= number / divisor`).
- **Parameters:** `uint32_t number`, the value to test.
- **Return value:** `bool`: `true` if the number is prime, `false` otherwise (numbers below 2 and even numbers other than 2 return `false`).
- **Called by:** `primeCalculationTask`, on Core 1.
- **Thread-safety notes:** Pure function with no shared state; safe to call from any task.

### primeCalculationTask

- **Purpose:** Loops from 2 to `PRIME_LIMIT` (5000), prints each prime found to the serial port, yields after each number, and deletes itself when done.
- **Parameters:** `void *arg`, unused.
- **Return value:** None. It ends by calling `vTaskDelete(nullptr)` rather than returning.
- **Called by:** FreeRTOS, as the entry point of the "PrimeCalc" task on Core 1.
- **Thread-safety notes:** Serial output is wrapped in `serialMutex`. It uses no other shared data.

### setup

- **Purpose:** Initializes serial output at 115200 baud, sets the ADC to 12-bit resolution, configures the LDR and LED pins, initializes I2C and the LCD (showing "Light monitor"), creates the mutexes and binary semaphores, and creates the four pinned tasks. If object or task creation fails, it prints an error and loops forever.
- **Parameters:** None.
- **Return value:** None.
- **Called by:** The Arduino-ESP32 core's `loopTask`, once at startup.
- **Thread-safety notes:** Runs before the application tasks exist, so its LCD and serial use is not guarded. The task-creation failure message is printed without `serialMutex` while some tasks may already be running.

### loop

- **Purpose:** Intentionally idle; all work is done by the pinned tasks. It calls `vTaskDelay(portMAX_DELAY)` so the Arduino loop task blocks.
- **Parameters:** None.
- **Return value:** None.
- **Called by:** The Arduino-ESP32 core's `loopTask`, repeatedly.
- **Thread-safety notes:** Touches no shared data.

## Known Limitations

- The file header fields "Description" and the version "Changes" are empty, so they say nothing about the intended behavior.
- The comment in `primeCalculationTask` says `taskYIELD()` lets "other tasks" run. In FreeRTOS, `taskYIELD()` only switches to another ready task of equal or higher priority on the same core. The prime task never blocks, so lower-priority work on Core 1, including the idle task, may be starved. Whether this triggers a watchdog depends on the build configuration and was not verified.
- The alarm task cannot react to samples while it is flashing (4750 ms, about 9.5 sample periods). The binary semaphore keeps only one pending signal, so intermediate samples are not checked individually. If the SMA is still out of range when the flash sequence ends, the pending signal makes the sequence start again right away, with no pause between sequences.
- The constant `ALARM_GAP_MS` is applied only between flashes (after flashes 1 and 2), not after the third flash.
- The display task logs to serial only when the raw reading or SMA changes, so repeated identical samples are not logged.
- The LCD padding strings can write more characters than the 16 visible columns on row 0 (for example "Light: 4095" followed by 6 spaces is 17 characters). The visible effect was not verified.
- Stack sizes of 4096 bytes are fixed values in code; they were not checked against actual stack usage.
- The code does not set the ADC attenuation, so the input range depends on the Arduino-ESP32 default, which is not stated in this code.
- `pinMode(LED_PIN, OUTPUT)` and `digitalWrite(LED_PIN, LOW)` are executed both in `setup()` and at the start of `anomalyAlarmTask`; the second set is redundant.
- No return values from `lcd.init()` or `Wire.begin()` are checked, so an LCD or I2C failure would go unreported.
- The core and priority of the Arduino `loopTask` are not set by this code and are therefore unknown from the source alone.

## Verification Checklist

| Claim | Section | Verified by | Correct? |
|-------|---------|-------------|----------|
| The LDR is read on GPIO 4 | Architecture | | |
| The LED is on GPIO 5 | Architecture | | |
| The LCD is on I2C address 0x27 and is 16x2 | Architecture | | |
| SDA is GPIO 14 and SCL is GPIO 13 | Function Reference (setup) | | |
| Serial baud rate is 115200 | Architecture | | |
| `lightDetectorTask` runs on Core 0 at priority 3 | Tasks | | |
| `lightLevelDisplayTask` runs on Core 0 at priority 2 | Tasks | | |
| `anomalyAlarmTask` runs on Core 1 at priority 3 | Tasks | | |
| `primeCalculationTask` runs on Core 1 at priority 1 | Tasks | | |
| Every task has a 4096-byte stack | Tasks | | |
| The detector is paced with `vTaskDelayUntil` at 500 ms | Tasks | | |
| The display task is paced by `displayDataReady` | Tasks | | |
| The alarm task is paced by `alarmDataReady` and uses delays of 250 ms and 2000 ms while flashing | Tasks | | |
| There are no task notifications and no timer ISRs in the code | Architecture | | |
| Sample period is 500 ms | Measured Behavior | | |
| Alarm flash on-time is 250 ms | Measured Behavior | | |
| Alarm pause between flashes is 2000 ms | Measured Behavior | | |
| Alarm total duration per trigger is 4750 ms | Measured Behavior | | |
| Anomaly thresholds are SMA > 3800 or SMA < 300 | Measured Behavior | | |
| SMA window size is 5 samples | Measured Behavior | | |
| Prime search range is 2 to 5000 | Measured Behavior | | |
| ADC resolution is set to 12 bits (0 to 4095) | Measured Behavior | | |
| The alarm flashes three times with a pause only after flashes 1 and 2 | Synchronization | | |
| 4750 ms is about 9.5 sample periods | Known Limitations | | |
| The overview example "Light: 4095" plus 6 spaces is 17 characters | Known Limitations | | |
| The first-sample window seeding uses the first real reading | Function Reference | | |