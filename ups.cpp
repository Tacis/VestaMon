#include "ups.h"
#include "system.h"
#include "util.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <limits>
#include <vector>

static const double None = std::numeric_limits<double>::quiet_NaN();

UpsData::UpsData()
    : answering(false), needsReplug(false), asking(false), repairs(0), lastAnswer(0),
      inputVolts(None), faultVolts(None), outputVolts(None), load(None), hertz(None), batteryVolts(None),
      temperature(None), powerFailed(false), batteryLow(false), avr(false), fault(false), testing(false),
      turnOffSet(false), beeper(true), beeperChanging(false), ratedVolts(None), ratedAmps(None), ratedBattery(None), ratedHertz(None),
      upsCharge(None), upsMinutes(None), inputHertz(None), rangeLow(162), rangeHigh(290), charge(None),
      minutesLeft(None), minutesToFull(None), cutStart(0), lastCutStart(0), lastCutSeconds(0), learned(false),
      lastRunMinutes(0), lastRunWatts(0), lastRunTime(0), ofNew(None), measuredAtStart(false)
{
}

UpsMonitor::UpsMonitor()
    : thread(NULL), window(NULL), message(0), settingsChanged(false), newBattery(false), askEverything(false), measuring(false), link(NULL),
      batteryStarted(false), lastUpdate(0), lastGood(0), lastExtras(0), lastSave(0), brokenSince(0),
      voltsFactor(1), knowsQI(false), knowsQBV(false), wasFailed(false), wasTesting(false), fullTest(false), badReads(0),
      repairStep(0), throughLibusb(false), leftovers(true), savedCharge(-1)
{
    ZeroMemory(&pending, sizeof(pending));
    InitializeCriticalSection(&lock);
    stopEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    wakeEvent = CreateEventW(NULL, FALSE, FALSE, NULL);
    pauseEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    releasedEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
}

UpsMonitor::~UpsMonitor()
{
    Stop();
    CloseHandle(stopEvent);
    CloseHandle(wakeEvent);
    CloseHandle(pauseEvent);
    CloseHandle(releasedEvent);
    DeleteCriticalSection(&lock);
}

// ---------------------------------------------------------------------------------------------
// Called from the window

void UpsMonitor::Start(HWND w, UINT m)
{
    window = w;
    message = m;
    LoadBatterySettings();
    SavedState saved;
    if (LoadState(saved)) {
        cur.lastCutStart = saved.lastCutStart;
        cur.lastCutSeconds = saved.lastCutSeconds;
    }
    shared = cur;
    thread = CreateThread(NULL, 0, ThreadProc, this, 0, NULL);
}

bool UpsMonitor::Stop()
{
    if (!thread)
        return true;
    SetEvent(stopEvent);
    // A USB call to a dead chip can take seconds. Do not make the user wait for it.
    if (WaitForSingleObject(thread, 3000) != WAIT_OBJECT_0)
        return false;
    CloseHandle(thread);
    thread = NULL;
    return true;
}

UpsData UpsMonitor::Data()
{
    EnterCriticalSection(&lock);
    UpsData d = shared;
    LeaveCriticalSection(&lock);
    return d;
}

void UpsMonitor::Command(UpsCommand command, int minutes, bool comeBack)
{
    Request r = { command, minutes, comeBack };
    EnterCriticalSection(&lock);
    requests.push_back(r);
    LeaveCriticalSection(&lock);
    Wake();
}

void UpsMonitor::Wake()
{
    SetEvent(wakeEvent);
}

void UpsMonitor::Pause()
{
    ResetEvent(releasedEvent);
    SetEvent(pauseEvent);
    Wake();
    if (thread)
        WaitForSingleObject(releasedEvent, 8000);   // as long as the slowest USB call to a dead chip
}

void UpsMonitor::Resume()
{
    ResetEvent(pauseEvent);
    Wake();
}

void UpsMonitor::SettingsChanged()
{
    EnterCriticalSection(&lock);
    settingsChanged = true;
    LeaveCriticalSection(&lock);
    Wake();
}

