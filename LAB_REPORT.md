# Chapter 12 Laboratory Report: Offline ESP32 Baby Monitor

| Report field | Entry |
| --- | --- |
| Student Name | Mark Louie Libre, Ariane Martin, Sofiah Mariell Silao |
| Course / Section | BCA152 - B186.1 |
| Repository URL | https://github.com/marklouielibre/baby-monitor |

## 1. Abstract and Laboratory Objectives

This laboratory builds an offline-first baby-cry monitor on a Classic ESP32. A digital I2S microphone supplies audio to an Edge Impulse TensorFlow Lite Micro classifier running on the device. Overlapping audio windows, time-domain guards against steady or rain-like noise, and multi-window voting determine when the baby-cry state changes. ESP RainMaker synchronizes that boolean state and raises an alert when crying begins. Audio inference remains local; RainMaker carries device state and alerts.

Objectives:

1. Connect an HW-906CD / INMP441 microphone to the ESP32 I2S peripheral.
2. Run the generated Edge Impulse classifier on rolling audio windows.
3. Reduce false cry reports from steady and rain-like background noise.
4. Report state changes through ESP RainMaker and verify the mobile-app view.
5. Observe event-only serial logs and document repeatable verification criteria.

## 2. Hardware and Software Environment

### Hardware

| Item | Specification / connection |
| --- | --- |
| MCU | Classic ESP32; firmware comments name ESP32-D0WDQ6 |
| Microphone | HW-906CD / INMP441 digital I2S MEMS module |
| BCK / SCK | ESP32 GPIO 26 |
| WS / WS-LRCLK | ESP32 GPIO 25 |
| SD | ESP32 GPIO 32 |
| L/R | GND |
| VDD | 3.3 V |
| GND | ESP32 GND |
| Network | Wi-Fi with internet access for RainMaker synchronization |

### Software and model

- ESP-IDF v4.4.6; the audio source links to the v4.4.6 ESP-IDF documentation.
- Visual Studio Code with the C/C++ extension. The repository's .vscode/c_cpp_properties.json points IntelliSense at build/compile_commands.json.
- ESP RainMaker components and mobile app.
- Included Edge Impulse SDK and generated TensorFlow Lite Micro model. model_metadata.h identifies a microphone model at 16,000 Hz with 16,000 raw samples, two output classes, compiled TFLite inference, int8 TFLite input/output, and a 36,851-byte largest arena requirement. Generated class order is crying then noise.
- The generated classifier threshold is 0.6; the application cry-window threshold is separately set to 0.88 in AppAudio.hpp.
- Root CMake obtains shared RainMaker, ESP-DSP, and chapter components through relative paths elsewhere in the book repository.

### Custom flash layout

sdkconfig.defaults targets esp32, selects 4 MB QIO flash, and selects the custom partition table at offset 0x8000. PSRAM is disabled.

| Name | Type | Subtype | Offset | Size |
| --- | --- | --- | --- | --- |
| nvs | data | nvs | 0x9000 | 24 KB |
| phy_init | data | phy | 0xf000 | 4 KB |
| factory | app | factory | 0x10000 | 0x200000 (2 MB) |
| fctry | data | nvs | blank in CSV | 0x6000 |

## 3. System Architecture and Firmware Design

### Source roles

- **main.cpp** creates audio, driver, RainMaker, and memory objects. It prints memory diagnostics, calls app_driver.init(), connects the audio state callback to AppRmaker::update, connects the RainMaker MQTT callback to AppAudio::notifyMqttConnected, starts RainMaker and Wi-Fi (POP_TYPE_RANDOM), starts the audio action task, and starts periodic memory monitoring.
- **AppAudio.hpp** configures I2S, captures and converts microphone samples, maintains the rolling window, runs the Edge Impulse classifier, rejects noise, votes across windows, changes the cry state, and writes status logs. State changes are passed to a callback supplied by main.cpp.
- **AppRmaker.hpp** creates node Baby node and device Cry sensor, with a read-only toggle parameter named Baby crying. It reports the parameter on state updates and raises the RainMaker alert crying when state is true. It registers for the RainMaker MQTT connected event.
- **AppMem.hpp** writes internal heap and PSRAM diagnostics at debug level. print() is called twice during startup; monitor() schedules the callback every 5,000,000 microseconds (5 seconds). PSRAM is disabled in project defaults.
- **AppDriver.hpp** is included by main.cpp; main.cpp constructs app::AppDriver and calls init(). The header is absent from the inspected checkout, and no other AppDriver definition was found. Its class behavior cannot be verified from the available source.

