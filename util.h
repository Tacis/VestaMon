// util.h - settings, log file and a few small helpers.
#pragma once
#include <windows.h>
#include <string>

std::wstring Fmt(const wchar_t *format, ...);           // printf into a string; use %ls for wide text
std::wstring Widen(const std::string &text);
void         Log(const wchar_t *format, ...);           // one line with date and time in the log file
std::wstring LogPath();
std::wstring AnswersPath();                             // what the UPS answered to all known questions
bool         SaveAnswers(const std::string &text);

enum LowAction { ActionNone = 0, ActionHibernate = 1, ActionShutdown = 2 };

struct Config
{
    // window
    int    x, y;                // INT_MIN = not placed yet
    bool   messages;            // tell when the power fails or returns
    bool   trayHintShown;
    // when the battery is nearly empty
    int    lowAction;           // LowAction
    int    lowMinutes;
    // UPS and battery
    double ratedWatts, ratedVA, blockAh, chargeHours;
    double factor;
    bool   learned;
    double lastRunMinutes, lastRunWatts;
    long long lastRunTime;
    // USB
    int    pollSeconds;
    char   protocol[8];         // command that worked last time: Q1, QS or D
};

extern Config g_config;
void LoadConfig();
void SaveConfig();

// What has to survive when the PC loses power in the middle of a power cut. Saved every few seconds then,
// so it has a file of its own and the settings cannot get damaged.
struct SavedState
{
    long long time;             // when it was saved
    double charge;              // 0 to 1
    bool   onBattery;
    long long lastCutStart;     // the present power cut, or the last one
    int    lastCutSeconds;
    double runStartCharge, runUsed, runSeconds, runWattSeconds, runByVoltage;   // the present run on battery
};

bool LoadState(SavedState &state);
void SaveState(const SavedState &state);