void UpsMonitor::NewBattery()
{
    EnterCriticalSection(&lock);
    newBattery = true;
    LeaveCriticalSection(&lock);
    Wake();
}

void UpsMonitor::AskEverything()
{
    EnterCriticalSection(&lock);
    askEverything = true;
    LeaveCriticalSection(&lock);
    Wake();
}

void UpsMonitor::Measuring(bool on)
{
    EnterCriticalSection(&lock);
    measuring = on;
    LeaveCriticalSection(&lock);
    Wake();
}

static void StoreMeasured(const BatteryModel &b)
{
    g_config.factor = b.factor;
    g_config.learned = b.learned;
    g_config.lastRunMinutes = b.lastRunMinutes;
    g_config.lastRunWatts = b.lastRunWatts;
    g_config.lastRunTime = b.lastRunTime;
    SaveConfig();
}

// ---------------------------------------------------------------------------------------------
// The thread

DWORD WINAPI UpsMonitor::ThreadProc(void *self)
{
    ((UpsMonitor *)self)->Run();
    return 0;
}

void UpsMonitor::Run()
{
    HANDLE events[2] = { stopEvent, wakeEvent };
    do {
        DWORD wait = Step();
        Publish();
        if (WaitForMultipleObjects(2, events, FALSE, wait) == WAIT_OBJECT_0)
            break;
    } while (WaitForSingleObject(stopEvent, 0) != WAIT_OBJECT_0);
    CloseLink();
    battery.run.seconds = 0;            // closed in the normal way: this run does not end with a power loss
    Remember(true);
}

// Waits, but ends at once when the app closes or the USB connection has to be released.
void UpsMonitor::Nap(DWORD ms)
{
    HANDLE events[2] = { stopEvent, pauseEvent };
    WaitForMultipleObjects(2, events, FALSE, ms);
}

// One round: carry out commands, read the status, repair the connection. Returns the time to wait.
DWORD UpsMonitor::Step()
{
    EnterCriticalSection(&lock);
    bool reload = settingsChanged, fresh = newBattery, ask = askEverything;
    settingsChanged = newBattery = askEverything = false;
    battery.measuring = measuring;
    std::deque<Request> todo;
    todo.swap(requests);
    LeaveCriticalSection(&lock);

    if (reload)
        LoadBatterySettings();
    if (fresh) {
        battery.ForgetMeasured();
        battery.charge = 1.0;
        StoreMeasured(battery);
        Log(L"New batteries: the measured run time was cleared");
        Remember(true);
    }

    bool pausedNow = WaitForSingleObject(pauseEvent, 0) == WAIT_OBJECT_0;
    if (pausedNow) {
        CloseLink();
        SetEvent(releasedEvent);
        repairStep = 0;
        cur.problem = L"The USB connection is being restarted.";
    }
    bool connected = !pausedNow && (link || Connect());

    for (size_t i = 0; i < todo.size(); i++)
        Carry(todo[i]);
    if (ask)
        AskAll();
    if (!connected) {
        CheckPending();
        return pausedNow ? 500 : 2500;
    }

    if (ReadStatus()) {
        if (repairStep > 0) {
            cur.repairs++;
            Log(L"The UPS answers again after %d s", (int)((GetTickCount64() - brokenSince) / 1000));
        }
        badReads = repairStep = 0;
        cur.needsReplug = false;
        CheckPending();
        if (pending.active)
            return 1000;
        return cur.powerFailed || cur.testing || battery.measuring ? 2000 : g_config.pollSeconds * 1000;
    }

    if (badReads++ == 0)
        brokenSince = GetTickCount64();
    if (badReads < 3)
        return 400;
    Repair();
    return 200;
}

void UpsMonitor::CloseLink()
{
    delete link;
    link = NULL;
}

