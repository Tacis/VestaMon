// system.h - what the app does to Windows itself: start-up entry, hibernation, administrator actions.
#pragma once
#include <windows.h>
#include <string>

bool AutostartOn();
bool SetAutostart(bool on);
void UpdateAutostart();                     // the entry may still name the place where the app was before

bool CanHibernate();
bool Hibernate();
bool ShutDown(bool force);

// NUT and this app cannot use the UPS at the same time.
bool NutIsRunning();

// Runs a program as administrator and waits for it, while the windows of the app stay alive.
enum ElevatedResult { ElevatedDone, ElevatedFailed, ElevatedDeclined };
ElevatedResult RunElevated(HWND owner, const std::wstring &file, const std::wstring &arguments, DWORD *exitCode = NULL);
ElevatedResult StopNut(HWND owner);         // stops the NUT service and sets it to manual start
ElevatedResult RestartUsbPort(HWND owner);  // pnputil /restart-device
