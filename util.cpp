#include "util.h"
#include "battery.h"
#include <shlobj.h>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <climits>

Config g_config;

std::wstring Fmt(const wchar_t *format, ...)
{
    wchar_t buf[1024];
    va_list args;
    va_start(args, format);
    int n = _vsnwprintf(buf, 1023, format, args);
    va_end(args);
    buf[n < 0 || n > 1023 ? 1023 : n] = 0;
    return buf;
}

std::wstring Widen(const std::string &text)
{
    std::wstring w;
    for (size_t i = 0; i < text.size(); i++)
        w += (wchar_t)(unsigned char)text[i];
    return w;
}

static std::wstring DataDir()
{
    static std::wstring dir;
    if (dir.empty()) {
        wchar_t path[MAX_PATH];
        if (FAILED(SHGetFolderPathW(NULL, CSIDL_APPDATA, NULL, 0, path)))
            GetTempPathW(MAX_PATH, path);
        dir = path;
        if (!dir.empty() && dir[dir.size() - 1] != L'\\')
            dir += L'\\';
        dir += L"VestaMon";
        CreateDirectoryW(dir.c_str(), NULL);
    }
    return dir;
}

std::wstring LogPath()
{
    return DataDir() + L"\\VestaMon.log";
}

std::wstring AnswersPath()
{
    return DataDir() + L"\\UPS answers.txt";
}

