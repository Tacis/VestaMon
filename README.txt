Vesta UPS Monitor 1.1
=====================

Shows and controls an FSP Vesta 1000 on 64-bit Windows 11.
It talks to the UPS over USB by itself. NUT is not needed.


START

1. Unpack the folder to a place where it can stay, for example C:\Tools\VestaMon.
2. Start VestaMon.exe. Windows may show "Windows protected your PC", because the
   program is not signed by a publisher. Click "More info", then "Run anyway".
3. If NUT is still running, the app offers to switch it off. Only one program can
   use the UPS at a time.
4. Open Settings. Tick "Start with Windows" and choose what should happen when the
   battery is almost empty. The app does nothing by itself until you choose.

Windows 11 hides new icons behind the ^ arrow at the right end of the taskbar.
Drag the battery icon from there onto the taskbar to keep it in view.

   green      mains power
   yellow     on battery, or a battery test is running
   red        battery almost empty, overload or fault
   grey + X   no answer from the UPS

Closing or minimizing the window leaves the app running next to the clock.
To end it, right-click the icon and choose Close.


TIME ON BATTERY

You do not have to know which batteries are installed. The UPS does not tell it, but the
app can measure how long they last: "Battery test", "Measure the battery...".

1. Wait until the battery is full, and choose a time when no power cut is expected.
2. Save and close your work. A worn battery can stop without a warning.
3. Click Start and pull the UPS plug out of the wall. Leave the USB cable in.
4. Plug the UPS in again when the app tells you.

Until then the time is an estimate. It starts from published figures for this model: about
24 minutes at 100 W. During a power cut it is corrected by the battery voltage. A power
cut that runs the battery down counts as a measurement too.

After fitting new batteries: Settings, "New batteries fitted...".


WHEN THE UPS STOPS ANSWERING

The app repairs the connection by itself. It makes Windows drop the USB device and
find it again, which does the same as unplugging and plugging the cable.
If that does not help: Settings, "Restart USB port". Windows asks for permission.


WHAT THE UPS CAN DO

Settings, "Ask the UPS..." sends all known questions of this UPS family and shows the
answers. Only questions are sent, nothing is switched.

The battery test may not work: the owner of another Vesta 1000 reports that his did
not react to it over USB. The app tells you when the UPS does not start the test.


USB DRIVER

Two drivers work. You can see which one the UPS has in the Device Manager.

   libusb-win32     the one that NUT uses; no change needed
   USB Input Device the one that comes with Windows

With any other driver (WinUSB, libusbK): in the Device Manager right-click the UPS,
choose Uninstall device, tick the box that also removes the driver, and then choose
Action, Scan for hardware changes. Windows installs its own driver.


GOING BACK TO NUT

Close the app. Open Windows Services, find "Network UPS Tools", set the startup type
to Automatic and start it.


NEW VERSION

Close the app (right-click the icon, Close), then replace VestaMon.exe. Your settings stay.


FILES

Settings and log are in %APPDATA%\VestaMon. To remove the app, untick "Start with
Windows", close it, and delete its folder and %APPDATA%\VestaMon.


BUILDING IT YOURSELF

Open source\VestaMon.sln in Visual Studio 2019 (workload "Desktop development with
C++"), choose Release and x64, and build. The exe appears in source\bin\Release.
The exe in this package was built with MinGW-w64 GCC 13.
