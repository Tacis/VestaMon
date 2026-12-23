// classic.h - the look of Windows 2000, drawn by hand so that it is the same on Windows 11.
#pragma once
#include <windows.h>
#include <string>
#include <vector>

namespace classic
{

// The "Windows Standard" colours
const COLORREF Face       = RGB(212, 208, 200);
const COLORREF White      = RGB(255, 255, 255);
const COLORREF Shadow     = RGB(128, 128, 128);
const COLORREF DarkShadow = RGB(64, 64, 64);
const COLORREF Black      = RGB(0, 0, 0);
const COLORREF Navy       = RGB(10, 36, 106);

enum Tone { Green, Yellow, Red, Grey };         // mains, battery, trouble, no connection

struct MenuItem
{
    int id;                                     // 0 = separator line
    const wchar_t *text;
    bool enabled, bold;
};

enum ButtonKind { PushButton, MenuButton, CheckBox, RadioButton };
enum BoxIcon { InfoIcon, WarningIcon, QuestionIcon };

extern const wchar_t WindowClass[];

void Setup(HINSTANCE instance);

// Drawing
void Fill(HDC dc, int x, int y, int w, int h, COLORREF color);
void Raised(HDC dc, RECT r, int px);            // 3D edges: a button, ...
void Sunken(HDC dc, RECT r, int px);            // ... a text field
void SunkenThin(HDC dc, RECT r, int px);        // ... a part of the status bar
void GroupBox(HDC dc, RECT r, const wchar_t *title, HFONT font, int px);
void Text(HDC dc, RECT r, const std::wstring &text, HFONT font, COLORREF color, UINT format);
void Gauge(HDC dc, RECT r, double percent, const std::wstring &text, Tone tone, HFONT font, int dpi);
void Digits(HDC dc, int x, int y, const char *text, COLORREF color, int dpi);   // "0:34", digital clock style
void MessageIcon(HDC dc, int x, int y, int size, BoxIcon icon);
COLORREF Bright(Tone tone);

// The battery in the notification area, in the title bar and in the window
enum BatteryMark { NoMark, CrossMark, AlertMark, BoltMark };      // BoltMark: the icon of the app itself
void  PaintBattery(DWORD *pixels, int size, Tone tone, double percent, BatteryMark mark);
HICON BatteryIcon(int size, Tone tone, double percent, BatteryMark mark);

// A window with the Windows 2000 frame. Sizes and positions are given for 96 dpi.
class Window
{
public:
    Window();
    virtual ~Window();
    HWND Handle() const { return hwnd; }
    int  RunModal(HWND owner);                  // returns the value given to EndModal
    void Show(HWND nextTo, bool activate = true);   // centred on another window, or on the screen

protected:
    bool Create(HWND owner, const wchar_t *title, int width, int height, bool minimizeButton, DWORD exStyle);
    void EndModal(int result);
    void Resize(int width, int height);
    void Redraw() { InvalidateRect(hwnd, NULL, FALSE); }
    int  S(int v) const { return MulDiv(v, dpi, 96); }
    int  Px() const { return (dpi + 24) / 96 < 1 ? 1 : (dpi + 24) / 96; }  // thickness of an edge line
    RECT R(int x, int y, int w, int h) const;
    HWND AddButton(int id, const wchar_t *text, ButtonKind kind, int x, int y, int w, int h);
    HWND AddEdit(int id, const std::wstring &text, int x, int y, int w);
    void SetDefault(int id) { defaultId = id; }

    virtual void Paint(HDC) {}
    virtual void Command(int) {}
    virtual void CloseClicked() { EndModal(IDCANCEL); }
    virtual void MinimizeClicked() {}
    virtual HICON TitleIcon(int) { return NULL; }           // the window keeps the ownership
    virtual bool Message(UINT, WPARAM, LPARAM, LRESULT &) { return false; }

    HWND  hwnd;
    int   dpi;
    HFONT font, bold, large;

private:
    struct Child { HWND hwnd; int x, y, w, h; bool edit; };
    friend LRESULT CALLBACK WindowProc(HWND, UINT, WPARAM, LPARAM);
    friend LRESULT CALLBACK ButtonProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT OnMessage(UINT m, WPARAM w, LPARAM l);
    void SetDpi(int newDpi);
    SIZE OuterSize(int forDpi) const;
    RECT CaptionButton(int index) const;        // 0 = close, 1 = minimize
    int  ButtonAt(POINT p) const;
    void PaintFrame(HDC dc, int w, int h);
    int  Border() const { return Px() * 2 + 1; }
    int  Caption() const { return S(18); }

    std::vector<Child> children;
    int  width, height;                         // of the content, at 96 dpi
    bool hasMinimize, active;
    int  hot, pressed;                          // caption button under the mouse / held down
    int  defaultId;
    bool modalDone;
    int  modalResult;
};

void SetButtonText(HWND button, const wchar_t *text);
bool Checked(HWND button);
void SetChecked(HWND button, bool on);

int  ShowMenu(HWND owner, POINT at, const std::vector<MenuItem> &items);    // returns the id or 0
int  ShowBox(HWND owner, const wchar_t *title, const std::wstring &text, BoxIcon icon,
                const wchar_t *button1, const wchar_t *button2 = NULL, int defaultButton = 1);  // 1, 2 or 0
bool TranslateDialogKeys(MSG *msg);             // Tab, Enter, Esc in the windows of this file

}
