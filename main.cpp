// main.cpp - the window, the icon in the notification area, the dialogs.
#include "classic.h"
#include "resource.h"
#include "system.h"
#include "ups.h"
#include "util.h"
#include <shellapi.h>
#include <windowsx.h>
#include <dbt.h>
#include <climits>
#include <cmath>
#include <cstdio>
#include <ctime>

using namespace classic;

static const wchar_t AppTitle[] = L"Vesta UPS Monitor";
static const UINT WM_UPS = WM_APP + 1, WM_TRAY = WM_APP + 2, WM_FIRSTRUN = WM_APP + 3;
static UINT g_taskbarCreated, g_showMessage;

enum { IdTest = 101, IdBeeper, IdTurnOff, IdSettings, IdOpen, IdClose, IdQuickTest, IdMeasure, IdStopTest };
enum { TimerSecond = 1, TimerTray, TimerForce };

// ---------------------------------------------------------------------------------------------
// Texts

static const wchar_t NoValue[] = L"\x2013";

static std::wstring Value(double v, const wchar_t *format)
{
    return std::isnan(v) ? std::wstring(NoValue) : Fmt(format, v);
}

static std::wstring Minutes(double m)
{
    if (std::isnan(m))
        return NoValue;
    if (m < 1)
        return L"less than 1 min";
    int n = (int)m;
    return n < 60 ? Fmt(L"%d min", n) : Fmt(L"%d h %02d min", n / 60, n % 60);
}

static std::wstring About(double m)     // start of a sentence: "About 34 min", "Less than 1 min"
{
    return m < 1 ? std::wstring(L"Less than 1 min") : L"About " + Minutes(m);
}

// The measured run: "19 min at 96 W"
static std::wstring Lasted(const UpsData &d)
{
    return Minutes(d.lastRunMinutes + 0.5) + Fmt(L" at %.0f W", d.lastRunWatts);
}

static std::wstring Duration(long long s)
{
    if (s < 0)
        s = 0;
    if (s < 60)
        return Fmt(L"%d s", (int)s);
    return Minutes(s / 60.0);
}

static std::wstring Clock(long long s)
{
    if (s < 0)
        s = 0;
    int n = (int)s;
    return n >= 3600 ? Fmt(L"%d:%02d:%02d", n / 3600, n / 60 % 60, n % 60) : Fmt(L"%d:%02d", n / 60, n % 60);
}

static SYSTEMTIME Local(long long t)
{
    ULARGE_INTEGER n;
    n.QuadPart = (ULONGLONG)(t + 11644473600LL) * 10000000;     // time_t to FILETIME
    FILETIME f = { n.LowPart, n.HighPart };
    SYSTEMTIME utc, local;
    FileTimeToSystemTime(&f, &utc);
    SystemTimeToTzSpecificLocalTime(NULL, &utc, &local);
    return local;
}

static bool Today(long long t)
{
    SYSTEMTIME now = Local((long long)time(NULL)), then = Local(t);
    return now.wYear == then.wYear && now.wMonth == then.wMonth && now.wDay == then.wDay;
}

static const wchar_t *Month(int m)
{
    static const wchar_t *const names[] = { L"Jan", L"Feb", L"Mar", L"Apr", L"May", L"Jun", L"Jul", L"Aug", L"Sep", L"Oct", L"Nov", L"Dec" };
    return names[m - 1];
}

// "08:12" today, "21 Dec 08:12" before
static std::wstring When(long long t, bool seconds = false)
{
    SYSTEMTIME then = Local(t);
    std::wstring clock = Fmt(seconds ? L"%02d:%02d:%02d" : L"%02d:%02d", then.wHour, then.wMinute, then.wSecond);
    return Today(t) ? clock : Fmt(L"%d %ls ", then.wDay, Month(then.wMonth)) + clock;
}

// The last power cut has to fit into its row: "08:12, 14 min" today, "21 Dec, 1 h 14 min" before
static std::wstring Cut(long long start, int seconds)
{
    if (!start)
        return L"none seen";
    SYSTEMTIME then = Local(start);
    return (Today(start) ? When(start) : Fmt(L"%d %ls", then.wDay, Month(then.wMonth))) + L", " + Duration(seconds);
}

// ---------------------------------------------------------------------------------------------
// What the readings mean

enum Condition { NoAnswer, Mains, Testing, OnBattery, BatteryLow, Overload, Fault };

static Condition Judge(const UpsData &d)
{
    if (!d.answering)
        return NoAnswer;
    if (d.load > 100)
        return Overload;
    if (d.powerFailed) {
        int few = g_config.lowMinutes > 5 ? g_config.lowMinutes : 5;
        return d.batteryLow || d.minutesLeft < few ? BatteryLow : OnBattery;
    }
    if (d.fault)
        return Fault;
    return d.testing ? Testing : Mains;
}

static bool CanMeasure(const UpsData &d)
{
    return d.answering && !d.powerFailed && !d.testing && !d.turnOffSet;
}

static Tone ToneOf(Condition c)
{
    return c == NoAnswer ? Grey : c == Mains ? Green : c == OnBattery || c == Testing ? Yellow : Red;
}

static BatteryMark MarkOf(Condition c)
{
    return c == NoAnswer ? CrossMark : ToneOf(c) == Red ? AlertMark : NoMark;
}

// Voltage correction: the UPS raises or lowers the mains voltage without using the battery.
static const wchar_t *Correction(const UpsData &d)
{
    if (!d.avr || d.powerFailed)
        return L"Off";
    if (d.outputVolts > d.inputVolts * 1.03)
        return L"Raising";
    if (d.outputVolts < d.inputVolts * 0.97)
        return L"Lowering";
    return L"On";
}

// ---------------------------------------------------------------------------------------------
// Settings

class SettingsWindow : public Window
{
public:
    SettingsWindow(UpsMonitor &monitor) : ups(monitor), data(monitor.Data()), nutRunning(NutIsRunning()), newBattery(false) {}