// The UPS is there but gives no valid answer. NUT 2.6.5 keeps waiting on the same connection here, which
// ends in "Data stale". So: let Windows drop the USB device and find it again, as if the cable had been
// unplugged and plugged, and open the connection anew.
void UpsMonitor::Repair()
{
    if (repairStep == 0 && badReads == 0)
        brokenSince = GetTickCount64();
    repairStep++;
    badReads = 0;
    CloseLink();
    // With Windows' HID driver a new connection is tried first; with libusb that alone never helps.
    bool replug = throughLibusb ? repairStep % 2 == 1 : repairStep % 2 == 0;
    // When it goes on for minutes, the UPS is probably just switched off. Then the port is restarted only now
    // and then, because Windows plays a sound every time.
    bool longTime = repairStep > 8;
    if (longTime)
        replug = repairStep % 40 == 0;
    bool tell = !longTime || replug;

    if (!replug) {
        if (tell)
            Log(L"No answer from the UPS, opening the connection again (step %d)", repairStep);
        Nap(500);
    } else if (ReplugThroughLibusb()) {
        Log(L"No answer from the UPS, USB port restarted (step %d)", repairStep);
        Nap(3000);                      // Windows needs a moment to find the device again
    } else {
        Log(L"No answer from the UPS and its USB port cannot be restarted from here (step %d)", repairStep);
        if (repairStep >= 3)
            cur.needsReplug = true;
        Nap(3000);
    }
    if (longTime)
        Nap(10000);
}

bool UpsMonitor::Connect()
{
    if (NutIsRunning()) {               // its driver holds the USB connection
        cur.problem = L"NUT is still running and keeps the UPS busy. Switch it off in Settings.";
        return false;
    }

    std::wstring hid, libusb, service;
    bool inUse = false;
    link = OpenHidLink(hid);
    if (link)
        throughLibusb = false;
    else if ((link = OpenLibusbLink(libusb, inUse)) != NULL)
        throughLibusb = true;
    if (!link) {
        std::wstring problem;
        bool repair = false;
        if (!FindUsbDevice(service)) {
            problem = L"The UPS was not found on USB. Check that it is on and the cable is in.";
            repairStep = 0;
            cur.needsReplug = false;
        } else if (inUse) {
            problem = L"The UPS is in use by another program. Close that program.";
        } else if (_wcsicmp(service.c_str(), L"libusb0") == 0 || _wcsicmp(service.c_str(), L"HidUsb") == 0) {
            problem = L"The UPS is on USB but does not react.";
            throughLibusb = _wcsicmp(service.c_str(), L"libusb0") == 0;
            repair = true;
        } else if (service.empty()) {
            problem = L"The UPS is on USB, but Windows has no driver for it. See README.";
        } else {
            problem = L"The UPS uses the driver " + service + L", which this app cannot use. See README.";
        }
        if (problem != cur.problem)
            Log(L"%ls [HID: %ls; libusb: %ls; driver: %ls]", problem.c_str(), hid.c_str(), libusb.c_str(),
                service.empty() ? L"none" : service.c_str());
        cur.problem = problem;
        if (repair)
            Repair();
        return false;
    }
    if (repairStep <= 8)
        Log(L"UPS opened through the %ls", link->Name());
    leftovers = true;
    if (!FindProtocol()) {
        cur.problem = L"The UPS is on USB but does not answer.";
        Repair();
        return false;
    }
    cur.connection = std::wstring(L"USB, ") + link->Name() + L", " + Widen(statusCommand.substr(0, statusCommand.size() - 1));
    ReadRatings();
    return true;
}

// Sends a command and collects the reply up to the carriage return.
UpsMonitor::Answer UpsMonitor::Query(const char *command, std::string &reply, DWORD timeoutMs)
{
    reply.clear();
    if (leftovers)
        link->Flush();
    leftovers = true;                   // until the reply has arrived in full
    size_t length = strlen(command);
    for (size_t i = 0; i < length; i += 8) {
        BYTE packet[8] = {};
        memcpy(packet, command + i, length - i < 8 ? length - i : 8);
        if (!link->Send(packet))
            return AnswerBroken;
    }
    ULONGLONG end = GetTickCount64() + timeoutMs + 1500;
    for (;;) {
        BYTE packet[8];
        int n = link->Receive(packet, reply.empty() ? timeoutMs : 700);
        if (n < 0)
            return AnswerBroken;
        if (n == 0)
            return AnswerNone;
        for (int i = 0; i < n; i++) {
            if (packet[i] == '\r') {
                leftovers = false;
                return AnswerOk;
            }
            if (packet[i])
                reply += (char)packet[i];
        }
        if (reply.size() > 200 || GetTickCount64() > end)
            return AnswerNone;
    }
}