bool SaveAnswers(const std::string &text)
{
    HANDLE f = CreateFileW(AnswersPath().c_str(), GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return false;
    DWORD written = 0;
    BOOL ok = WriteFile(f, text.c_str(), (DWORD)text.size(), &written, NULL);
    CloseHandle(f);
    return ok && written == text.size();
}

void Log(const wchar_t *format, ...)
{
    wchar_t text[900];
    va_list args;
    va_start(args, format);
    int n = _vsnwprintf(text, 899, format, args);
    va_end(args);
    text[n < 0 || n > 899 ? 899 : n] = 0;

    SYSTEMTIME t;
    GetLocalTime(&t);
    std::wstring line = Fmt(L"%04d-%02d-%02d %02d:%02d:%02d  ", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    line += text;
    line += L"\r\n";

    char utf8[4096];
    int bytes = WideCharToMultiByte(CP_UTF8, 0, line.c_str(), (int)line.size(), utf8, sizeof(utf8), NULL, NULL);
    std::wstring path = LogPath();
    HANDLE f = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return;
    DWORD size = GetFileSize(f, NULL), written;
    WriteFile(f, utf8, (DWORD)bytes, &written, NULL);
    CloseHandle(f);
    if (size != INVALID_FILE_SIZE && size > 512 * 1024)     // keep one old file, so it never grows without end
        MoveFileExW(path.c_str(), (path + L".old").c_str(), MOVEFILE_REPLACE_EXISTING);
}

static std::wstring IniPath()
{
    return DataDir() + L"\\VestaMon.ini";
}

static std::wstring ReadText(const wchar_t *section, const wchar_t *key, const wchar_t *def)
{
    wchar_t buf[128];
    GetPrivateProfileStringW(section, key, def, buf, 128, IniPath().c_str());
    return buf;
}

static double ReadNumber(const wchar_t *section, const wchar_t *key, double def, double lo, double hi)
{
    std::wstring s = ReadText(section, key, L"");
    wchar_t *end;
    double v = wcstod(s.c_str(), &end);
    return end == s.c_str() || !(v >= lo && v <= hi) ? def : v;
}

static long long ReadTime(const wchar_t *section, const wchar_t *key)
{
    return _wtoi64(ReadText(section, key, L"0").c_str());
}

static void Write(const wchar_t *section, const wchar_t *key, const std::wstring &value)
{
    WritePrivateProfileStringW(section, key, value.c_str(), IniPath().c_str());
}

void LoadConfig()
{
    Config &c = g_config;
    c.x = (int)ReadNumber(L"Window", L"X", INT_MIN, -100000, 100000);
    c.y = (int)ReadNumber(L"Window", L"Y", INT_MIN, -100000, 100000);
    c.messages = ReadNumber(L"Window", L"Messages", 1, 0, 1) != 0;
    c.trayHintShown = ReadNumber(L"Window", L"TrayHintShown", 0, 0, 1) != 0;

    c.lowAction = (int)ReadNumber(L"LowBattery", L"Action", ActionNone, 0, 2);
    c.lowMinutes = (int)ReadNumber(L"LowBattery", L"Minutes", 5, 1, 60);

    c.ratedWatts = ReadNumber(L"UPS", L"RatedWatts", 600, 50, 20000);
    c.ratedVA = ReadNumber(L"UPS", L"RatedVA", 1000, 50, 20000);
    c.blockAh = ReadNumber(L"UPS", L"BatteryAh", 7.0, 1, 300);
    c.chargeHours = ReadNumber(L"UPS", L"ChargeHours", 6.6, 0.5, 100);

    c.learned = ReadNumber(L"Measured", L"Learned", 0, 0, 1) != 0;
    c.factor = c.learned ? ReadNumber(L"Measured", L"Factor", BatteryModel::DefaultFactor, 0.02, 3) : BatteryModel::DefaultFactor;
    c.lastRunMinutes = ReadNumber(L"Measured", L"RunMinutes", 0, 0, 100000);
    c.lastRunWatts = ReadNumber(L"Measured", L"RunWatts", 0, 0, 100000);
    c.lastRunTime = ReadTime(L"Measured", L"RunTime");

    c.pollSeconds = (int)ReadNumber(L"USB", L"PollSeconds", 3, 1, 30);
    std::wstring p = ReadText(L"USB", L"Protocol", L"");
    strcpy(c.protocol, p == L"Q1" ? "Q1" : p == L"QS" ? "QS" : p == L"D" ? "D" : "");
}

void SaveConfig()
{
    static SRWLOCK lock = SRWLOCK_INIT;     // the window and the UPS thread both save
    AcquireSRWLockExclusive(&lock);
    const Config &c = g_config;
    if (c.x != INT_MIN) {
        Write(L"Window", L"X", Fmt(L"%d", c.x));
        Write(L"Window", L"Y", Fmt(L"%d", c.y));
    }
    Write(L"Window", L"Messages", c.messages ? L"1" : L"0");
    Write(L"Window", L"TrayHintShown", c.trayHintShown ? L"1" : L"0");

    Write(L"LowBattery", L"Action", Fmt(L"%d", c.lowAction));
    Write(L"LowBattery", L"Minutes", Fmt(L"%d", c.lowMinutes));

    Write(L"UPS", L"RatedWatts", Fmt(L"%.0f", c.ratedWatts));
    Write(L"UPS", L"RatedVA", Fmt(L"%.0f", c.ratedVA));
    Write(L"UPS", L"BatteryAh", Fmt(L"%.1f", c.blockAh));
    Write(L"UPS", L"ChargeHours", Fmt(L"%.1f", c.chargeHours));

    Write(L"Measured", L"Factor", Fmt(L"%.4f", c.factor));
    Write(L"Measured", L"Learned", c.learned ? L"1" : L"0");
    Write(L"Measured", L"RunMinutes", Fmt(L"%.1f", c.lastRunMinutes));
    Write(L"Measured", L"RunWatts", Fmt(L"%.0f", c.lastRunWatts));
    Write(L"Measured", L"RunTime", Fmt(L"%I64d", c.lastRunTime));

    Write(L"USB", L"PollSeconds", Fmt(L"%d", c.pollSeconds));
    Write(L"USB", L"Protocol", Widen(c.protocol));
    ReleaseSRWLockExclusive(&lock);
}

static std::wstring StatePath()
{
    return DataDir() + L"\\VestaMon.state";
}

bool LoadState(SavedState &s)
{
    char text[512];
    DWORD n = 0;
    HANDLE f = CreateFileW(StatePath().c_str(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return false;
    BOOL ok = ReadFile(f, text, sizeof(text) - 1, &n, NULL);
    CloseHandle(f);
    if (!ok)
        return false;
    text[n] = 0;
    int onBattery = 0, end = 0;
    if (sscanf(text, "VestaMon %lld %lf %d %lld %d %lf %lf %lf %lf %lf end%n", &s.time, &s.charge, &onBattery, &s.lastCutStart,
               &s.lastCutSeconds, &s.runStartCharge, &s.runUsed, &s.runSeconds, &s.runWattSeconds,
               &s.runByVoltage, &end) != 10 || end == 0)
        return false;
    s.onBattery = onBattery != 0;
    return s.charge >= 0 && s.charge <= 1 && s.runSeconds >= 0;
}

void SaveState(const SavedState &s)
{
    char text[512];
    int n = sprintf(text, "VestaMon %lld %.4f %d %lld %d %.4f %.6f %.1f %.0f %.3f end\r\n", s.time, s.charge, s.onBattery ? 1 : 0,
                    s.lastCutStart, s.lastCutSeconds, s.runStartCharge, s.runUsed, s.runSeconds, s.runWattSeconds,
                    s.runByVoltage);
    std::wstring path = StatePath(), fresh = path + L".new";
    HANDLE f = CreateFileW(fresh.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return;
    DWORD written = 0;
    BOOL ok = WriteFile(f, text, (DWORD)n, &written, NULL);
    CloseHandle(f);
    if (ok && written == (DWORD)n)
        MoveFileExW(fresh.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
}
