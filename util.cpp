#include "util.h"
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

// Writes a small file so that it survives a loss of power at any moment.
static void WriteSafely(const std::wstring &path, const char *text, int length)
{
    std::wstring fresh = path + L".new";
    HANDLE f = CreateFileW(fresh.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return;
    DWORD written = 0;
    BOOL ok = WriteFile(f, text, (DWORD)length, &written, NULL);
    CloseHandle(f);
    if (!ok || written != (DWORD)length)
        return;
    // A virus scanner may be reading the old file at this moment, so it is tried a few times.
    for (int i = 0; i < 10 && !MoveFileExW(fresh.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH); i++)
        Sleep(30);
}

static bool ReadSmall(const std::wstring &path, char (&text)[1024])
{
    DWORD n = 0;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return false;
    BOOL ok = ReadFile(f, text, sizeof(text) - 1, &n, NULL);
    CloseHandle(f);
    text[ok ? n : 0] = 0;
    return ok != FALSE;
}

static std::wstring LessonsPath()
{
    return DataDir() + L"\\VestaMon.battery";
}

static bool LoadLessons()
{
    char text[1024];
    int lessons = 0, end = 0;
    double factor = 0, spread = 0, minutes = 0, watts = 0;
    long long last = 0, run = 0;
    if (!ReadSmall(LessonsPath(), text)
            || sscanf(text, "VestaMon %lf %lf %d %lld %lf %lf %lld end%n", &factor, &spread, &lessons, &last, &minutes, &watts, &run, &end) != 7
            || end == 0 || !(factor >= 0.02 && factor <= 3) || !(spread > 0 && spread < 1) || lessons < 0)
        return false;
    Config &c = g_config;
    c.factor = factor;
    c.spread = spread;
    c.lessons = lessons;
    c.lastLesson = last;
    c.lastRunMinutes = minutes;
    c.lastRunWatts = watts;
    c.lastRunTime = run;
    return true;
}

void SaveLessons()
{
    const Config &c = g_config;
    char text[256];
    int n = sprintf(text, "VestaMon %.4f %.4f %d %lld %.1f %.0f %lld end\r\n", c.factor, c.spread, c.lessons, c.lastLesson,
                    c.lastRunMinutes, c.lastRunWatts, c.lastRunTime);
    WriteSafely(LessonsPath(), text, n);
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

    // Version 1.1 kept a measured run time among the settings. It counts as the first lesson.
    c.lessons = ReadNumber(L"Measured", L"Learned", 0, 0, 1) != 0 ? 1 : 0;
    c.factor = c.lessons ? ReadNumber(L"Measured", L"Factor", BatteryModel::DefaultFactor, 0.02, 3) : BatteryModel::DefaultFactor;
    c.spread = c.lessons ? 0.12 : BatteryModel::DefaultSpread;
    c.lastRunMinutes = ReadNumber(L"Measured", L"RunMinutes", 0, 0, 100000);
    c.lastRunWatts = ReadNumber(L"Measured", L"RunWatts", 0, 0, 100000);
    c.lastRunTime = c.lastLesson = ReadTime(L"Measured", L"RunTime");
    if (!LoadLessons() && c.lessons)
        SaveLessons();                      // the settings will be written without it

    c.pollSeconds = (int)ReadNumber(L"USB", L"PollSeconds", 3, 1, 30);
    std::wstring p = ReadText(L"USB", L"Protocol", L"");
    strcpy(c.protocol, p == L"Q1" ? "Q1" : p == L"QS" ? "QS" : p == L"D" ? "D" : "");
}

void SaveConfig()
{
    const Config &c = g_config;
    char text[1024];
    int n = sprintf(text,
        "[Window]\r\nX=%d\r\nY=%d\r\nMessages=%d\r\nTrayHintShown=%d\r\n"
        "[LowBattery]\r\nAction=%d\r\nMinutes=%d\r\n"
        "[UPS]\r\nRatedWatts=%.0f\r\nRatedVA=%.0f\r\nBatteryAh=%.1f\r\nChargeHours=%.1f\r\n"
        "[USB]\r\nPollSeconds=%d\r\nProtocol=%s\r\n",
        c.x, c.y, c.messages ? 1 : 0, c.trayHintShown ? 1 : 0, c.lowAction, c.lowMinutes,
        c.ratedWatts, c.ratedVA, c.blockAh, c.chargeHours, c.pollSeconds, c.protocol);
    WriteSafely(IniPath(), text, n);
}

static std::wstring StatePath()
{
    return DataDir() + L"\\VestaMon.state";
}

bool LoadState(SavedState &s)
{
    char text[1024];
    if (!ReadSmall(StatePath(), text))
        return false;

    BatteryModel::Run &r = s.run;
    r = BatteryModel::Run();
    r.factorBefore = g_config.factor;
    r.spreadBefore = g_config.spread;
    int onBattery = 0, counted = 0, end = 0, more = 0;
    if (sscanf(text, "VestaMon %lld %lf %d %lld %d %lf %lf %lf %lf %lf %n", &s.time, &s.charge, &onBattery, &s.lastOutageStart,
               &s.lastOutageSeconds, &r.startCharge, &r.used, &r.seconds, &r.wattSeconds, &r.byVoltage, &more) != 10 || more == 0)
        return false;
    // Version 1.1 wrote no more than this
    if (sscanf(text + more, "%lf %lf %d %lf %lf %lf %lf %lf %n", &r.factorBefore, &r.spreadBefore, &counted, &r.n, &r.u, &r.v,
               &r.uu, &r.uv, &end) == 8)
        more += end;
    else
        r.n = r.u = r.v = r.uu = r.uv = 0;
    if (strncmp(text + more, "end", 3) != 0)
        return false;                           // written only in part
    s.onBattery = onBattery != 0;
    r.counted = counted != 0;
    return s.charge >= 0 && s.charge <= 1 && r.seconds >= 0 && r.factorBefore >= 0.02 && r.factorBefore <= 3
        && r.spreadBefore > 0 && r.spreadBefore < 1;
}

void SaveState(const SavedState &s)
{
    char text[1024];
    const BatteryModel::Run &r = s.run;
    int n = sprintf(text, "VestaMon %lld %.4f %d %lld %d %.4f %.6f %.1f %.0f %.3f %.4f %.4f %d %.1f %.6g %.6g %.6g %.6g end\r\n",
                    s.time, s.charge, s.onBattery ? 1 : 0, s.lastOutageStart, s.lastOutageSeconds, r.startCharge, r.used, r.seconds,
                    r.wattSeconds, r.byVoltage, r.factorBefore, r.spreadBefore, r.counted ? 1 : 0, r.n, r.u, r.v, r.uu, r.uv);
    WriteSafely(StatePath(), text, n);
}
