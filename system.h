// system.h - what the app does to Windows itself: start-up entry, hibernation, administrator actions.
#pragma once
#include <windows.h>

bool AutostartOn();
bool SetAutostart(bool on);

bool CanHibernate();
bool Hibernate();
bool ShutDown(bool force);

// NUT and this app cannot use the UPS at the same time.
bool NutIsRunning();

enum ElevatedResult { ElevatedDone, ElevatedFailed, ElevatedDeclined };
ElevatedResult StopNut(HWND owner);         // stops the NUT service and sets it to manual start
ElevatedResult RestartUsbPort(HWND owner);  // pnputil /restart-device