static std::vector<std::string> Split(const std::string &s, size_t from)
{
    std::vector<std::string> parts;
    std::string part;
    for (size_t i = from; i <= s.size(); i++) {
        if (i == s.size() || s[i] == ' ') {
            if (!part.empty())
                parts.push_back(part);
            part.clear();
        } else {
            part += s[i];
        }
    }
    return parts;
}

// "226.0" gives 226, "---.-" gives NaN
static double Number(const std::string &s)
{
    if (s.empty() || s.find_first_not_of("0123456789.") != std::string::npos)
        return None;
    return atof(s.c_str());
}

// (226.0 195.0 226.0 014 49.0 27.5 30.0 00001000
//  input fault output load Hz battery temperature flags
static bool ParseStatus(const std::string &reply, UpsData &d)
{
    if (reply.empty() || reply[0] != '(')
        return false;
    std::vector<std::string> p = Split(reply, 1);
    if (p.size() < 8 || p[7].size() < 8 || p[7].find_first_not_of("01") != std::string::npos)
        return false;
    double volts = Number(p[5]), load = Number(p[3]);
    if (std::isnan(volts) || std::isnan(load) || std::isnan(Number(p[0])))
        return false;
    d.inputVolts = Number(p[0]);
    d.faultVolts = Number(p[1]);
    d.outputVolts = Number(p[2]);
    d.load = load;
    d.hertz = Number(p[4]);
    d.batteryVolts = volts;
    d.temperature = Number(p[6]);
    const std::string &bits = p[7];
    d.powerFailed = bits[0] == '1';
    d.batteryLow = bits[1] == '1';
    d.avr = bits[2] == '1';
    d.fault = bits[3] == '1';
    d.testing = bits[5] == '1';
    d.turnOffSet = bits[6] == '1';
    d.beeper = bits[7] == '1';
    return true;
}

bool UpsMonitor::FindProtocol()
{
    // The same commands, in the same order, as NUT's blazer_usb; the one that worked last time goes first.
    std::vector<std::string> commands;
    if (g_config.protocol[0])
        commands.push_back(std::string(g_config.protocol) + "\r");
    commands.push_back("Q1\r");
    commands.push_back("QS\r");
    commands.push_back("D\r");
    for (size_t i = 0; i < commands.size(); i++) {
        if (i > 0 && commands[i] == commands[0])
            continue;
        std::string reply;
        UpsData test;
        Answer a = Query(commands[i].c_str(), reply);
        if (a == AnswerOk && ParseStatus(reply, test)) {
            statusCommand = commands[i];
            strcpy(g_config.protocol, commands[i].substr(0, commands[i].size() - 1).c_str());
            Log(L"%ls answered: %ls", Widen(g_config.protocol).c_str(), Widen(reply).c_str());
            return true;
        }
        if (!reply.empty())
            Log(L"%ls gave no status: %ls", Widen(commands[i].substr(0, commands[i].size() - 1)).c_str(),
                Widen(reply).c_str());
        if (a == AnswerBroken || WaitForSingleObject(stopEvent, 0) == WAIT_OBJECT_0)
            return false;
        if (a == AnswerNone && repairStep > 0 && g_config.protocol[0])
            return false;               // silent on a command that it knows: it hangs, the others will not help
    }
    return false;
}

