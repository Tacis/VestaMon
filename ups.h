// ups.h - talks to the UPS in a thread of its own and keeps the latest readings.
#pragma once
#include "battery.h"
#include "usb_link.h"
#include <windows.h>
#include <deque>
#include <string>

struct UpsData
{
    UpsData();

    // connection
    bool   answering;           // the readings below are only seconds old
    bool   needsReplug;         // nothing helped so far, the USB port has to be restarted by an administrator
    bool   asking;              // AskEverything is under way
    int    repairs;             // how many times a dead connection was brought back
    long long lastAnswer;       // time_t, 0 = never
    std::wstring connection;    // "USB, libusb driver, Q1"
    std::wstring problem;       // why there is no answer

    // readings; NaN = the UPS does not tell
    double inputVolts, faultVolts, outputVolts, load, hertz, batteryVolts, temperature;
    bool   powerFailed, batteryLow, avr, fault, testing, turnOffSet, beeper;
    bool   beeperChanging;      // the command was sent, some UPSes show the new state only half a minute later
    double ratedVolts, ratedAmps, ratedBattery, ratedHertz;
    std::wstring model;

    // only from UPSes that know the QI or the QBV command
    double upsCharge, upsMinutes, inputHertz;
    double rangeLow, rangeHigh;     // mains voltage at which it stays on mains; 162 to 290 V in the Vesta datasheet

    // worked out here
    double charge;              // %
    double minutesLeft, minutesToFull;
    long long outageStart;      // when the present outage began, 0 = none
    long long lastOutageStart;  // the one before
    int    lastOutageSeconds;
    int    lessons;             // outages that the estimate was learned from
    long long lastLesson;
    double fullMinutes, watts;  // how long the full battery would last, and at what load
    double lastRunMinutes, lastRunWatts;    // the last time the battery ran empty
    double ofNew;               // run time, % of that of new batteries; NaN = not known well enough yet
    bool   emptyAtStart;        // the battery ran empty last time, and the PC lost its power
};

enum UpsCommand { QuickTest, StopTest, ToggleBeeper, TurnOff, CancelTurnOff };
enum CommandResult { CommandDone, CommandNotConfirmed, CommandRefused, CommandNotSent };

class UpsMonitor
{
public:
    UpsMonitor();
    ~UpsMonitor();

    // The window gets `message`: wParam 0 = new readings, 1 = a command was carried out, lParam =
    // MAKELPARAM(UpsCommand, CommandResult), 2 = AskEverything is done, lParam 1 when the file was written.
    void Start(HWND window, UINT message);
    bool Stop();                        // false = the thread still hangs in a USB call

    UpsData Data();
    void Command(UpsCommand command, int minutes = 0, bool comeBack = false);
    void Wake();                        // something changed (USB plugged, PC woke up): look now
    void Pause();                       // lets go of the UPS; returns when the USB connection is closed
    void Resume();
    void SettingsChanged();
    void NewBattery();
    void AskEverything();               // sends every known question (no commands) and saves the answers

private:
    enum Answer { AnswerOk, AnswerNone, AnswerBroken };
    struct Request { UpsCommand command; int minutes; bool comeBack; };

    static DWORD WINAPI ThreadProc(void *self);
    void   Run();
    DWORD  Step();
    bool   Connect();
    void   CloseLink();
    void   Repair();
    bool   FindProtocol();
    void   ReadRatings();
    bool   ReadStatus();
    void   ReadExtras();
    Answer Query(const char *command, std::string &reply, DWORD timeoutMs = 1500);
    void   Carry(const Request &request);
    void   CheckPending();
    void   AskAll();
    void   NewReadings();
    void   Publish();
    void   Nap(DWORD ms);
    void   Remember(bool now);
    void   LoadBatterySettings();
    void   StoreLessons(const wchar_t *how);

    HANDLE thread, stopEvent, wakeEvent, pauseEvent, releasedEvent;
    HWND   window;
    UINT   message;
    CRITICAL_SECTION lock;              // guards shared, requests and the flags below
    UpsData shared;
    std::deque<Request> requests;
    bool   settingsChanged, newBattery, askEverything;

    // used by the thread only
    UpsData      cur;
    UsbLink     *link;
    BatteryModel battery;
    bool         batteryStarted;
    ULONGLONG    lastUpdate, lastGood, lastExtras, lastSave, brokenSince;
    std::string  statusCommand;
    double       voltsFactor;           // some UPSes report the voltage of one battery or one cell
    bool         knowsQI, knowsQBV, wasFailed;
    struct { bool active, beeper; UpsCommand command; ULONGLONG until; } pending;   // sent, effect not seen yet
    int          badReads, repairStep;
    bool         throughLibusb;         // the driver that is or was in use
    bool         leftovers;             // the last exchange went wrong, an old reply may still arrive
    double       savedCharge;
};
