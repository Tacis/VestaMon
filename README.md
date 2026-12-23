# Vesta UPS Monitor

Shows and controls an FSP Vesta 1000 UPS (USB ID 0665:5161) on 64-bit Windows 11. One small program, no NUT needed.

![The main window on mains power and during an outage](screenshot.png)

*The readings in the picture come from a simulated UPS.*

- Everything that the UPS reports, how full the battery is and how long it will last.
- Learns the time on battery by itself from every outage. There is nothing to calibrate.
- An icon next to the clock: green on mains, yellow on battery, red when the battery is almost empty, grey when the UPS does not answer. Point at it to see the status and the time left.
- Hibernates Windows or shuts it down before the battery is empty, if you want that.
- Repairs a dead USB connection by itself, where NUT stops with "Data stale" until somebody unplugs the cable.
- Works with the libusb-win32 driver, which NUT uses, and with the driver that comes with Windows.

## Install

1. Download `VestaMon.exe` from the [latest release](https://github.com/Tacis/VestaMon/releases/latest) and start it. Windows may show "Windows protected your PC", because the program is not signed by a publisher: click "More info", then "Run anyway".
2. The app asks whether to install itself. It copies itself to `C:\Program Files\VestaMon` and goes on from there. Windows asks for administrator permission this one time.
3. Open Settings, tick "Start with Windows" and choose what should happen when the battery is almost empty.

A new version is installed the same way. Settings and what the app has learned stay. The rest of the manual is in [README.txt](README.txt).

## How it knows the time on battery

The UPS reports only its battery voltage and its load. The app starts from a datasheet curve of 12 V 7.2 Ah batteries, brought down to the published run times of this model. During an outage it draws a line through the falling battery voltage and sees where the line will end. Every outage of more than about 4 minutes corrects the estimate, and one that comes close to an empty battery corrects it most. So the estimate follows batteries that wear out, and new ones.

What it has learned is written to the disk at once, because the PC may lose its power at that very moment. The code is in [battery.cpp](battery.cpp).

## Build

Open `VestaMon.sln` in Visual Studio 2019 with the workload "Desktop development with C++", choose Release and x64, and build. A Debug build does not offer to install itself. The released exe was built with MinGW-w64 GCC 13.