    int Run(HWND owner)         // IdMeasure = the user wants to measure the battery
    {
        if (!Create(owner, L"Settings", 372, 427, false, 0))
            return IDCANCEL;
        start = AddButton(1001, L"Start with Windows, in the notification area", CheckBox, 12, 10, 340, 17);
        messages = AddButton(1002, L"Show a message when the power fails or returns", CheckBox, 12, 30, 340, 17);
        SetChecked(start, AutostartOn());
        SetChecked(messages, g_config.messages);

        bool canHibernate = CanHibernate();
        action[0] = AddButton(1010, L"Do nothing", RadioButton, 22, 74, 320, 17);
        action[1] = AddButton(1011, canHibernate ? L"Hibernate Windows (open work is kept)"
                              : L"Hibernate Windows (not available on this PC)", RadioButton, 22, 92, 320, 17);
        action[2] = AddButton(1012, L"Shut Windows down", RadioButton, 22, 110, 320, 17);
        EnableWindow(action[1], canHibernate);
        SetChecked(action[g_config.lowAction], true);
        minutes = AddEdit(1013, Fmt(L"%d", g_config.lowMinutes), 60, 132, 34);

        capacity = AddEdit(1020, Fmt(L"%.1f", g_config.blockAh), 118, 184, 40);
        recharge = AddEdit(1021, Fmt(L"%.1f", g_config.chargeHours), 264, 184, 40);
        measure = AddButton(IdMeasure, L"Measure...", PushButton, 226, 212, 122, 23);
        AddButton(1022, L"New batteries fitted...", PushButton, 226, 239, 122, 23);

        usb = AddButton(1030, nutRunning ? L"Switch NUT off..." : L"Restart USB port", PushButton, 226, 311, 122, 23);
        ask = AddButton(1031, L"Ask the UPS...", PushButton, 226, 338, 122, 23);

        AddButton(1040, L"Open log", PushButton, 10, 393, 84, 23);
        AddButton(IDOK, L"OK", PushButton, 188, 393, 84, 23);
        AddButton(IDCANCEL, L"Cancel", PushButton, 278, 393, 84, 23);
        SetDefault(IDOK);
        Update();
        SetTimer(hwnd, 1, 1000, NULL);
        return RunModal(owner);
    }

protected:
    bool Message(UINT m, WPARAM, LPARAM, LRESULT &)
    {
        if (m != WM_TIMER)
            return false;
        data = ups.Data();
        Update();
        Redraw();
        return true;
    }

    void Update()
    {
        EnableWindow(ask, data.answering && !data.asking);
        EnableWindow(measure, CanMeasure(data));
        EnableWindow(capacity, !data.learned || newBattery);    // a measured time does not depend on it
    }

    void Paint(HDC dc)
    {
        const UINT left = DT_LEFT | DT_VCENTER | DT_SINGLELINE;
        GroupBox(dc, R(10, 56, 352, 104), L"When the battery is almost empty", font, Px());
        Text(dc, R(22, 132, 40, 21), L"when", font, Black, left);
        Text(dc, R(100, 132, 250, 21), L"minutes are left, or the UPS says \"low\"", font, Black, left);

        GroupBox(dc, R(10, 166, 352, 105), L"Battery, for the time estimate", font, Px());
        Text(dc, R(22, 184, 96, 21), L"One battery, Ah:", font, Black, left);
        Text(dc, R(172, 184, 92, 21), L"Recharge, hours:", font, Black, left);
        std::wstring run = newBattery ? L"Will be measured anew."
            : data.learned ? L"Measured: " + Lasted(data)
            : L"Not measured yet: first estimate.";
        Text(dc, R(22, 212, 200, 23), run, font, Black, left);
        Text(dc, R(22, 239, 200, 23), data.learned && !newBattery ? L"Measured, so the Ah is not needed."
             : L"Ah not known? Leave 7 and measure.", font, Black, left);

        GroupBox(dc, R(10, 277, 352, 93), L"Connection", font, Px());
        std::wstring line = data.answering ? data.connection : data.problem.empty() ? L"No answer from the UPS." : data.problem;
        Text(dc, R(22, 293, 330, 15), line, font, Black, left | DT_END_ELLIPSIS);
        Text(dc, R(22, 311, 200, 23), Fmt(L"Repaired since start: %d", data.repairs), font, Black, left);
        Text(dc, R(22, 338, 200, 23), data.asking ? L"Asking, this takes half a minute..." : L"Everything the UPS can tell:", font, Black, left);

        Text(dc, R(100, 393, 84, 23), L"Version " APP_VERSION, font, Shadow, left);
        // line above the buttons
        RECT l = R(10, 380, 352, 0);
        Fill(dc, l.left, l.top, l.right - l.left, Px(), Shadow);
        Fill(dc, l.left, l.top + Px(), l.right - l.left, Px(), White);
    }

    // Reads a number; tells the user and returns false when it makes no sense.
    bool ReadNumber(HWND edit, double lo, double hi, double &value)
    {
        wchar_t text[32], *end;
        GetWindowTextW(edit, text, 32);
        for (wchar_t *p = text; *p; p++)
            if (*p == L',')
                *p = L'.';
        double v = wcstod(text, &end);
        while (*end == L' ')
            end++;
        if (end != text && !*end && v >= lo && v <= hi) {
            value = v;
            return true;
        }
        ShowBox(hwnd, L"Settings", Fmt(L"Enter a number from %g to %g.", lo, hi), InfoIcon, L"OK");
        SetFocus(edit);
        return false;
    }

    void Command(int id)
    {
        switch (id) {
        case IDOK:
        case IdMeasure: {
            double left = 0, ah = 0, hours = 0;
            if (!ReadNumber(minutes, 1, 60, left) || !ReadNumber(capacity, 1, 300, ah) || !ReadNumber(recharge, 0.5, 100, hours))
                return;
            if (Checked(start) != AutostartOn() && !SetAutostart(Checked(start)))
                ShowBox(hwnd, AppTitle, L"Windows did not accept the start-up entry.", WarningIcon, L"OK");
            g_config.messages = Checked(messages);
            for (int i = 0; i < 3; i++)
                if (Checked(action[i]))
                    g_config.lowAction = i;
            g_config.lowMinutes = (int)left;
            g_config.blockAh = ah;
            g_config.chargeHours = hours;
            SaveConfig();
            ups.SettingsChanged();
            if (newBattery)
                ups.NewBattery();
            EndModal(id);
            break;
        }
        case IDCANCEL:
            EndModal(IDCANCEL);
            break;
        case 1022:
            if (ShowBox(hwnd, L"New batteries", L"Forget the measured run time and start again with full, new batteries?",
                        QuestionIcon, L"Yes", L"No", 2) == 1) {
                newBattery = true;
                Update();
                Redraw();
            }
            break;
        case 1030:
            if (nutRunning)
                SwitchNutOff();
            else
                RestartPort(hwnd, ups);
            nutRunning = NutIsRunning();
            SetButtonText(usb, nutRunning ? L"Switch NUT off..." : L"Restart USB port");
            data = ups.Data();
            Redraw();
            break;
        case 1031:
            EnableWindow(ask, FALSE);
            ups.AskEverything();            // the main window opens the list when it is there
            break;
        case 1040:
            ShellExecuteW(hwnd, L"open", L"notepad.exe", (L"\"" + LogPath() + L"\"").c_str(), NULL, SW_SHOWNORMAL);
            break;
        }
    }

    void SwitchNutOff()
    {
        ElevatedResult r = StopNut(hwnd);
        if (r == ElevatedFailed)
            ShowBox(hwnd, AppTitle, L"NUT could not be stopped. Stop the service \"Network UPS Tools\" in Windows Services.", WarningIcon, L"OK");
        ups.Wake();
    }

public:
    static void RestartPort(HWND owner, UpsMonitor &ups)
    {
        HCURSOR old = SetCursor(LoadCursorW(NULL, (LPCWSTR)IDC_WAIT));
        ups.Pause();
        SetCursor(old);
        ElevatedResult r = RestartUsbPort(owner);
        ups.Resume();
        if (r == ElevatedFailed)
            ShowBox(owner, AppTitle, L"Windows could not restart the USB port of the UPS. Unplug the USB cable and plug it in again. "
                    L"The app then finds the UPS by itself.", WarningIcon, L"OK");
    }

private:
    UpsMonitor &ups;
    UpsData data;
    bool nutRunning, newBattery;
    HWND start, messages, action[3], minutes, capacity, recharge, measure, usb, ask;
};