void UpsMonitor::ReadRatings()
{
    std::string reply;
    voltsFactor = 0;
    knowsQI = knowsQBV = false;

    // #220.0 003 24.00 50.0   volts, amps, battery volts, Hz
    for (int i = 0; i < 3; i++) {
        if (Query("F\r", reply) != AnswerOk || reply.size() < 15 || reply[0] != '#')
            continue;
        std::vector<std::string> p = Split(reply, 1);
        if (p.size() < 4)
            continue;
        cur.ratedVolts = Number(p[0]);
        cur.ratedAmps = Number(p[1]);
        cur.ratedBattery = Number(p[2]);
        cur.ratedHertz = Number(p[3]);
        break;
    }
    Log(L"F answered: %ls", Widen(reply).c_str());

    // #maker (15 characters) model (10) version (10); many UPSes leave it blank
    if (Query("I\r", reply) == AnswerOk && !reply.empty() && reply[0] == '#') {
        std::vector<std::string> p = Split(reply, 1);
        std::string text;
        for (size_t i = 0; i < p.size(); i++)
            if (p[i].find_first_not_of("-0") != std::string::npos)
                text += (text.empty() ? "" : " ") + p[i];
        cur.model = Widen(text);
    }
    Log(L"I answered: %ls", Widen(reply).c_str());

    // Voltronic UPSes of protocol V or H also know QI, which tells more
    if (Query("M\r", reply, 800) == AnswerOk && (reply == "V" || reply == "H")) {
        knowsQI = true;
    }
    Log(L"M answered: %ls", Widen(reply).c_str());
    if (!knowsQI) {                     // others of the family know QBV instead
        knowsQBV = Query("QBV\r", reply, 800) == AnswerOk && reply[0] == '(' && Split(reply, 1).size() >= 5;
        Log(L"QBV answered: %ls", Widen(reply).c_str());
    }
    lastExtras = 0;
}

// QI:  (100 00979 50.0 000.3 177 290 0 0000010000112000
//       charge  seconds  Hz  amps  lowest and highest input
// QBV: (026.5 02 01 068 024
//       volts, batteries, strings, charge, minutes
void UpsMonitor::ReadExtras()
{
    if ((!knowsQI && !knowsQBV) || GetTickCount64() - lastExtras < 9000)
        return;
    std::string reply;
    if (Query(knowsQI ? "QI\r" : "QBV\r", reply, 1000) != AnswerOk || reply.size() < 15 || reply[0] != '(')
        return;
    if (lastExtras == 0)
        Log(L"%ls answered: %ls", knowsQI ? L"QI" : L"QBV", Widen(reply).c_str());
    lastExtras = GetTickCount64();
    std::vector<std::string> p = Split(reply, 1);
    if (knowsQI && p.size() >= 6) {
        cur.upsCharge = Number(p[0]);
        cur.upsMinutes = Number(p[1]) / 60.0;
        cur.inputHertz = Number(p[2]);
        if (Number(p[4]) > 0 && Number(p[5]) > Number(p[4])) {
            cur.rangeLow = Number(p[4]);
            cur.rangeHigh = Number(p[5]);
        }
    } else if (knowsQBV && p.size() >= 5) {
        cur.upsCharge = Number(p[3]);
        cur.upsMinutes = Number(p[4]);
        if (cur.upsMinutes >= 255)      // the largest value it can show means "unknown"
            cur.upsMinutes = None;
    }
}

bool UpsMonitor::ReadStatus()
{
    std::string reply;
    Answer a = Query(statusCommand.c_str(), reply);
    if (a != AnswerOk || !ParseStatus(reply, cur)) {
        leftovers = true;
        if (badReads == 0)
            Log(L"Bad answer: %ls [%ls]", a == AnswerOk ? L"garbled" : a == AnswerNone ? L"timeout" : L"USB error",
                Widen(reply).c_str());
        return false;
    }
    if (voltsFactor == 0) {
        // Bring the voltage of one cell or one battery up to the whole set.
        voltsFactor = 1;
        if (!std::isnan(cur.ratedBattery) && cur.batteryVolts > 0.5)
            for (int packs = 1; packs <= 24; packs++)
                if (packs * cur.batteryVolts >= 0.8 * cur.ratedBattery
                        && packs * cur.batteryVolts <= 1.25 * cur.ratedBattery) {
                    voltsFactor = packs;
                    break;
                }
    }
    cur.batteryVolts *= voltsFactor;
    ReadExtras();
    NewReadings();
    return true;
}

