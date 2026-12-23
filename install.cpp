#include "install.h"
#include "classic.h"
#include "resource.h"
#include "system.h"
#include "util.h"
#include <shlobj.h>
#include <string>
#include <vector>
#ifdef _MSC_VER
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "uuid.lib")
#pragma comment(lib, "version.lib")
#endif

using namespace classic;

static std::wstring OwnPath()
{
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(NULL, path, MAX_PATH);
    return path;
}

static std::wstring InstallFolder()
{
    wchar_t path[MAX_PATH];
    if (FAILED(SHGetFolderPathW(NULL, CSIDL_PROGRAM_FILES, NULL, 0, path)))
        wcscpy(path, L"C:\\Program Files");
    return std::wstring(path) + L"\\VestaMon";
}

static std::wstring InstalledPath()
{
    return InstallFolder() + L"\\VestaMon.exe";
}

static bool ReadWhole(const std::wstring &path, std::vector<char> &data)
{
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return false;
    DWORD size = GetFileSize(f, NULL), got = 0;
    data.resize(size + 1);
    BOOL ok = size != INVALID_FILE_SIZE && ReadFile(f, &data[0], size, &got, NULL) && got == size;
    DWORD error = GetLastError();
    data.resize(ok ? size : 0);
    CloseHandle(f);
    SetLastError(error);
    return ok != FALSE;
}

static bool WriteWhole(const std::wstring &path, const std::vector<char> &data)
{
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return false;
    DWORD written = 0;
    BOOL ok = WriteFile(f, &data[0], (DWORD)data.size(), &written, NULL) && written == data.size();
    DWORD error = GetLastError();
    CloseHandle(f);
    SetLastError(error);
    return ok != FALSE;
}

static bool SameContent(const std::wstring &a, const std::wstring &b)
{
    std::vector<char> x, y;
    return ReadWhole(a, x) && ReadWhole(b, y) && x == y;
}

// 1002 for version 1.2; 0 when there is no such file
static int VersionOf(const std::wstring &path)
{
    DWORD unused, size = GetFileVersionInfoSizeW(path.c_str(), &unused);
    std::vector<char> data(size + 1);
    VS_FIXEDFILEINFO *info = NULL;
    UINT length = 0;
    if (!size || !GetFileVersionInfoW(path.c_str(), 0, size, &data[0]) || !VerQueryValueW(&data[0], L"\\", (void **)&info, &length) || !info)
        return 0;
    return HIWORD(info->dwFileVersionMS) * 1000 + LOWORD(info->dwFileVersionMS);
}

static std::wstring VersionText(int version)
{
    return Fmt(L"%d.%d", version / 1000, version % 1000);
}

static bool IsAdministrator()
{
    HANDLE token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return false;
    TOKEN_ELEVATION e = { 0 };
    DWORD size = 0;
    bool yes = GetTokenInformation(token, TokenElevation, &e, sizeof(e), &size) && e.TokenIsElevated;
    CloseHandle(token);
    return yes;
}

bool IsInstalled()
{
    // The same file can have several names, so its number on the disk is compared.
    BY_HANDLE_FILE_INFORMATION info[2];
    std::wstring paths[2] = { OwnPath(), InstalledPath() };
    for (int i = 0; i < 2; i++) {
        HANDLE f = CreateFileW(paths[i].c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
        if (f == INVALID_HANDLE_VALUE)
            return false;
        BOOL ok = GetFileInformationByHandle(f, &info[i]);
        CloseHandle(f);
        if (!ok)
            return false;
    }
    return info[0].dwVolumeSerialNumber == info[1].dwVolumeSerialNumber && info[0].nFileIndexHigh == info[1].nFileIndexHigh
        && info[0].nFileIndexLow == info[1].nFileIndexLow;
}

// ---------------------------------------------------------------------------------------------
// With administrator rights

static void CloseRunningCopies()
{
    std::vector<HWND> windows;
    for (HWND w = NULL; (w = FindWindowExW(NULL, w, WindowClass, APP_TITLE)) != NULL; )
        windows.push_back(w);
    for (size_t i = 0; i < windows.size(); i++) {
        DWORD id = 0;
        GetWindowThreadProcessId(windows[i], &id);
        if (!id || id == GetCurrentProcessId())
            continue;
        HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, id);
        // This is what Windows sends when the user signs out. Every version of the app saves its data then and ends.
        DWORD_PTR result;
        SendMessageTimeoutW(windows[i], WM_ENDSESSION, TRUE, 0, SMTO_ABORTIFHUNG, 8000, &result);
        if (process) {
            WaitForSingleObject(process, 8000);
            CloseHandle(process);
        }
    }
}

static void AddToStartMenu(const std::wstring &target)
{
    wchar_t folder[MAX_PATH];
    if (FAILED(SHGetFolderPathW(NULL, CSIDL_COMMON_PROGRAMS, NULL, 0, folder)) || FAILED(CoInitialize(NULL)))
        return;
    IShellLinkW *link = NULL;
    IPersistFile *file = NULL;
    if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, IID_IShellLinkW, (void **)&link))) {
        link->SetPath(target.c_str());
        link->SetDescription(L"Shows and controls the UPS");
        if (SUCCEEDED(link->QueryInterface(IID_IPersistFile, (void **)&file))) {
            HRESULT saved = file->Save((std::wstring(folder) + L"\\" APP_TITLE L".lnk").c_str(), TRUE);
            Log(L"Start menu entry: %ls", SUCCEEDED(saved) ? L"added" : L"not added");
            file->Release();
        }
        link->Release();
    }
    CoUninitialize();
}