// ---------------------------------------------------------------------------------------------
// Turn the UPS off

class TurnOffWindow : public Window
{
public:
    int minutes;
    bool comeBack, windowsFirst;

    bool Run(HWND owner)
    {
        minutes = 2;
        comeBack = windowsFirst = true;
        if (!Create(owner, L"Turn off the UPS", 330, 172, false, 0))
            return false;
        edit = AddEdit(1101, L"2", 122, 58, 30);
        back = AddButton(1102, L"Turn on again when there is mains power", CheckBox, 54, 86, 266, 17);
        first = AddButton(1103, L"Shut Windows down first", CheckBox, 54, 106, 266, 17);
        SetChecked(back, true);
        SetChecked(first, true);
        AddButton(IDOK, L"Turn off", PushButton, 146, 138, 84, 23);
        AddButton(IDCANCEL, L"Cancel", PushButton, 236, 138, 84, 23);
        SetDefault(IDCANCEL);
        return RunModal(owner) == IDOK;
    }

protected:
    void Paint(HDC dc)
    {
        MessageIcon(dc, S(11), S(12), S(32), WarningIcon);
        Text(dc, R(56, 12, 264, 40), L"This cuts the power to everything that is plugged into the UPS, this PC included.",
             font, Black, DT_LEFT | DT_WORDBREAK);
        Text(dc, R(56, 58, 66, 21), L"Turn off in", font, Black, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        Text(dc, R(158, 58, 160, 21), L"minutes (1 to 9)", font, Black, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    }

    void Command(int id)
    {
        if (id == IDCANCEL) {
            EndModal(IDCANCEL);
        } else if (id == IDOK) {
            wchar_t text[16];
            GetWindowTextW(edit, text, 16);
            minutes = _wtoi(text);
            if (minutes < 1 || minutes > 9) {
                ShowBox(hwnd, AppTitle, L"The UPS takes 1 to 9 minutes.", InfoIcon, L"OK");
                SetFocus(edit);
                return;
            }
            comeBack = Checked(back);
            windowsFirst = Checked(first);
            EndModal(IDOK);
        }
    }

private:
    HWND edit, back, first;
};

// ---------------------------------------------------------------------------------------------
// Countdown before Windows is hibernated or shut down

class CountdownWindow : public Window
{
public:
    enum { Running, Cancelled, Now };
    int seconds, state;

    CountdownWindow() : seconds(60), state(Running), hibernate(false) {}
    bool Open(int lowAction)
    {
        hibernate = lowAction == ActionHibernate;
        if (!Create(NULL, L"Battery almost empty", 330, 100, false, WS_EX_TOPMOST | WS_EX_APPWINDOW))
            return false;
        AddButton(1, hibernate ? L"Hibernate now" : L"Shut down now", PushButton, 128, 66, 100, 23);
        AddButton(2, L"Cancel", PushButton, 234, 66, 84, 23);
        SetDefault(2);
        Show(NULL, false);          // without taking the keyboard: Enter meant for another program must not cancel it
        MessageBeep(MB_ICONWARNING);
        return true;
    }
    void Tick()
    {
        seconds--;
        Redraw();
    }

protected:
    void Paint(HDC dc)
    {
        MessageIcon(dc, S(11), S(12), S(32), WarningIcon);
        Text(dc, R(56, 12, 264, 44), Fmt(L"The UPS battery is almost empty.\nWindows will %ls in %d seconds.",
             hibernate ? L"hibernate" : L"shut down", seconds < 0 ? 0 : seconds), font, Black, DT_LEFT | DT_WORDBREAK);
    }
    void Command(int id) { state = id == 1 ? Now : Cancelled; }
    void CloseClicked() { state = Cancelled; }

private:
    bool hibernate;
};

// ---------------------------------------------------------------------------------------------
// Measuring the battery: a small window that says what to do next

class MeasureWindow : public Window
{
public:
    bool closed;                // the main window then deletes it

    MeasureWindow(UpsMonitor &monitor) : closed(false), ups(monitor), step(Asking), byItself(false), before(0), began(0),
                                         beeps(0), button(NULL) {}

    bool Open(HWND nextTo)
    {
        if (!Create(NULL, L"Measure the battery", 344, 112, false, WS_EX_APPWINDOW))
            return false;
        button = AddButton(IDCANCEL, L"Cancel", PushButton, 249, 79, 84, 23);
        SetDefault(IDCANCEL);
        data = ups.Data();
        before = data.lastRunTime;
        Log(L"Measuring the battery");
        ups.Measuring(true);
        ups.Command(FullTest);          // a UPS that can do this by itself does not have to be unplugged
        Show(nextTo);
        return true;
    }

    bool Busy() const { return !closed && step < PlugIn; }

    void TestAnswer(CommandResult result)
    {
        if (step != Asking)
            return;
        byItself = result == CommandDone && !data.powerFailed;
        GoTo(byItself || data.powerFailed ? Running : Unplug);
    }

    void NewData(const UpsData &d)
    {
        data = d;
        bool onBattery = data.powerFailed || data.testing;
        if (Busy() && data.lastRunTime != before)
            GoTo(data.powerFailed ? PlugIn : Done);
        else if (!data.answering)
            ;                           // the app reconnects by itself, the battery goes on meanwhile
        else if (step == Unplug && data.powerFailed)
            GoTo(Running);
        else if (step == Running && !onBattery)
            GoTo(byItself && (long long)time(NULL) - began < 60 ? Unplug : Stopped);    // Unplug: it was only a short test
        else if (step == PlugIn && !data.powerFailed)
            GoTo(Done);
        if (data.answering && data.powerFailed)
            byItself = false;           // unplugged, or a real power cut
        Redraw();
    }

    void Tick()                         // every second
    {
        if (step == PlugIn && beeps++ % 3 == 0)
            MessageBeep(MB_ICONWARNING);
        if (step == Unplug || step == PlugIn)
            ToFront();
        Redraw();
    }

    // On top of other windows while there is something to do or to read, without taking the keyboard
    void ToFront()
    {
        bool stay = step == Unplug || step >= PlugIn;
        SetWindowPos(hwnd, stay ? HWND_TOPMOST : HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }

    void Finish()
    {
        if (Busy()) {
            Log(L"Measuring stopped by the user");
            if (byItself)
                ups.Command(StopTest);
        }
        ups.Measuring(false);
        closed = true;
        ShowWindow(hwnd, SW_HIDE);
    }

protected:
    void Command(int) { Finish(); }
    void CloseClicked() { Finish(); }

    void Paint(HDC dc)
    {
        MessageIcon(dc, S(11), S(12), S(32), step == Unplug || step == PlugIn ? WarningIcon : InfoIcon);
        std::wstring title, text;
        switch (step) {
        case Asking:
            title = L"One moment";
            text = L"Asking the UPS whether it can do this without being unplugged.";
            break;
        case Unplug:
            title = L"Pull the UPS plug out of the wall now";
            text = L"Leave the USB cable in and the PC on.";
            break;
        case Running:
            title = L"Measuring, " + Clock((long long)time(NULL) - began);
            if (!data.answering)
                text = L"No answer from the UPS at the moment. The app reconnects by itself.";
            else
                text = (byItself ? L"The UPS runs on battery by itself and goes back to mains when the battery is low. "
                                 : L"Leave the UPS unplugged until this window tells you to plug it in again. ")
                       + About(data.minutesLeft) + L" to go.";
            break;
        case PlugIn:
            title = L"Plug the UPS into the wall again now";
            text = L"The battery is almost empty. It lasted " + Lasted(data) + L".";
            break;
        case Done:
            title = L"The battery lasts " + Lasted(data);
            text = Compared() + L" The app uses this time from now on.";
            break;
        case Stopped:
            title = L"Not measured";
            text = L"The UPS got mains power again before the battery was low. Measure again when the battery is full.";
            break;
        }
        Text(dc, R(56, 12, 278, 15), title, bold, Black, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        Text(dc, R(56, 30, 278, 44), text, font, Black, DT_LEFT | DT_WORDBREAK);
    }

private:
    enum Step { Asking, Unplug, Running, PlugIn, Done, Stopped };

    std::wstring Compared() const
    {
        std::wstring standard = Fmt(L"new %g Ah batteries", g_config.blockAh);
        if (data.ofNew >= 120)
            return L"That is more than " + standard + L" give, larger ones may be installed.";
        if (data.ofNew >= 90)
            return L"That is as good as " + standard + L".";
        std::wstring part = Fmt(L"That is about %.0f %% of ", data.ofNew) + standard + L".";
        return data.ofNew < 50 ? part + L" They are worn out." : part;
    }

    void GoTo(Step s)
    {
        step = s;
        if (s == Running)
            began = data.powerFailed && data.cutStart ? data.cutStart : (long long)time(NULL);
        if (s >= PlugIn)
            ups.Measuring(false);
        SetButtonText(button, s < Running ? L"Cancel" : s == Running ? L"Stop" : L"OK");
        if (s == Running)
            SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        else
            MessageBeep(s == Done ? MB_ICONINFORMATION : MB_ICONWARNING);
        ToFront();
        beeps = 1;
        Redraw();
    }

    UpsMonitor &ups;
    UpsData data;
    Step step;
    bool byItself;              // the UPS runs a test, it is not unplugged
    long long before;           // time of the measurement before this one
    long long began;
    int beeps;
    HWND button;
};

// ---------------------------------------------------------------------------------------------
// Main window

class MainWindow : public Window
{
public:
    MainWindow() : condition(NoAnswer), trayAdded(false), trayIcon(NULL), titleIcon(NULL), bigIcon(NULL), countdown(NULL), measure(NULL),
                   countdownOver(false), shutdownAfterTurnOff(false), quitting(false), lowTold(false), replugTold(false), measuredTold(false),
                   balloonRestarts(false), started(0), lastTick(0), lastLook(-1), lastTrayLook(-1) {}

    bool Open(bool toTray)
    {
        if (!Create(NULL, AppTitle, 424, 463, true, WS_EX_APPWINDOW))
            return false;
        SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)LoadIconW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDI_APP)));
        test = AddButton(IdTest, L"Battery test", MenuButton, 8, 410, 97, 23);
        beeper = AddButton(IdBeeper, L"Beeper off", PushButton, 111, 410, 97, 23);
        turnOff = AddButton(IdTurnOff, L"Turn off UPS...", PushButton, 215, 410, 97, 23);
        AddButton(IdSettings, L"Settings...", PushButton, 319, 410, 97, 23);
        started = GetTickCount64();
        PlaceOnScreen();
        UpdateLook();
        UpdateTray();
        SetTimer(hwnd, TimerSecond, 1000, NULL);
        if (!toTray)
            ShowUp();
        PostMessageW(hwnd, WM_FIRSTRUN, 0, 0);
        return true;
    }

protected:
    HICON TitleIcon(int) { return titleIcon; }
    void CloseClicked() { HideToTray(); }
    void MinimizeClicked() { HideToTray(); }