// Works out charge and time, and keeps track of power cuts.
void UpsMonitor::NewReadings()
{
    ULONGLONG tick = GetTickCount64();
    long long now = (long long)time(NULL);
    bool onBattery = cur.powerFailed || cur.testing;

    battery.blocks = std::isnan(cur.ratedBattery) || cur.ratedBattery < 6 ? 2 : (int)(cur.ratedBattery / 12.0 + 0.5);
    if (battery.blocks < 1)
        battery.blocks = 1;

    double seconds = (tick - lastUpdate) / 1000.0;
    bool gap = batteryStarted && seconds > 600;         // the PC was asleep
    bool measured = false;
    if (!batteryStarted) {
        SavedState saved;
        BatteryModel::Past past = BatteryModel::Unknown;
        double hours = 0, charge = 0;
        if (LoadState(saved) && saved.time <= now) {
            hours = (now - saved.time) / 3600.0;
            charge = saved.charge;
            past = saved.onBattery ? BatteryModel::WasOnBattery : BatteryModel::WasOnMains;
            long long pcStarted = now - (long long)(tick / 1000);
            if (saved.runSeconds > 0 && pcStarted > saved.time) {
                // The last sign of life was during a power cut, and after that the PC started anew. With a low
                // voltage at the end, the battery was used up. Otherwise somebody just switched the PC off.
                Log(L"The PC went off during a power cut after %.1f min, charge by voltage %.0f %%",
                    saved.runSeconds / 60, saved.runByVoltage * 100);
                if (saved.runByVoltage < 0.5) {
                    past = BatteryModel::LostPower;
                    battery.run.startCharge = saved.runStartCharge;
                    battery.run.used = saved.runUsed;
                    battery.run.seconds = saved.runSeconds;
                    battery.run.wattSeconds = saved.runWattSeconds;
                    measured = cur.measuredAtStart = battery.FinishRun(0, saved.time);
                }
            }
        }
        battery.Start(past, charge, hours, onBattery, cur.batteryVolts, cur.load);
        batteryStarted = true;
        seconds = 0;
    } else if (gap) {
        battery.Start(wasFailed ? BatteryModel::WasOnBattery : BatteryModel::WasOnMains, battery.charge, seconds / 3600.0,
                      onBattery, cur.batteryVolts, cur.load);
        seconds = 0;
    }
    lastUpdate = lastGood = tick;

    // A full test ends when the battery is low, but not every UPS shows that in its status.
    if (wasTesting && !cur.testing) {
        if (fullTest && !cur.powerFailed && battery.LooksEmpty())
            measured = battery.FinishRun(0.07, now) || measured;
        fullTest = false;
    }
    wasTesting = cur.testing;

    if (battery.Update(seconds, onBattery, cur.load, cur.batteryVolts, cur.batteryLow, now) || measured) {
        StoreMeasured(battery);
        Log(L"Full run measured: %.1f min at %.0f W, factor %.2f", battery.lastRunMinutes, battery.lastRunWatts,
            battery.factor);
    }

    if (cur.powerFailed && !wasFailed) {
        cur.cutStart = now;
        Log(L"Power failed. Battery %.1f V, load %.0f %%, about %.0f min left", cur.batteryVolts, cur.load,
            battery.MinutesLeft());
    } else if (!cur.powerFailed && wasFailed) {
        // While the PC was asleep nobody saw the power return, so only the time that was seen counts.
        long long end = gap ? cur.lastAnswer : now;
        cur.lastCutStart = cur.cutStart;
        cur.lastCutSeconds = (int)(end - cur.cutStart);
        cur.cutStart = 0;
        Log(L"Power is back after %d s. Battery %.1f V, charge about %.0f %%", cur.lastCutSeconds,
            cur.batteryVolts, battery.charge * 100);
    }
    bool changed = cur.powerFailed != wasFailed;
    wasFailed = cur.powerFailed;

    cur.lastAnswer = now;
    cur.charge = battery.charge * 100.0;
    cur.minutesLeft = battery.MinutesLeft();
    cur.minutesToFull = battery.MinutesToFull();
    cur.learned = battery.learned;
    cur.lastRunMinutes = battery.lastRunMinutes;
    cur.lastRunWatts = battery.lastRunWatts;
    cur.lastRunTime = battery.lastRunTime;
    cur.ofNew = battery.learned ? battery.factor / BatteryModel::DefaultFactor * 100.0 : None;
    Remember(changed);
}