DWORD InstallNow()
{
    std::wstring folder = InstallFolder(), target = InstalledPath(), fresh = target + L".new", old = target + L".old";
    Log(L"Installing version " APP_VERSION L" as %ls", target.c_str());
    CloseRunningCopies();

    // Written anew instead of copied, so the mark "comes from the internet" stays behind. Otherwise Windows would
    // stop the app at every start and ask.
    std::vector<char> data;
    bool ok = ReadWhole(OwnPath(), data)
        && (CreateDirectoryW(folder.c_str(), NULL) || GetLastError() == ERROR_ALREADY_EXISTS)
        && WriteWhole(fresh, data);
    if (ok && !MoveFileExW(fresh.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        // A program that is still running cannot be replaced, but it can be renamed.
        MoveFileExW(target.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING);
        ok = MoveFileExW(fresh.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING) != FALSE;
        DWORD error = GetLastError();
        MoveFileExW(ok ? old.c_str() : fresh.c_str(), NULL, MOVEFILE_DELAY_UNTIL_REBOOT);
        SetLastError(error);
    }
    if (!ok) {
        DWORD error = GetLastError();
        Log(L"Installing failed, error %lu", error);
        return error ? error : ERROR_WRITE_FAULT;
    }
    AddToStartMenu(target);
    Log(L"Installed");
    return 0;
}

// ---------------------------------------------------------------------------------------------
// Without administrator rights

static std::wstring ErrorText(DWORD error)
{
    wchar_t text[512] = L"";
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, error, 0, text, 512, NULL);
    std::wstring s = text;
    while (!s.empty() && s[s.size() - 1] <= L' ')
        s.erase(s.size() - 1);
    return s.empty() ? Fmt(L"Error %lu.", error) : s;
}

static bool StartInstalled(const std::wstring &arguments)
{
    std::wstring exe = InstalledPath(), folder = InstallFolder(), line = L"\"" + exe + L"\" " + arguments;
    std::vector<wchar_t> text(line.begin(), line.end());
    text.push_back(0);
    STARTUPINFOW s;
    PROCESS_INFORMATION p;
    ZeroMemory(&s, sizeof(s));
    ZeroMemory(&p, sizeof(p));
    s.cb = sizeof(s);
    BOOL ok = FALSE;
    if (IsAdministrator()) {
        // The app itself does not need these rights: start it with those of the desktop.
        DWORD id = 0;
        GetWindowThreadProcessId(GetShellWindow(), &id);
        HANDLE shell = id ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id) : NULL, token = NULL, own = NULL;
        if (shell && OpenProcessToken(shell, TOKEN_DUPLICATE, &token)
                && DuplicateTokenEx(token, TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_ASSIGN_PRIMARY | TOKEN_ADJUST_DEFAULT | TOKEN_ADJUST_SESSIONID,
                                    NULL, SecurityImpersonation, TokenPrimary, &own))
            ok = CreateProcessWithTokenW(own, 0, exe.c_str(), &text[0], 0, NULL, folder.c_str(), &s, &p);
        if (own) CloseHandle(own);
        if (token) CloseHandle(token);
        if (shell) CloseHandle(shell);
    }
    if (!ok)
        ok = CreateProcessW(exe.c_str(), &text[0], NULL, NULL, FALSE, 0, NULL, folder.c_str(), &s, &p);
    if (!ok) {
        ShowBox(NULL, APP_TITLE, L"The installed app did not start. " + ErrorText(GetLastError()), WarningIcon, L"OK");
        return false;
    }
    AllowSetForegroundWindow(p.dwProcessId);
    CloseHandle(p.hThread);
    CloseHandle(p.hProcess);
    return true;
}

void InstallAndRestart(const wchar_t *arguments)
{
    std::wstring target = InstalledPath();
    int here = VersionOf(OwnPath()), there = VersionOf(target);
    if (!there || !SameContent(OwnPath(), target)) {
        std::wstring question = !there ? std::wstring(L"Install " APP_TITLE L" " APP_VERSION L"?")
            : there < here ? L"Version " + VersionText(there) + L" is installed. Replace it with the new version " APP_VERSION L"?"
            : there > here ? L"The newer version " + VersionText(there) + L" is installed. Go back to version " APP_VERSION L"?"
            : std::wstring(L"Another build of version " APP_VERSION L" is installed. Replace it with this one?");
        question += there ? L"\n\nYour settings stay." : L"\n\nIt goes to " + InstallFolder() + L" and runs from there.";
        if (!IsAdministrator())
            question += L" Windows will ask for administrator permission.";
        if (ShowBox(NULL, APP_TITLE, question, QuestionIcon, there ? L"Replace" : L"Install", L"Cancel", there > here ? 2 : 1) != 1)
            return;

        DWORD error = 0;
        if (IsAdministrator()) {
            error = InstallNow();
        } else {
            ElevatedResult r = RunElevated(NULL, OwnPath(), L"/install", &error);
            if (r == ElevatedDeclined)
                return;
            if (r == ElevatedFailed && !error)
                error = ERROR_ACCESS_DENIED;
        }
        if (error) {
            ShowBox(NULL, APP_TITLE, L"The app was not installed. " + ErrorText(error), WarningIcon, L"OK");
            return;
        }
    }
    StartInstalled(arguments);
}
