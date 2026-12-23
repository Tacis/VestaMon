// install.h - the app lives in C:\Program Files\VestaMon. Started from anywhere else, it first offers to install
// itself there. That takes administrator rights once; afterwards the app runs without them.
#pragma once
#include <windows.h>

bool  IsInstalled();                                // this is the copy in Program Files
void  InstallAndRestart(const wchar_t *arguments);  // asks, installs, and starts the installed copy
DWORD InstallNow();                                 // the part for the administrator; returns a Windows error code
