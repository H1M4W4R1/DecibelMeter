# Decibel Meter for M5Stack CoreS3

Firmware for an **M5Stack CoreS3** that uses its internal microphone to show an estimated sound-pressure level and a live frequency spectrum on the built-in display.

![M5Stack CoreS3 decibel meter](images/photo.JPG)

## What it shows

- Current sound level in dB SPL.
- Five-second moving average (`AVG`).
- Highest level during the previous 60 seconds (`MAX`).
- A 20 Hz–20 kHz spectrum display with 18 logarithmically spaced bands.

The reading is an estimate. It is useful for observing relative sound levels, but it is not a certified sound level meter.

## Hardware

- M5Stack CoreS3
- USB-C data cable
- A computer with PlatformIO installed

## Install PlatformIO

Choose one of these options:

- Install the [PlatformIO IDE extension for VS Code](https://platformio.org/install/ide?install=vscode).
- Install PlatformIO Core from a terminal:

  ```powershell
  python -m pip install --upgrade platformio
  ```

Open a terminal in the project folder after installation.

## Build and upload

1. Connect the powered-off or powered-on CoreS3 to the computer with the USB-C data cable.
2. Build the firmware:

   ```powershell
   pio run
   ```

3. Upload it to the board:

   ```powershell
   pio run --target upload
   ```

The first build downloads the ESP32 platform and the M5Unified dependency, so it can take several minutes. Later builds are normally much faster.

If PlatformIO cannot find the board, reconnect the cable and specify its serial port:

```powershell
pio run --target upload --upload-port COM3
```

Replace `COM3` with the CoreS3's port shown by:

```powershell
pio device list
```

## Use

1. After upload, the display starts showing the sound level and spectrum.
2. Press the **power button** to cycle through the display modes:
   - `AVG` — average level for the past 5 seconds.
   - no mode label — current level.
   - `MAX` — highest level in the past 60 seconds.
3. Speak, play audio, or make a sound near the microphone to see the value and spectrum respond.

## Calibration

The conversion from microphone signal to dB SPL uses a fixed calibration offset. To adjust it, edit this constant in `src/main.cpp`:

```cpp
constexpr float microphone_calibration_offset_db = 94.0f;
```

Compare the CoreS3 with a trusted sound level meter using the same steady sound source. Increase the offset if this project reads too low; decrease it if it reads too high. Rebuild and upload after changing the value.

## Project layout

```text
platformio.ini  PlatformIO environment and library dependencies
src/main.cpp    Sound measurement, spectrum calculation, and display firmware
```

## Useful commands

```powershell
pio run                 # Build
pio run --target upload # Build and flash
pio device monitor      # Open a 115200-baud serial monitor
pio test                # Run PlatformIO tests when tests are added
```

The current firmware does not write measurements to the serial port; the serial monitor is available for future diagnostics.