    void Paint(HDC dc)
    {
        // Status
        if (bigIcon)
            DrawIconEx(dc, S(12), S(8), bigIcon, S(48), S(48), 0, NULL, DI_NORMAL);
        Text(dc, R(72, 8, 344, 20), Headline(), large, Black, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        Text(dc, R(72, 30, 344, 30), Explanation(), font, Black, DT_LEFT | DT_WORDBREAK | DT_END_ELLIPSIS);

        // Gauges
        const UpsData &d = data;
        bool ok = d.answering;
        Tone tone = ToneOf(condition);
        GroupBox(dc, R(8, 64, 86, 102), L"Battery", font, Px());
        Gauge(dc, R(16, 80, 70, 78), ok ? d.charge : 0, ok ? Fmt(L"%.0f %%", d.charge) : NoValue, tone, font, dpi);
        GroupBox(dc, R(102, 64, 86, 102), L"Load", font, Px());
        Gauge(dc, R(110, 80, 70, 78), ok ? d.load : 0, ok ? Fmt(L"%.0f %%", d.load) : NoValue, tone, font, dpi);
        GroupBox(dc, R(196, 64, 220, 102), L"Estimated time on battery", font, Px());
        RECT panel = R(204, 80, 204, 78);
        Sunken(dc, panel, Px());
        InflateRect(&panel, -2 * Px(), -2 * Px());
        Fill(dc, panel.left, panel.top, panel.right - panel.left, panel.bottom - panel.top, Black);
        COLORREF c = Bright(tone);
        char digits[16] = "-:--";
        if (ok && !std::isnan(d.minutesLeft)) {
            int n = d.minutesLeft > 599 ? 599 : (int)d.minutesLeft;
            snprintf(digits, sizeof digits, "%d:%02d", n / 60, n % 60);
        }
        Digits(dc, S(211), S(87), digits, c, dpi);
        Text(dc, R(211, 137, 25, 16), L"h", font, c, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        Text(dc, R(259, 137, 59, 16), L"min", font, c, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        bool running = d.powerFailed || d.testing;
        if (ok)
            Text(dc, R(328, 85, 76, 30), running ? L"left at this load" : L"if the power fails now", font, c, DT_LEFT | DT_WORDBREAK);
        if (ok && d.powerFailed)
            Text(dc, R(328, 122, 76, 30), L"on battery for " + Clock((long long)time(NULL) - d.cutStart), font, c, DT_LEFT | DT_WORDBREAK);
        else if (ok && !std::isnan(d.upsMinutes))
            Text(dc, R(328, 122, 76, 30), L"UPS says " + Minutes(d.upsMinutes), font, c, DT_LEFT | DT_WORDBREAK);

        // Readings
        int y = 172;
        Group(dc, 8, y, L"Mains");
        bool cut = ok && d.powerFailed;
        Row(dc, 8, y, 0, L"Voltage", ok ? Value(d.inputVolts, L"%.1f V") : NoValue);
        Row(dc, 8, y, 1, L"Frequency", !ok || cut ? NoValue : Value(std::isnan(d.inputHertz) ? d.hertz : d.inputHertz, L"%.1f Hz"));
        Row(dc, 8, y, 2, L"Fault voltage", ok ? Value(d.faultVolts, L"%.1f V") : NoValue);
        Row(dc, 8, y, 3, L"Correction (AVR)", ok ? Correction(d) : NoValue);
        Row(dc, 8, y, 4, L"Accepted range", Fmt(L"%.0f\x2013%.0f V", d.rangeLow, d.rangeHigh));
        Row(dc, 8, y, 5, L"Last power cut", Cut(d.lastCutStart, d.lastCutSeconds));

        Group(dc, 216, y, L"Output");
        Row(dc, 216, y, 0, L"Voltage", ok ? Value(d.outputVolts, L"%.1f V") : NoValue);
        Row(dc, 216, y, 1, L"Frequency", ok ? Value(d.hertz, L"%.1f Hz") : NoValue);
        Row(dc, 216, y, 2, L"Load", ok ? Fmt(L"%.0f %%", d.load) : NoValue);
        Row(dc, 216, y, 3, L"Power, about", ok ? Fmt(L"%.0f W", d.load * g_config.ratedWatts / 100) : NoValue);
        Row(dc, 216, y, 4, L"Rated power", Fmt(L"%.0f VA, %.0f W", g_config.ratedVA, g_config.ratedWatts));
        Row(dc, 216, y, 5, L"Rated output", std::isnan(d.ratedVolts) ? NoValue
            : Fmt(L"%.0f V", d.ratedVolts) + (d.ratedAmps > 0 ? Fmt(L", %.0f A", d.ratedAmps) : L""));

        y = 290;
        Group(dc, 8, y, L"Battery");
        Row(dc, 8, y, 0, L"Voltage", ok ? Value(d.batteryVolts, L"%.1f V") : NoValue);
        Row(dc, 8, y, 1, L"Rated voltage", Value(d.ratedBattery, L"%.0f V"));
        Row(dc, 8, y, 2, L"Charge, estimated", ok ? Fmt(L"%.0f %%", d.charge) : NoValue);
        if (ok && !std::isnan(d.upsCharge))
            Row(dc, 8, y, 3, L"Charge, by UPS", Fmt(L"%.0f %%", d.upsCharge));
        else                                        // most of these UPSes do not tell their charge
            Row(dc, 8, y, 3, L"Compared to new", d.learned ? Value(d.ofNew, L"%.0f %%") : L"not measured");
        Row(dc, 8, y, 4, L"Full again in", !ok || cut || d.testing ? NoValue : d.charge >= 99.5 ? L"full" : Minutes(d.minutesToFull));
        Row(dc, 8, y, 5, L"Full run", d.learned ? Lasted(d) : L"not measured");

        Group(dc, 216, y, L"UPS");
        Row(dc, 216, y, 0, L"Model", d.model.empty() ? L"not reported" : d.model);
        Row(dc, 216, y, 1, L"Temperature", ok ? Value(d.temperature, L"%.1f \x00B0""C") : NoValue);
        Row(dc, 216, y, 2, L"Fault", ok ? (d.fault ? L"YES" : L"none") : NoValue);
        Row(dc, 216, y, 3, L"Battery test", ok ? (d.testing ? L"running" : L"not running") : NoValue);
        Row(dc, 216, y, 4, L"Beeper", !ok ? NoValue : d.beeperChanging ? L"changing..." : d.beeper ? L"on" : L"off");
        Row(dc, 216, y, 5, L"Turn-off timer", ok ? (d.turnOffSet ? L"RUNNING" : L"not set") : NoValue);

        // Status bar
        SunkenThin(dc, R(2, 441, 276, 20), Px());
        SunkenThin(dc, R(280, 441, 142, 20), Px());
        Text(dc, R(8, 441, 266, 20), d.connection.empty() ? L"Not connected" : d.connection, font, Black,
             DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        Text(dc, R(286, 441, 132, 20), d.lastAnswer ? L"Last answer " + When(d.lastAnswer, true) : L"No answer yet", font, Black,
             DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }

    void Command(int id)
    {
        if (id == IdTest) {
            bool can = data.answering;
            std::vector<MenuItem> items;
            MenuItem quick = { IdQuickTest, L"Quick test, 10 seconds", can && !data.testing && !data.powerFailed, false };
            MenuItem full = { IdMeasure, L"Measure the battery...", CanMeasure(data) && !measure, false };
            MenuItem line = { 0, L"", false, false };
            MenuItem stop = { IdStopTest, L"Stop", Measuring() || (can && data.testing), false };
            items.push_back(quick);
            items.push_back(full);
            items.push_back(line);
            items.push_back(stop);
            RECT r;
            GetWindowRect(test, &r);
            POINT p = { r.left, r.bottom };
            id = ShowMenu(hwnd, p, items);
            SetForegroundWindow(hwnd);
        }
        switch (id) {
        case IdQuickTest:
            ups.Command(QuickTest);
            break;
        case IdMeasure:
            Measure();
            break;
        case IdStopTest:
            if (Measuring())
                measure->Finish();
            else
                ups.Command(StopTest);
            break;
        case IdBeeper:
            ups.Command(ToggleBeeper);
            break;
        case IdTurnOff:
            if (data.turnOffSet) {
                ups.Command(CancelTurnOff);
            } else {
                TurnOffWindow w;
                if (w.Run(hwnd)) {
                    shutdownAfterTurnOff = w.windowsFirst;
                    ups.Command(TurnOff, w.minutes, w.comeBack);
                }
            }
            break;
        case IdSettings: {
            SettingsWindow w(ups);
            int result = w.Run(hwnd);
            NewData();
            if (result == IdMeasure)
                Measure();
            break;
        }
        }
    }

    bool Message(UINT m, WPARAM w, LPARAM l, LRESULT &result)
    {
        if (m == g_taskbarCreated && m) {           // Explorer was restarted: the icon is gone
            trayAdded = false;
            UpdateTray();
            return true;
        }
        if (m == g_showMessage && m) {              // the app was started a second time
            ShowUp();
            return true;
        }
        switch (m) {
        case WM_UPS:
            if (w == 0)
                NewData();
            else if (w == 1)
                CommandAnswer((UpsCommand)LOWORD(l), (CommandResult)HIWORD(l));
            else if (l)
                ShellExecuteW(hwnd, L"open", L"notepad.exe", (L"\"" + AnswersPath() + L"\"").c_str(), NULL, SW_SHOWNORMAL);
            return true;

        case WM_TRAY:
            switch (LOWORD(l)) {
            case NIN_SELECT:
            case NIN_KEYSELECT:
            case WM_LBUTTONDBLCLK:
                ShowUp();
                break;
            case WM_CONTEXTMENU: {
                POINT p = { GET_X_LPARAM(w), GET_Y_LPARAM(w) };
                TrayMenu(p);
                break;
            }
            case NIN_BALLOONUSERCLICK:
                if (balloonRestarts) {
                    balloonRestarts = false;
                    SettingsWindow::RestartPort(hwnd, ups);
                } else {
                    ShowUp();
                }
                break;
            }
            return true;

        case WM_FIRSTRUN:
            if (NutIsRunning())
                OfferToStopNut();
            if (!quitting)
                ups.Start(hwnd, WM_UPS);
            return true;

        case WM_TIMER:
            if (w == TimerSecond) {
                if (!trayAdded)
                    UpdateTray();
                if (IsWindowVisible(hwnd))
                    Redraw();
                if (measure && measure->closed) {
                    delete measure;
                    measure = NULL;
                    NewData();
                } else if (measure) {
                    measure->Tick();
                }
                Countdown();
            } else if (w == TimerForce) {
                KillTimer(hwnd, TimerForce);
                if (data.powerFailed) {             // a program held the shutdown up and the battery is running out
                    Log(L"Windows is still running, closing programs by force");
                    ShutDown(true);
                }
            }
            return true;

        case WM_DEVICECHANGE:
            if (w == DBT_DEVNODES_CHANGED)
                ups.Wake();
            result = TRUE;
            return true;

        case WM_POWERBROADCAST:
            if (w == PBT_APMRESUMEAUTOMATIC)
                ups.Wake();
            result = TRUE;
            return true;

        case WM_DPICHANGED:
            PostMessageW(hwnd, WM_UPS, 0, 0);
            return false;

        case WM_QUERYENDSESSION:
            result = TRUE;
            return true;

        case WM_ENDSESSION:
            if (w)
                Quit();
            return true;

        case WM_DESTROY:
            PostQuitMessage(0);
            return false;
        }
        return false;
    }

private:
    // --- texts -------------------------------------------------------------------------------

    std::wstring Headline() const
    {
        switch (condition) {
        case NoAnswer:   return data.lastAnswer == 0 && GetTickCount64() - started < 12000 ? L"Looking for the UPS..." : L"No answer from the UPS";
        case Mains:      return L"Mains power OK";
        case Testing:    return Measuring() ? L"Measuring the battery" : L"Battery test running";
        case OnBattery:  return L"Running on battery";
        case BatteryLow: return L"Battery almost empty";
        case Overload:   return L"Overload";
        case Fault:      return L"The UPS reports a fault";
        }
        return L"";
    }

    std::wstring Explanation() const
    {
        const UpsData &d = data;
        switch (condition) {
        case NoAnswer:
            if (d.needsReplug)
                return L"Reconnecting did not help. Use Settings, \"Restart USB port\".";
            if (!d.problem.empty())
                return d.problem;
            return d.lastAnswer ? L"Reconnecting by itself." : L"One moment, please.";
        case Mains: {
            if (d.turnOffSet)
                return L"The turn-off timer of the UPS is running. The power will be cut.";
            std::wstring s;
            if (d.avr && d.outputVolts > d.inputVolts * 1.03)
                s = L"The mains voltage is low, the UPS is raising it. ";
            else if (d.avr && d.outputVolts < d.inputVolts * 0.97)
                s = L"The mains voltage is high, the UPS is lowering it. ";
            if (d.charge >= 99.5)
                return s + L"The battery is charged.";
            return s + Fmt(L"The battery is charging, %.0f %%, full in about ", d.charge) + Minutes(d.minutesToFull) + L".";
        }
        case Testing:
            return d.powerFailed ? L"Leave the UPS unplugged until the app tells you to plug it in."
                                 : L"The UPS runs on battery to test it. Mains power is there.";
        case OnBattery:
            return L"The power failed at " + When(d.cutStart) + L". " + About(d.minutesLeft) + L" left.";
        case BatteryLow:
            return About(d.minutesLeft) + L" left. Save your work and shut down.";
        case Overload:
            return Fmt(L"The load is %.0f %%. Unplug something, or the UPS will switch off.", d.load);
        case Fault:
            return L"This is often a worn-out battery. Run a quick battery test.";
        }
        return L"";
    }

    std::wstring TrayText() const
    {
        const UpsData &d = data;
        std::wstring load = Fmt(L"Load %.0f %%", d.load);
        switch (condition) {
        case NoAnswer:
            return Headline() + L"\n" + (d.needsReplug ? L"Open Settings, \"Restart USB port\"" : L"Reconnecting by itself");
        case Mains:
            return L"Mains power OK, " + Value(d.inputVolts, L"%.0f V") + L"\n"
                + (d.charge >= 99.5 ? std::wstring(L"Battery charged") : Fmt(L"Battery charging, %.0f %%", d.charge)) + L"\n" + load;
        case Testing:
            return Headline() + L"\n" + About(d.minutesLeft) + Fmt(L" left, %.0f %%\n", d.charge) + load;
        case OnBattery:
            return L"ON BATTERY\n" + About(d.minutesLeft) + Fmt(L" left, %.0f %%\n", d.charge) + load;
        case BatteryLow:
            return L"BATTERY ALMOST EMPTY\n" + About(d.minutesLeft) + L" left\n" + load;
        case Overload:
            return L"OVERLOAD, " + load + (d.powerFailed ? L"\nOn battery. " + About(d.minutesLeft) + L" left" : std::wstring());
        case Fault:
            return L"The UPS reports a fault\n" + load;
        }
        return L"";
    }

    void Group(HDC dc, int x, int y, const wchar_t *title) { GroupBox(dc, R(x, y, 200, 114), title, font, Px()); }

    void Row(HDC dc, int x, int y, int row, const wchar_t *name, const std::wstring &value)
    {
        RECT r = R(x + 9, y + 16 + row * 15, 182, 15);
        Text(dc, r, name, font, Black, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        Text(dc, r, value, font, Black, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    }

    // --- new readings ------------------------------------------------------------------------

    void NewData()
    {
        if (quitting)
            return;
        UpsData before = data;
        data = ups.Data();
        if (measure && !measure->closed)
            measure->NewData(data);
        condition = Judge(data);
        if (Measuring() && (condition == OnBattery || condition == BatteryLow))
            condition = Testing;
        UpdateLook();
        UpdateTray();
        if (IsWindowVisible(hwnd))
            Redraw();

        if (data.answering && before.lastAnswer) {
            if (data.powerFailed && !before.powerFailed) {
                countdownOver = lowTold = false;
                if (!measure)
                    Tell(L"The power failed", L"Running on battery. " + About(data.minutesLeft) + L" left.", NIIF_WARNING);
            } else if (measure) {
                ;                           // its window says everything
            } else if (!data.powerFailed && before.powerFailed) {
                Tell(L"The power is back", L"It was off for " + Duration(data.lastCutSeconds) + L". The battery is charging.", NIIF_INFO);
            } else if (!data.testing && before.testing && !data.powerFailed) {
                Tell(L"Battery test finished", data.fault ? L"The UPS reports a fault. The battery may need to be replaced."
                     : L"The UPS reports no fault.", data.fault ? NIIF_WARNING : NIIF_INFO);
            }
        }
        if (condition == BatteryLow && !lowTold && before.powerFailed && !measure) {
            lowTold = true;
            Tell(L"UPS battery almost empty", About(data.minutesLeft) + L" left. Save your work.", NIIF_WARNING);
        }
        if (data.measuredAtStart && !measuredTold) {
            measuredTold = true;
            Tell(L"The battery ran empty last time", L"It lasted " + Lasted(data) + L". The app uses this time from now on.", NIIF_INFO);
        }
        if (data.needsReplug && !replugTold) {
            balloonRestarts = replugTold = true;
            Tell(L"No answer from the UPS", L"Click here to restart its USB port. Windows will ask for permission.", NIIF_WARNING, true);
        } else if (!data.needsReplug) {
            replugTold = balloonRestarts = false;
        }
        Countdown();
    }

    bool Measuring() const { return measure && measure->Busy(); }

    void Measure()
    {
        if (measure) {
            if (!measure->closed)
                measure->ToFront();
            return;
        }
        if (!CanMeasure(data))
            return;
        if (data.charge < 95) {
            ShowBox(hwnd, L"Measure the battery", L"The battery has to be full for this. It is charged in about "
                    + Minutes(data.minutesToFull) + L".", InfoIcon, L"OK");
            return;
        }
        if (ShowBox(hwnd, L"Measure the battery",
                L"This shows how long the battery really lasts. You do not have to know which batteries are installed.\n\n"
                L"1. Save and close your work. A worn battery can stop without a warning.\n"
                L"2. Click Start, then pull the UPS plug out of the wall. Leave the USB cable in.\n"
                L"3. Stay near the PC. The app tells you when to plug the UPS in again, after about "
                + Minutes(data.minutesLeft) + L" or less.\n\n"
                L"The battery then needs several hours to charge. Do not start when a power cut is expected.",
                InfoIcon, L"Start", L"Cancel", 2) != 1 || measure)
            return;
        measure = new MeasureWindow(ups);
        if (!measure->Open(hwnd)) {
            delete measure;
            measure = NULL;
        }
    }

    void UpdateLook()
    {
        bool can = data.answering;
        EnableWindow(test, can);
        EnableWindow(beeper, can && !data.beeperChanging);
        EnableWindow(turnOff, can);
        SetButtonText(beeper, data.beeper ? L"Beeper off" : L"Beeper on");
        SetButtonText(turnOff, data.turnOffSet ? L"Cancel turn-off" : L"Turn off UPS...");

        double level = data.answering ? data.charge : 0;
        int look = condition * 1000 + (int)level + dpi * 100000;
        if (look == lastLook)
            return;
        lastLook = look;
        DestroyIcon(titleIcon);
        DestroyIcon(bigIcon);
        titleIcon = BatteryIcon(S(16), ToneOf(condition), level, MarkOf(condition));
        bigIcon = BatteryIcon(S(48), ToneOf(condition), level, MarkOf(condition));
        SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)titleIcon);
    }

    void CommandAnswer(UpsCommand command, CommandResult result)
    {
        bool shutdown = command == TurnOff && shutdownAfterTurnOff;
        if (command == TurnOff)
            shutdownAfterTurnOff = false;
        if (shutdown && (result == CommandDone || result == CommandNotConfirmed)) {
            Log(L"Shutting Windows down before the UPS turns off");
            if (!ShutDown(false))
                Log(L"Windows refused to shut down, error %lu", GetLastError());
            return;
        }
        if (command == FullTest) {
            if (measure)
                measure->TestAnswer(result);
            NewData();
            return;
        }
        if (result == CommandDone)
            return;
        ShowUp();
        if (command == TurnOff && result == CommandNotConfirmed) {
            if (ShowBox(hwnd, AppTitle, L"The UPS got the command, but it does not show that its timer is running. It may still turn off.",
                        WarningIcon, L"Cancel it", L"OK", 2) == 1)
                ups.Command(CancelTurnOff);
            return;
        }
        const wchar_t *text = L"The UPS does not know this command.";
        if (result == CommandNotSent)
            text = L"The command did not reach the UPS. Try again when it answers.";
        else if (command == QuickTest)
            text = L"The UPS did not start the test. This model may not be able to do it over USB.";
        else if (command == StopTest)
            text = L"The UPS still reports a running test.";
        else if (command == ToggleBeeper)
            text = L"The UPS did not switch its beeper. This model may not be able to do it over USB.";
        else if (result == CommandNotConfirmed)
            text = L"The command was sent, but the UPS does not show any effect.";
        ShowBox(hwnd, AppTitle, text, InfoIcon, L"OK");
    }

    // --- notification area -------------------------------------------------------------------

    void UpdateTray()
    {
        int size = GetSystemMetricsForDpi(SM_CXSMICON, GetDpiForSystem());
        std::wstring text = TrayText();
        int look = condition * 1000 + (data.answering ? (int)data.charge : 0) + size * 100000;
        if (trayAdded && look == lastTrayLook && text == lastTrayText)
            return;
        HICON icon = BatteryIcon(size, ToneOf(condition), data.answering ? data.charge : 0, MarkOf(condition));
        NOTIFYICONDATAW n = TrayData();
        n.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
        n.uCallbackMessage = WM_TRAY;
        n.hIcon = icon;
        lstrcpynW(n.szTip, text.c_str(), 128);
        if (!trayAdded) {
            trayAdded = Shell_NotifyIconW(NIM_ADD, &n) != FALSE;
            if (trayAdded) {
                n.uVersion = NOTIFYICON_VERSION_4;
                Shell_NotifyIconW(NIM_SETVERSION, &n);
            }
        } else if (!Shell_NotifyIconW(NIM_MODIFY, &n)) {
            trayAdded = false;                      // tried again a second later
        }
        lastTrayLook = look;
        lastTrayText = text;
        DestroyIcon(trayIcon);
        trayIcon = icon;
    }

    NOTIFYICONDATAW TrayData() const
    {
        NOTIFYICONDATAW n;
        ZeroMemory(&n, sizeof(n));
        n.cbSize = sizeof(n);
        n.hWnd = hwnd;
        n.uID = 1;
        return n;
    }

    void Tell(const wchar_t *title, const std::wstring &text, DWORD flags, bool always = false)
    {
        if (!g_config.messages && !always)
            return;
        NOTIFYICONDATAW n = TrayData();
        n.uFlags = NIF_INFO | NIF_SHOWTIP;
        n.dwInfoFlags = flags;
        lstrcpynW(n.szInfoTitle, title, 64);
        lstrcpynW(n.szInfo, text.c_str(), 256);
        Shell_NotifyIconW(NIM_MODIFY, &n);
    }

    void TrayMenu(POINT p)
    {
        std::vector<MenuItem> items;
        MenuItem open = { IdOpen, L"Open", true, true }, close = { IdClose, L"Close", true, false };
        items.push_back(open);
        items.push_back(close);
        int id = ShowMenu(hwnd, p, items);
        if (id == IdOpen)
            ShowUp();
        else if (id == IdClose)
            Quit();
    }

    // --- window ------------------------------------------------------------------------------

    void PlaceOnScreen()
    {
        RECT r;
        GetWindowRect(hwnd, &r);
        int w = r.right - r.left, h = r.bottom - r.top;
        POINT p = { g_config.x, g_config.y };
        MONITORINFO mi;
        mi.cbSize = sizeof(mi);
        if (g_config.x != INT_MIN) {
            POINT middle = { p.x + w / 2, p.y + 10 };
            if (!MonitorFromPoint(middle, MONITOR_DEFAULTTONULL))
                p.x = INT_MIN;                      // that monitor is gone
        }
        if (p.x == INT_MIN) {
            // first time: above the notification area
            POINT zero = { 0, 0 };
            GetMonitorInfoW(MonitorFromPoint(zero, MONITOR_DEFAULTTOPRIMARY), &mi);
            p.x = mi.rcWork.right - w - S(12);
            p.y = mi.rcWork.bottom - h - S(12);
            if (p.y < mi.rcWork.top)
                p.y = mi.rcWork.top;                // small screen: the title bar has to stay reachable
        }
        SetWindowPos(hwnd, NULL, p.x, p.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }

    void ShowUp()
    {
        if (!IsWindowVisible(hwnd)) {
            ShowWindow(hwnd, SW_SHOW);
            Redraw();
        }
        if (IsIconic(hwnd))
            ShowWindow(hwnd, SW_RESTORE);
        SetForegroundWindow(GetLastActivePopup(hwnd));
    }

    void RememberPlace()
    {
        RECT r;
        if (!IsIconic(hwnd) && GetWindowRect(hwnd, &r)) {
            g_config.x = r.left;
            g_config.y = r.top;
        }
    }

    void HideToTray()
    {
        RememberPlace();
        ShowWindow(hwnd, SW_HIDE);
        if (!g_config.trayHintShown) {
            g_config.trayHintShown = true;
            Tell(L"Still running here", L"Click the battery icon to open the window. Right-click it and choose Close to end the app.", NIIF_INFO, true);
        }
        SaveConfig();
    }

    void Quit()
    {
        if (quitting)
            return;
        quitting = true;
        if (IsWindowVisible(hwnd))
            RememberPlace();
        ShowWindow(hwnd, SW_HIDE);
        NOTIFYICONDATAW n = TrayData();
        Shell_NotifyIconW(NIM_DELETE, &n);
        SaveConfig();
        if (!ups.Stop()) {
            Log(L"VestaMon closed while a USB call was hanging");
            TerminateProcess(GetCurrentProcess(), 0);
        }
        delete countdown;
        countdown = NULL;
        delete measure;
        measure = NULL;
        DestroyWindow(hwnd);
    }

    void OfferToStopNut()
    {
        int answer = ShowBox(IsWindowVisible(hwnd) ? hwnd : NULL, AppTitle,
            L"The NUT service is still running and holds the USB connection of the UPS. Only one program can use it at a time, "
            L"and this app does not need NUT.\n\n"
            L"Switch NUT off? It stays installed. Windows will ask for permission.\n\n"
            L"If NUT was set up to shut this PC down when the battery is low, choose that in Settings here instead.",
            QuestionIcon, L"Switch off", L"Not now", 1);
        if (answer == 1 && StopNut(hwnd) == ElevatedFailed)
            ShowBox(IsWindowVisible(hwnd) ? hwnd : NULL, AppTitle,
                    L"NUT could not be stopped. Stop the service \"Network UPS Tools\" in Windows Services.", WarningIcon, L"OK");
    }

    // --- battery almost empty ----------------------------------------------------------------

    void Countdown()
    {
        bool low = data.answering && data.powerFailed && (data.batteryLow || data.minutesLeft < g_config.lowMinutes)
            && time(NULL) - data.cutStart >= 20 && !Measuring();
        if (!countdown) {
            if (low && !countdownOver && g_config.lowAction != ActionNone) {
                countdown = new CountdownWindow();
                if (!countdown->Open(g_config.lowAction)) {
                    delete countdown;
                    countdown = NULL;
                    countdownOver = true;
                }
                lastTick = GetTickCount64();
            }
            return;
        }
        if (GetTickCount64() - lastTick >= 1000) {
            lastTick += 1000;
            countdown->Tick();
        }
        bool cancel = countdown->state == CountdownWindow::Cancelled || (data.answering && !data.powerFailed);
        bool now = countdown->state == CountdownWindow::Now || countdown->seconds <= 0;
        if (!cancel && !now)
            return;
        delete countdown;
        countdown = NULL;
        countdownOver = true;                       // once per power cut
        if (cancel) {
            Log(L"Automatic shutdown cancelled");
            return;
        }
        SaveConfig();
        if (g_config.lowAction == ActionHibernate) {
            Log(L"Battery almost empty: hibernating Windows");
            if (Hibernate())
                return;
            Log(L"Hibernation failed, error %lu", GetLastError());
        }
        Log(L"Battery almost empty: shutting Windows down");
        if (!ShutDown(false))
            Log(L"Windows refused to shut down, error %lu", GetLastError());
        SetTimer(hwnd, TimerForce, 60000, NULL);
    }

    UpsMonitor ups;
    UpsData data;
    Condition condition;
    bool trayAdded;
    HICON trayIcon, titleIcon, bigIcon;
    HWND test, beeper, turnOff;
    CountdownWindow *countdown;
    MeasureWindow *measure;
    bool countdownOver, shutdownAfterTurnOff, quitting, lowTold, replugTold, measuredTold, balloonRestarts;
    ULONGLONG started, lastTick;
    int lastLook, lastTrayLook;
    std::wstring lastTrayText;
};

// ---------------------------------------------------------------------------------------------

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, LPWSTR commandLine, int)
{
    g_showMessage = RegisterWindowMessageW(L"VestaMon.Show");
    HANDLE single = CreateMutexW(NULL, FALSE, L"VestaMon.Running");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        // It runs already: bring its window up instead of starting twice
        AllowSetForegroundWindow(ASFW_ANY);
        for (HWND other = NULL; (other = FindWindowExW(NULL, other, WindowClass, AppTitle)) != NULL; )
            PostMessageW(other, g_showMessage, 0, 0);
        return 0;
    }
    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");

    LoadConfig();
    Log(L"VestaMon " APP_VERSION L" started");
    Setup(instance);

    int code = 0;
    {
        MainWindow window;
        if (!window.Open(wcsstr(commandLine, L"/tray") != NULL))
            return 1;
        MSG msg;
        while (GetMessageW(&msg, NULL, 0, 0) > 0) {
            if (!TranslateDialogKeys(&msg)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
        code = (int)msg.wParam;
    }
    Log(L"VestaMon closed");
    CloseHandle(single);
    return code;
}
