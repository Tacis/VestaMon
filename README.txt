Vesta UPS Monitor 1.2
=====================

Shows and controls an FSP Vesta 1000 on 64-bit Windows 11.
It talks to the UPS over USB by itself. NUT is not needed.


START

1. Unpack the zip anywhere and start VestaMon.exe. Windows may show "Windows protected
   your PC", because the program is not signed by a publisher. Click "More info", then
   "Run anyway".
2. The app asks whether to install itself. Click Install and allow it when Windows asks
   for administrator permission. The app copies itself to C:\Program Files\VestaMon, adds
   "Vesta UPS Monitor" to the Start menu and goes on from there. From then on it needs no
   administrator rights, and the unpacked folder can be deleted.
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

There is nothing to calibrate. The UPS does not tell which batteries are installed or how
worn they are, so the app learns it from every outage of more than about 4 minutes. It
watches how fast the battery voltage falls and works out when the battery will be empty.

   Before the first outage the time is an estimate from published figures for this model:
   about 24 minutes at 100 W.

   The longer an outage lasts, the more it teaches. It also counts when the PC loses its
   power or shuts down before the mains returns.

   The latest outages count most, so the estimate follows batteries that wear out.

"Compared to new" in the main window shows how the batteries are doing. It appears as soon
as the app knows it well enough.

After fitting new batteries: Settings, "Service...", "New batteries...". The app would
notice by itself too, but only after the next outages.


SERVICE

Settings, "Service..." holds what is rarely needed: a battery test of 10 seconds, turning
the UPS off, and "New batteries...". While a test or the turn-off timer is running, the main
window shows a button that stops it.

The battery test may not work: the owner of another Vesta 1000 reports that his did
not react to it over USB. The app tells you when the UPS does not start the test.


WHEN THE UPS STOPS ANSWERING

The app repairs the connection by itself. It makes Windows drop the USB device and
find it again, which does the same as unplugging and plugging the cable.
If that does not help: Settings, "Restart USB port". Windows asks for permission.


WHAT THE UPS CAN DO

Settings, "Ask the UPS..." sends all known questions of this UPS family and shows the
answers. Only questions are sent, nothing is switched.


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

Start the new VestaMon.exe from anywhere. It offers to replace the installed version and
closes it by itself. Your settings and what the app has learned stay.


FILES

Everything is in %APPDATA%\VestaMon and survives a restart and a sudden loss of power:

   VestaMon.ini       settings
   VestaMon.battery   what the app has learned about the batteries
   VestaMon.state     the present charge, and the outage that is under way
   VestaMon.log       log

To remove the app: untick "Start with Windows" in Settings, close the app, and delete
C:\Program Files\VestaMon, "Vesta UPS Monitor" in the Start menu and %APPDATA%\VestaMon.


BUILDING IT YOURSELF

Open source\VestaMon.sln in Visual Studio 2019 (workload "Desktop development with
C++"), choose Release and x64, and build. The exe appears in source\bin\Release.
A Debug build does not offer to install itself, it runs where Visual Studio has put it.
The exe in this package was built with MinGW-w64 GCC 13.