### Data flow

~~~text
HW-906CD / INMP441
        |
        | I2S: GPIO 26 BCK, GPIO 25 WS, GPIO 32 SD
        v
I2S0 stereo 32-bit reads
        |
        v
Right-shift 14, clamp to int16, choose louder L/R sample
        |
        v
16,000-sample ring buffer -- advance 8,000 samples each inference
        |
        v
RMS + crest-factor guard and 8-block envelope guard
        |
        v
Edge Impulse TFLite Micro classifier: crying / noise
        |
        v
4-window history and cry / quiet state transition
        |
        +----------------------> Event-only serial status with Cry % and Noise %
        |
        v
AppAudio callback -> AppRmaker parameter update
                         |
                         +----> ESP RainMaker cloud / mobile-app toggle
                         |
                         +----> "crying" alert when state becomes ON
~~~

Wi-Fi and RainMaker MQTT must connect before AppAudio starts its 15-second settle delay and begins microphone acquisition. The cloud receives a boolean cry state and alert; Cry/Noise percentages are local serial diagnostics.

**Source completeness note:** a fresh source build may fail at the AppDriver.hpp include because the file is missing. This report describes only the visible startup calls and does not infer the missing class's responsibilities.

## 4. Audio Pipeline and Rain-Rejection Engineering

### I2S capture and conversion

AppAudio::initI2S() configures I2S peripheral 0 as master receive at 16,000 samples per second, 32 bits per sample, right-left channel format, and standard I2S communication format. It uses interrupt level 1, four DMA buffers of 256 frames each, and disables APLL. Pins are BCK 26, WS 25, data-in 32; data-out is unused. The feed task reads pairs of 32-bit channel values. Each is converted using raw32 >> 14, clamped to signed 16-bit range [-32768, 32767], and the signed sample with greater absolute amplitude is kept as mono.

### Windowing and classifier inputs

The model metadata sets EI_CLASSIFIER_RAW_SAMPLE_COUNT and frequency to 16,000. At 16 kHz, one inference window represents one second of samples. The ring buffer becomes ready once full; subsequent inference requires at least AUDIO_BUFFER_SIZE / 2, or 8,000 new samples. Adjacent windows therefore overlap by 50% and advance nominally every 0.5 seconds. The classifier receives samples through an Edge Impulse signal callback.

### Time-domain rain and steady-noise guards

Both guards run on each one-second inference window:

1. **Window RMS and crest factor:** the firmware calculates RMS and peak amplitude. This guard passes only if RMS is at least 400.0 and peak_amplitude / RMS is at least 3.6 (MIN_CREST_FACTOR).
2. **Sub-block envelope modulation:** RMS is calculated for eight consecutive blocks of 2,000 samples. If minimum block RMS is greater than zero and max_block_rms / min_block_rms is below 1.8, the window is flagged as steady ambient noise.

The rain filter passes only when the crest-factor guard passes and the steady-ambient flag is false. A rejected window contributes a cry score of zero to history and cannot cast a cry vote, even if the raw classifier crying score is high.

### Multi-window voting and automatic reset

AppAudio reads class index 0 as crying and index 1 as noise. A valid cry vote requires the rain filter to pass and the current crying score to be at least 0.88. The history holds four scores. Crying starts only when the history is full, at least three of four scores are at least 0.88, and their average is at least 0.85.

While crying is active, five consecutive inference windows without a valid cry vote reset the state to quiet. A valid cry vote clears the quiet-window counter. Since windows advance by 0.5 seconds, five processed windows correspond nominally to about 2.5 seconds; scheduling and processing time affect wall-clock timing.

### MQTT startup settle and event logging

The action task polls for the RainMaker MQTT-connected callback, waits 15,000 ms after connection, allocates internal audio buffers, initializes I2S, and starts the feed task. Allocation failures are retried every 2,000 ms. Before inference, the firmware checks for the model's required largest contiguous arena, EI_CLASSIFIER_TFLITE_LARGEST_ARENA_SIZE = 36,851 bytes.

The firmware logs one initial monitoring status and then only cry-state transitions (classifier failures and other component diagnostics may still appear). Cry percentage is calculated as follows:

- While crying and the rain filter passes, the four-window mean is multiplied by 100; values at or above 0.95 display as 100.0.
- Otherwise, if the rain filter passes, Cry = (1 - noise_score) * 100.
- If the rain filter fails, Cry = 0.
- Noise is always 100 - Cry.

