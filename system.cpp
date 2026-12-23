#include "system.h"
#include "util.h"
#include <shellapi.h>
#include <powrprof.h>
#include <tlhelp32.h>
#ifdef _MSC_VER
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "powrprof.lib")
#endif

static const wchar_t NutServiceName[] = L"Network UPS Tools";
static const wchar_t RunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const wchar_t RunName[] = L"VestaMon";

static std::wstring RunCommand()
{
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(NULL, path, MAX_PATH);
    return std::wstring(L"\"") + path + L"\" /tray";
}

bool AutostartOn()
{
    wchar_t value[MAX_PATH + 16] = L"";
    DWORD size = sizeof(value) - sizeof(wchar_t);
    return RegGetValueW(HKEY_CURRENT_USER, RunKey, RunName, RRF_RT_REG_SZ, NULL, value, &size) == ERROR_SUCCESS
        && _wcsicmp(value, RunCommand().c_str()) == 0;
}

bool SetAutostart(bool on)
{
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RunKey, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS)
        return false;
    LONG result;
    if (on) {
        std::wstring command = RunCommand();
        result = RegSetValueExW(key, RunName, 0, REG_SZ, (const BYTE *)command.c_str(),
                                (DWORD)((command.size() + 1) * sizeof(wchar_t)));
    } else {
        result = RegDeleteValueW(key, RunName);
        if (result == ERROR_FILE_NOT_FOUND)
            result = ERROR_SUCCESS;
    }
    RegCloseKey(key);
    return result == ERROR_SUCCESS;
}

void UpdateAutostart()
{
    DWORD size = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, RunKey, RunName, RRF_RT_REG_SZ, NULL, NULL, &size) == ERROR_SUCCESS && !AutostartOn())
        SetAutostart(true);
}

static void AllowShutdown()
{
    HANDLE token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token))
        return;
    TOKEN_PRIVILEGES p;
    p.PrivilegeCount = 1;
    p.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    if (LookupPrivilegeValueW(NULL, L"SeShutdownPrivilege", &p.Privileges[0].Luid))
        AdjustTokenPrivileges(token, FALSE, &p, 0, NULL, NULL);
    CloseHandle(token);
}

bool CanHibernate()
{
    return IsPwrHibernateAllowed() != FALSE;
}

bool Hibernate()
{
    AllowShutdown();
    return SetSuspendState(TRUE, FALSE, FALSE) != FALSE;
}

bool ShutDown(bool force)
{
    AllowShutdown();
    return ExitWindowsEx(EWX_POWEROFF | (force ? EWX_FORCE : EWX_FORCEIFHUNG),
                         SHTDN_REASON_MAJOR_POWER | SHTDN_REASON_MINOR_ENVIRONMENT) != FALSE;
}

static bool NutServiceRunning()
{
    bool running = false;
    SC_HANDLE manager = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!manager)
        return false;
    SC_HANDLE service = OpenServiceW(manager, NutServiceName, SERVICE_QUERY_STATUS);
    if (service) {
        SERVICE_STATUS s;
        running = QueryServiceStatus(service, &s) && s.dwCurrentState != SERVICE_STOPPED;
        CloseServiceHandle(service);
    }
    CloseServiceHandle(manager);
    return running;
}

static bool NutDriverRunning()
{
    HANDLE list = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (list == INVALID_HANDLE_VALUE)
        return false;
    bool found = false;
    PROCESSENTRY32W p;
    p.dwSize = sizeof(p);
    for (BOOL more = Process32FirstW(list, &p); more && !found; more = Process32NextW(list, &p))
        found = _wcsicmp(p.szExeFile, L"blazer_usb.exe") == 0 || _wcsicmp(p.szExeFile, L"nutdrv_qx.exe") == 0;
    CloseHandle(list);
    return found;
}

bool NutIsRunning()
{
    return NutServiceRunning() || NutDriverRunning();
}

static std::wstring WindowsTool(const wchar_t *name)
{
    wchar_t path[MAX_PATH];
    GetSystemDirectoryW(path, MAX_PATH);
    return std::wstring(path) + L"\\" + name;
}

ElevatedResult RunElevated(HWND owner, const std::wstring &file, const std::wstring &arguments, DWORD *exitCode)
{
    SHELLEXECUTEINFOW e;
    ZeroMemory(&e, sizeof(e));
    e.cbSize = sizeof(e);
    e.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    e.hwnd = owner;
    e.lpVerb = L"runas";
    e.lpFile = file.c_str();
    e.lpParameters = arguments.c_str();
    e.nShow = SW_HIDE;
    if (!ShellExecuteExW(&e)) {
        DWORD error = GetLastError();
        Log(L"%ls as administrator: error %lu", file.c_str(), error);
        return error == ERROR_CANCELLED ? ElevatedDeclined : ElevatedFailed;
    }
    DWORD code = 1;
    if (e.hProcess) {
        ULONGLONG end = GetTickCount64() + 40000;
        for (;;) {
            DWORD left = GetTickCount64() < end ? (DWORD)(end - GetTickCount64()) : 0;
            DWORD r = MsgWaitForMultipleObjects(1, &e.hProcess, FALSE, left, QS_ALLINPUT);
            if (r != WAIT_OBJECT_0 + 1)
                break;
            MSG msg;
            while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) {
                    PostQuitMessage((int)msg.wParam);
                    CloseHandle(e.hProcess);
                    return ElevatedFailed;
                }
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
        GetExitCodeProcess(e.hProcess, &code);
        CloseHandle(e.hProcess);
    }
    Log(L"%ls %ls: result %lu", file.c_str(), arguments.c_str(), code);
    if (exitCode)
        *exitCode = code;
    return code == 0 ? ElevatedDone : ElevatedFailed;
}

ElevatedResult StopNut(HWND owner)
{
    std::wstring name = std::wstring(L"\"") + NutServiceName + L"\"";
    ElevatedResult r = RunElevated(owner, WindowsTool(L"cmd.exe"),
        L"/c \"sc config " + name + L" start= demand & net stop " + name +
        L" & taskkill /f /im upsmon.exe /im upsd.exe /im blazer_usb.exe /im nutdrv_qx.exe\"");
    if (r == ElevatedDeclined)
        return r;
    return NutIsRunning() ? ElevatedFailed : ElevatedDone;     // taskkill complains when there is nothing left to stop
}

ElevatedResult RestartUsbPort(HWND owner)
{
    return RunElevated(owner, WindowsTool(L"pnputil.exe"), L"/restart-device /deviceid \"USB\\VID_0665&PID_5161\"");
}
