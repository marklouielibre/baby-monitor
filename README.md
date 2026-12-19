# Offline ESP32 Baby Monitor

An offline-first baby-cry monitor for the Classic ESP32. It runs an Edge Impulse TensorFlow Lite Micro audio classifier locally, rejects steady and rain-like noise with time-domain checks, and reports cry-state events through ESP RainMaker. Audio inference does not depend on a cloud service; Wi-Fi and RainMaker carry device synchronization and alerts.

## Key features

- On-device audio inference using the included Edge Impulse model and SDK.
- A 16 kHz, 16,000-sample window advanced by 8,000 samples for 50% overlap.
- Two time-domain rain/steady-noise guards: minimum RMS plus crest factor, and eight-block envelope modulation.
- Multi-window voting before a cry state is accepted, with automatic return to quiet.
- Event-only serial Cry and Noise percentage logs at startup and state transitions.
- ESP RainMaker read-only “Baby crying” toggle and a “crying” alert when crying begins.

## Hardware

- Classic ESP32 board (the firmware comments identify ESP32-D0WDQ6).
- HW-906CD / INMP441 I2S MEMS microphone.
- USB cable for power, programming, and serial monitoring.
- Wi-Fi access for RainMaker provisioning and cloud synchronization.

| Microphone pin | Classic ESP32 connection |
| --- | --- |
| BCK / SCK | GPIO 26 |
| WS / WS-LRCLK | GPIO 25 |
| SD | GPIO 32 |
| L/R | GND |
| VDD | 3.3 V |
| GND | GND |

The firmware reads stereo I2S and forms each mono sample from whichever left/right sample has the larger absolute amplitude. Connect microphone and ESP32 grounds together.

## Software prerequisites

- ESP-IDF v4.4.6 and its Windows PowerShell environment.
- Visual Studio Code (the repository includes C/C++ IntelliSense configuration).
- ESP RainMaker mobile app and a Wi-Fi network for setup and cloud alerts.
- The included Edge Impulse SDK, model, and model parameters.

## Build, flash, and monitor (Windows PowerShell)

Open an ESP-IDF v4.4.6 PowerShell, or run the export script from the ESP-IDF installation directory so its environment is loaded in the current shell:

~~~powershell
.\export.ps1
Set-Location "C:\path\to\ch12\baby_monitor"
idf.py build
idf.py flash monitor
~~~

If several serial ports are connected, specify the board's port, for example: idf.py -p COM5 flash monitor.

Avoid idf.py erase-flash during routine firmware updates. idf.py flash updates firmware while preserving NVS Wi-Fi provisioning data; erase-flash clears flash, including those credentials, so the device must be provisioned again. Use erase-flash only when a clean reset is intended.

**Checkout note:** main.cpp includes AppDriver.hpp and calls app_driver.init(), but main/AppDriver.hpp is absent from this checkout. Restore the intended header before expecting a clean build; its behavior cannot be described from the files present here.

## Expected event-only serial output

The startup line is fixed in the firmware. Cry and quiet values below are illustrative; actual classifier output varies. Noise is calculated as 100 minus Cry.

~~~text
I (xxxxx) AppAudio: Status: Monitoring | Cry: 0.0% | Noise: 100.0% | Baby crying: OFF
I (xxxxx) AppAudio: Status: CRYING DETECTED | Cry: 92.0% | Noise: 8.0% | Baby crying: ON
I (xxxxx) AppAudio: Status: Noise / Quiet | Cry: 12.0% | Noise: 88.0% | Baby crying: OFF
~~~

The firmware emits the initial status after RainMaker MQTT connects and the startup settle period expires. It then writes the cry and quiet lines on state transitions instead of every inference.

## Repository layout

~~~text
baby_monitor/
├── CMakeLists.txt              # ESP-IDF project and component paths
├── partitions.csv              # Custom 4 MB flash partition table
├── sdkconfig.defaults          # ESP32 target and build defaults
├── sdkconfig                   # Local ESP-IDF configuration
├── dependencies.lock           # ESP-IDF component dependency lock
├── main/
│   ├── main.cpp                # Entry point and component wiring
│   ├── CMakeLists.txt          # Firmware component and model sources
│   ├── AppAudio.hpp            # I2S capture, inference, filtering, state
│   ├── AppRmaker.hpp           # RainMaker node, device, and alert updates
│   ├── AppMem.hpp              # Heap diagnostics
│   └── AppDriver.hpp           # Referenced by main.cpp; missing in this checkout
├── edge-impulse-sdk/           # Edge Impulse inference and DSP SDK
├── tflite-model/               # Generated TensorFlow Lite Micro model
├── model-parameters/
│   └── model_metadata.h        # Generated model configuration
├── .vscode/
│   └── c_cpp_properties.json   # IntelliSense uses build/compile_commands.json
├── build/                      # Generated build output
├── README.md
└── LAB_REPORT.md
~~~

The root CMake configuration also references shared RainMaker, ESP-DSP, and chapter-common components at sibling paths in the book repository.