// ---------------------------------------------------------------------------------------------
// Commands

void UpsMonitor::Carry(const Request &r)
{
    CommandResult result = CommandNotSent;
    if (link) {
        char text[16] = "";
        switch (r.command) {
        case QuickTest:     strcpy(text, "T\r"); break;
        case FullTest:      strcpy(text, "TL\r"); break;
        case StopTest:      strcpy(text, "CT\r"); fullTest = false; break;
        case ToggleBeeper:  strcpy(text, "Q\r"); break;
        case CancelTurnOff: strcpy(text, "C\r"); break;
        case TurnOff:       // S02R0003 = off in 2 minutes, on again 3 minutes later when there is power; R0000 = stay off
            sprintf(text, "S%02dR%04d\r", r.minutes < 1 ? 1 : r.minutes > 9 ? 9 : r.minutes, r.comeBack ? 3 : 0);
            break;
        }
        // Most UPSes carry a command out without a reply. Those that do not know it send it back or say NAK.
        std::string reply;
        Answer a = Query(text, reply, 500);
        std::string sent(text, strlen(text) - 1);
        Log(L"Command %ls sent, answer: %ls", Widen(sent).c_str(), reply.empty() ? L"none" : Widen(reply).c_str());
        if (a == AnswerOk && (reply == sent || reply == "N" || reply.find("NAK") != std::string::npos)) {
            result = CommandRefused;
        } else if (a != AnswerBroken) {
            // The next readings show whether it did what was asked.
            pending.active = true;
            pending.command = r.command;
            pending.beeper = !cur.beeper;
            pending.until = GetTickCount64() + (r.command == ToggleBeeper ? 40000 : 8000);
            cur.beeperChanging = r.command == ToggleBeeper;
            return;
        }
    }
    PostMessageW(window, message, 1, MAKELPARAM(r.command, result));
}

void UpsMonitor::CheckPending()
{
    if (!pending.active)
        return;
    bool done = false;
    switch (pending.command) {
    case QuickTest:
    case FullTest:      done = cur.testing; break;
    case StopTest:      done = !cur.testing; break;
    case ToggleBeeper:  done = cur.beeper == pending.beeper; break;
    case TurnOff:       done = cur.turnOffSet; break;
    case CancelTurnOff: done = !cur.turnOffSet; break;
    }
    if (!link)
        done = false;                   // the readings are old
    if (!done && GetTickCount64() < pending.until)
        return;
    if (pending.command == FullTest)
        fullTest = done;
    pending.active = false;
    cur.beeperChanging = false;
    PostMessageW(window, message, 1, MAKELPARAM(pending.command, done ? CommandDone : CommandNotConfirmed));
}

