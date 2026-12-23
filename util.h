// util.h - settings, log file and a few small helpers.
#pragma once
#include "battery.h"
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
    // what the outages have taught, see battery.h
    double factor, spread;
    int    lessons;
    long long lastLesson;
    double lastRunMinutes, lastRunWatts;
    long long lastRunTime;
    // USB
    int    pollSeconds;
    char   protocol[8];         // command that worked last time: Q1, QS or D
};

// This PC loses its power now and then, often at the very moment when there is something to save. So everything is
// kept in small files that reach the disk at once and are replaced as a whole: they are either old or new, never
// damaged. (Windows writes the registry to the disk some time later.)

extern Config g_config;
void LoadConfig();
void SaveConfig();              // the settings: everything except what the outages have taught
void SaveLessons();             // only that

// Saved every few seconds during an outage
struct SavedState
{
    long long time;             // when it was saved
    double charge;              // 0 to 1
    bool   onBattery;
    long long lastOutageStart;  // the present outage, or the last one
    int    lastOutageSeconds;
    BatteryModel::Run run;      // the present run on battery; seconds = 0 when there is none
};

bool LoadState(SavedState &state);
void SaveState(const SavedState &state);