The transition formats are:

~~~text
Status: CRYING DETECTED | Cry: %.1f%% | Noise: %.1f%% | Baby crying: ON
Status: Noise / Quiet | Cry: %.1f%% | Noise: %.1f%% | Baby crying: OFF
~~~

The startup status in the ESP_LOGI format string is Status: Monitoring | Cry: 0.0%% | Noise: 100.0%% | Baby crying: OFF; serial output renders each escaped percent as one percent sign.

## 5. Experimental Setup and Verification Results

Wire the microphone as in Section 2. Provision Wi-Fi and complete RainMaker device setup before evaluating cloud synchronization. Record actual observations in the final column.

| Test | Procedure | Observed Result / Notes (expected pass criteria; record actual) |
| --- | --- | --- |
| (a) Startup monitoring baseline | Boot, connect/provision the device, and wait for RainMaker MQTT plus the settle delay. | **Expected:** one Monitoring line with Cry 0.0%, Noise 100.0%, Baby crying OFF. Actual line / timestamp: __________________ |
| (b) Continuous background / rain-noise rejection | Expose the mic to steady background noise or continuous rain-like sound without a cry. Observe serial and RainMaker state. | **Expected:** no CRYING DETECTED transition; toggle remains OFF. Sound/source and duration: __________________ |
| (c) Baby-cry detection and notification | Present a real baby-cry recording or controlled cry stimulus; observe serial and RainMaker. | **Expected:** qualifying votes produce one ON transition with Cry % and Noise %; RainMaker toggle becomes ON and raises the crying alert. Latency and scores: __________________ |
| (d) Post-cry automatic return to quiet | Stop the cry stimulus and wait for five inference windows without a valid cry vote. | **Expected:** one Noise / Quiet line with Cry % and Noise %, Baby crying OFF; RainMaker toggle returns OFF. Elapsed time: __________________ |
| (e) ESP RainMaker app synchronization | Keep the app connected while repeating cry ON and quiet OFF transitions. | **Expected:** Cry sensor and Baby crying toggle reflect ON/OFF; an alert is generated for the ON transition. App/device status: __________________ |

These entries are verification criteria, not claimed measurements. Record observed values, test conditions, and deviations after running each test.

## 6. Challenges Encountered and Troubleshooting

### Background rain caused false cry triggers

Continuous rain-like audio can produce classifier scores resembling crying. The firmware uses an RMS and crest-factor guard (RMS >= 400.0, crest factor >= 3.6), an eight-sub-block envelope guard that flags steady sound when the max/min block RMS ratio is below 1.8, and four-window voting requiring three high scores plus a mean of at least 0.85. Rejected windows add zero cry evidence.

### Serial console log spam

Logging each inference window obscures useful transitions. The implementation prints the monitoring baseline once and writes Cry/Noise percentages only when the cry state changes ON or OFF. Classifier failures and component warnings may still be logged.

### ESP-IDF terminal environment and NVS provisioning

Run export.ps1 in the ESP-IDF v4.4.6 PowerShell environment before invoking idf.py; otherwise IDF tools and environment variables may not be available. Use idf.py flash for routine updates so Wi-Fi provisioning in NVS is retained. idf.py erase-flash clears NVS and requires provisioning again.

### VS Code C/C++ IntelliSense include errors

ESP-IDF resolves component includes and compiler definitions during configuration. The repository's .vscode/c_cpp_properties.json uses build/compile_commands.json so IntelliSense can use generated include paths and flags. Run an ESP-IDF configure/build step before relying on that database.

### Incomplete AppDriver source in this checkout

main.cpp includes AppDriver.hpp and constructs app::AppDriver, but no AppDriver.hpp or AppDriver definition exists in this checkout. Restore the matching project header before a clean build; its intended initialization work cannot be inferred from the call site alone.

## 7. Conclusion and Future Improvements

The Chapter 12 design combines local Edge Impulse inference, overlapping audio capture, time-domain rain/steady-noise rejection, temporal voting, and RainMaker state reporting. The test matrix provides observable pass criteria for baseline behavior, noise rejection, detection, automatic reset, and mobile-app synchronization.

Future work can collect repeatable measurements across microphone placements and representative household noise, record detection/reset latency and false-trigger rates, and tune thresholds against measured conditions. A complete reproducible build also requires restoring the missing AppDriver.hpp used by main.cpp.