// The questions of the Megatec and Voltronic protocols. None of them switches or changes anything.
void UpsMonitor::AskAll()
{
    static const char *const questions[][2] = {
        { "QS", "status, Voltronic" }, { "Q1", "status, Megatec" }, { "D", "status, old Megatec" },
        { "F", "rated values" }, { "I", "maker, model, version" }, { "M", "protocol letter" },
        { "QI", "charge, run time, input range" }, { "QBV", "battery data" }, { "QPI", "protocol number" },
        { "QMD", "model data" }, { "QRI", "rated values" }, { "QGS", "general status" }, { "QMOD", "mode" },
        { "QWS", "warnings" }, { "QFS", "last fault" }, { "QFLAG", "options that are on or off" },
        { "QVFW", "firmware" }, { "QID", "serial number" }, { "QSK1", "outlet group 1" }, { "QHE", "eco mode range" }
    };
    bool saved = false;
    if (link) {
        cur.asking = true;
        Publish();
        SYSTEMTIME t;
        GetLocalTime(&t);
        char line[160];
        sprintf(line, "Vesta UPS Monitor: what the UPS answered on %04d-%02d-%02d %02d:%02d\r\n", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute);
        std::string text = line;
        for (size_t i = 0; i < cur.connection.size(); i++)
            text += (char)cur.connection[i];
        text += "\r\nOnly questions were sent, nothing was switched.\r\n\r\n";
        for (size_t i = 0; i < sizeof(questions) / sizeof(questions[0]) && link; i++) {
            std::string reply, shown;
            Answer a = Query((std::string(questions[i][0]) + "\r").c_str(), reply, 1200);
            for (size_t k = 0; k < reply.size(); k++) {
                char hex[8];
                sprintf(hex, "<%02X>", (unsigned char)reply[k]);
                shown += reply[k] >= 32 && reply[k] < 127 ? std::string(1, reply[k]) : std::string(hex);
            }
            if (reply == questions[i][0] || reply.find("NAK") != std::string::npos || reply == "N")
                shown = "- (not known: " + shown + ")";
            else if (a != AnswerOk)
                shown = (a == AnswerBroken ? "- (USB error) " : "- (no answer) ") + shown;
            sprintf(line, "%-6s %-30s ", questions[i][0], questions[i][1]);
            text += line + shown + "\r\n";
            if (WaitForSingleObject(stopEvent, 0) == WAIT_OBJECT_0)
                break;
            if (i % 3 == 2) {                   // keep an eye on the power meanwhile
                ReadStatus();
                Publish();
            }
        }
        cur.asking = false;
        saved = SaveAnswers(text);
        Log(L"Asked the UPS everything, answers saved: %ls", saved ? L"yes" : L"no");
    }
    PostMessageW(window, message, 2, saved ? 1 : 0);
}

// ---------------------------------------------------------------------------------------------
// Results and state

void UpsMonitor::Publish()
{
    cur.answering = lastGood != 0 && GetTickCount64() - lastGood < 13000 && (link || repairStep > 0);
    EnterCriticalSection(&lock);
    shared = cur;
    LeaveCriticalSection(&lock);
    PostMessageW(window, message, 0, 0);
}

void UpsMonitor::LoadBatterySettings()
{
    battery.ratedWatts = g_config.ratedWatts;
    battery.blockAh = g_config.blockAh;
    battery.chargeHours = g_config.chargeHours;
    if (!batteryStarted) {
        battery.factor = g_config.factor;
        battery.learned = g_config.learned;
        battery.lastRunMinutes = g_config.lastRunMinutes;
        battery.lastRunWatts = g_config.lastRunWatts;
        battery.lastRunTime = g_config.lastRunTime;
    }
}

// Keeps the charge and the present run on disk: every 10 s on battery, with every reading when it gets low,
// on mains only when it changes.
void UpsMonitor::Remember(bool now)
{
    ULONGLONG tick = GetTickCount64();
    bool running = wasFailed && battery.run.seconds > 0;
    if (!batteryStarted || (!now && (running ? battery.run.byVoltage > 0.6 && tick - lastSave < 10000
                                             : tick - lastSave < 60000 || fabs(battery.charge - savedCharge) < 0.004)))
        return;
    lastSave = tick;
    savedCharge = battery.charge;
    SavedState s;
    s.time = (long long)time(NULL);
    s.charge = battery.charge;
    s.onBattery = wasFailed;
    s.lastCutStart = wasFailed ? cur.cutStart : cur.lastCutStart;
    s.lastCutSeconds = wasFailed ? (int)(s.time - cur.cutStart) : cur.lastCutSeconds;
    s.runStartCharge = battery.run.startCharge;
    s.runUsed = battery.run.used;
    s.runSeconds = running ? battery.run.seconds : 0;
    s.runWattSeconds = battery.run.wattSeconds;
    s.runByVoltage = battery.run.byVoltage;
    SaveState(s);
}
