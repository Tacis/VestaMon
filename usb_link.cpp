#include "usb_link.h"
#include "util.h"
#include <winioctl.h>
#include <setupapi.h>
#include <vector>
#include <cwctype>
extern "C" {
#include <hidsdi.h>
}
#ifdef _MSC_VER
#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "hid.lib")
#endif

static const wchar_t UsbId[] = L"vid_0665&pid_5161";
static const unsigned short VendorId = 0x0665, ProductId = 0x5161;

static std::wstring Lower(const wchar_t *s)
{
    std::wstring r(s);
    for (size_t i = 0; i < r.size(); i++)
        r[i] = (wchar_t)towlower(r[i]);
    return r;
}

bool FindUsbDevice(std::wstring &service)
{
    service.clear();
    HDEVINFO set = SetupDiGetClassDevsW(NULL, L"USB", NULL, DIGCF_PRESENT | DIGCF_ALLCLASSES);
    if (set == INVALID_HANDLE_VALUE)
        return false;
    bool found = false;
    SP_DEVINFO_DATA dev;
    dev.cbSize = sizeof(dev);
    for (DWORD i = 0; !found && SetupDiEnumDeviceInfo(set, i, &dev); i++) {
        wchar_t buf[512] = L"";         // a list of strings, each ends with 0; the first one is enough
        if (!SetupDiGetDeviceRegistryPropertyW(set, &dev, SPDRP_HARDWAREID, NULL, (BYTE *)buf, sizeof(buf) - 4, NULL))
            continue;
        if (Lower(buf).find(UsbId) == std::wstring::npos)
            continue;
        found = true;
        buf[0] = 0;
        if (SetupDiGetDeviceRegistryPropertyW(set, &dev, SPDRP_SERVICE, NULL, (BYTE *)buf, sizeof(buf) - 4, NULL))
            service = buf;
    }
    SetupDiDestroyDeviceInfoList(set);
    return found;
}

// ---------------------------------------------------------------------------------------------
// Windows HID driver

class HidLink : public UsbLink
{
public:
    HidLink(HANDLE handle, DWORD inLength, DWORD outLength)
        : device(handle), waiting(false), in(inLength), out(outLength)
    {
        ready = CreateEventW(NULL, TRUE, FALSE, NULL);
        HidD_SetNumInputBuffers(device, 64);
    }

    ~HidLink()
    {
        if (waiting) {
            DWORD n;
            CancelIo(device);
            GetOverlappedResult(device, &io, &n, TRUE);
        }
        CloseHandle(device);
        CloseHandle(ready);
    }

    const wchar_t *Name() const { return L"Windows HID driver"; }

    bool Send(const BYTE packet[8])
    {
        ZeroMemory(&out[0], out.size());        // byte 0 is the report number, always 0 here
        memcpy(&out[1], packet, 8);
        return HidD_SetOutputReport(device, &out[0], (ULONG)out.size()) != FALSE;
    }

    int Receive(BYTE packet[8], DWORD timeoutMs)
    {
        // A read that timed out stays open for the next call, so no packet can get lost in between.
        if (!waiting) {
            ZeroMemory(&io, sizeof(io));
            io.hEvent = ready;
            ResetEvent(ready);
            if (!ReadFile(device, &in[0], (DWORD)in.size(), NULL, &io) && GetLastError() != ERROR_IO_PENDING)
                return -1;
            waiting = true;
        }
        if (WaitForSingleObject(ready, timeoutMs) != WAIT_OBJECT_0)
            return 0;
        waiting = false;
        DWORD n = 0;
        if (!GetOverlappedResult(device, &io, &n, FALSE))
            return -1;
        if (n < 2)
            return -1;
        n = n - 1 > 8 ? 8 : n - 1;
        memcpy(packet, &in[1], n);
        return (int)n;
    }

    void Flush()
    {
        HidD_FlushQueue(device);
        if (waiting && WaitForSingleObject(ready, 0) == WAIT_OBJECT_0)
            waiting = false;                    // the open read caught an old packet: drop it
    }

private:
    HANDLE device, ready;
    OVERLAPPED io;
    bool waiting;
    std::vector<BYTE> in, out;
};

UsbLink *OpenHidLink(std::wstring &why)
{
    GUID hid;
    HidD_GetHidGuid(&hid);
    HDEVINFO set = SetupDiGetClassDevsW(&hid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) {
        why = L"no HID devices";
        return NULL;
    }
    std::wstring path;
    SP_DEVICE_INTERFACE_DATA item;
    item.cbSize = sizeof(item);
    for (DWORD i = 0; path.empty() && SetupDiEnumDeviceInterfaces(set, NULL, &hid, i, &item); i++) {
        DWORD size = 0;
        SetupDiGetDeviceInterfaceDetailW(set, &item, NULL, 0, &size, NULL);
        if (size < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W))
            continue;
        std::vector<BYTE> buf(size + sizeof(wchar_t));
        SP_DEVICE_INTERFACE_DETAIL_DATA_W *detail = (SP_DEVICE_INTERFACE_DETAIL_DATA_W *)&buf[0];
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (SetupDiGetDeviceInterfaceDetailW(set, &item, detail, size, NULL, NULL)
                && Lower(detail->DevicePath).find(UsbId) != std::wstring::npos)
            path = detail->DevicePath;
    }
    SetupDiDestroyDeviceInfoList(set);
    if (path.empty()) {
        why = L"the UPS is not among the HID devices";
        return NULL;
    }

    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        why = Fmt(L"cannot open the HID device, error %lu", GetLastError());
        return NULL;
    }
    DWORD inLength = 9, outLength = 9;          // 1 byte report number + 8 bytes
    PHIDP_PREPARSED_DATA parsed;
    if (HidD_GetPreparsedData(h, &parsed)) {
        HIDP_CAPS caps;
        if (HidP_GetCaps(parsed, &caps) == HIDP_STATUS_SUCCESS) {
            if (caps.InputReportByteLength > 9)
                inLength = caps.InputReportByteLength;
            if (caps.OutputReportByteLength > 9)
                outLength = caps.OutputReportByteLength;
        }
        HidD_FreePreparsedData(parsed);
    }
    return new HidLink(h, inLength, outLength);
}

// ---------------------------------------------------------------------------------------------
// libusb-win32. Its DLL is loaded only when it is installed, so the app does not depend on it.
// The structures below follow lusb0_usb.h, which packs them to the byte.

#pragma pack(push, 1)
struct usb_device_descriptor
{
    BYTE bLength, bDescriptorType;
    WORD bcdUSB;
    BYTE bDeviceClass, bDeviceSubClass, bDeviceProtocol, bMaxPacketSize0;
    WORD idVendor, idProduct, bcdDevice;
    BYTE iManufacturer, iProduct, iSerialNumber, bNumConfigurations;
};
struct usb_config_descriptor
{
    BYTE bLength, bDescriptorType;
    WORD wTotalLength;
    BYTE bNumInterfaces, bConfigurationValue;
    // more follows, not needed here
};
struct usb_device
{
    usb_device *next, *prev;
    char filename[512];
    struct usb_bus *bus;
    usb_device_descriptor descriptor;
    usb_config_descriptor *config;
    void *dev;
    BYTE devnum, num_children;
    usb_device **children;
};
struct usb_bus
{
    usb_bus *next, *prev;
    char dirname[512];
    usb_device *devices;
    unsigned long location;
    usb_device *root_dev;
};
#pragma pack(pop)

struct LibusbApi
{
    HMODULE dll;
    void     (__cdecl *init)(void);
    int      (__cdecl *find_busses)(void);
    int      (__cdecl *find_devices)(void);
    usb_bus *(__cdecl *get_busses)(void);
    void    *(__cdecl *open)(usb_device *);
    int      (__cdecl *close)(void *);
    int      (__cdecl *set_configuration)(void *, int);
    int      (__cdecl *claim_interface)(void *, int);
    int      (__cdecl *release_interface)(void *, int);
    int      (__cdecl *control_msg)(void *, int, int, int, int, char *, int, int);
    int      (__cdecl *interrupt_read)(void *, int, char *, int, int);
    char    *(__cdecl *strerror)(void);
};

template <class F> static bool Get(HMODULE dll, const char *name, F &function)
{
    function = (F)(void *)GetProcAddress(dll, name);
    return function != NULL;
}

static LibusbApi *Libusb()
{
    static LibusbApi api;
    static bool ok = false;
    if (ok)
        return &api;
    if (!api.dll)
        api.dll = LoadLibraryExW(L"libusb0.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!api.dll)
        return NULL;
    ok = Get(api.dll, "usb_init", api.init) && Get(api.dll, "usb_find_busses", api.find_busses)
        && Get(api.dll, "usb_find_devices", api.find_devices) && Get(api.dll, "usb_get_busses", api.get_busses)
        && Get(api.dll, "usb_open", api.open) && Get(api.dll, "usb_close", api.close)
        && Get(api.dll, "usb_set_configuration", api.set_configuration)
        && Get(api.dll, "usb_claim_interface", api.claim_interface)
        && Get(api.dll, "usb_release_interface", api.release_interface)
        && Get(api.dll, "usb_control_msg", api.control_msg)
        && Get(api.dll, "usb_interrupt_read", api.interrupt_read)
        && Get(api.dll, "usb_strerror", api.strerror);
    if (!ok)
        return NULL;
    api.init();
    return &api;
}

static usb_device *FindLibusbDevice(LibusbApi *usb)
{
    usb->find_busses();
    usb->find_devices();
    for (usb_bus *bus = usb->get_busses(); bus; bus = bus->next)
        for (usb_device *dev = bus->devices; dev; dev = dev->next)
            if (dev->descriptor.idVendor == VendorId && dev->descriptor.idProduct == ProductId)
                return dev;
    return NULL;
}

class LibusbLink : public UsbLink
{
public:
    LibusbLink(LibusbApi *api, void *handle) : usb(api), device(handle) {}

    ~LibusbLink()
    {
        usb->release_interface(device, 0);
        usb->close(device);
    }

    const wchar_t *Name() const { return L"libusb driver"; }

    bool Send(const BYTE packet[8])
    {
        char data[8];
        memcpy(data, packet, 8);
        // HID request "set output report 0" to interface 0
        return usb->control_msg(device, 0x21, 0x09, 0x0200, 0, data, 8, 2000) > 0;
    }

    int Receive(BYTE packet[8], DWORD timeoutMs)
    {
        const int timedOut = -116;
        char data[8] = {};
        int n = usb->interrupt_read(device, 0x81, data, 8, (int)timeoutMs);
        if (n == timedOut)
            return 0;
        if (n < 0)
            return -1;
        memcpy(packet, data, 8);
        return n > 8 ? 8 : n;
    }

    void Flush()
    {
        BYTE junk[8];
        for (int i = 0; i < 16 && Receive(junk, 15) > 0; i++) {
        }
    }

private:
    LibusbApi *usb;
    void *device;
};

UsbLink *OpenLibusbLink(std::wstring &why, bool &inUse)
{
    inUse = false;
    LibusbApi *usb = Libusb();
    if (!usb) {
        why = L"libusb0.dll is not installed";
        return NULL;
    }
    usb_device *dev = FindLibusbDevice(usb);
    if (!dev) {
        why = L"the libusb driver does not see the UPS";
        return NULL;
    }
    int configuration = dev->config ? dev->config->bConfigurationValue : 1;
    void *h = usb->open(dev);
    if (!h) {
        why = L"libusb cannot open the UPS: " + Widen(usb->strerror());
        return NULL;
    }
    usb->set_configuration(h, configuration);
    if (usb->claim_interface(h, 0) < 0) {
        why = L"libusb cannot claim the UPS: " + Widen(usb->strerror());
        inUse = true;
        usb->close(h);
        return NULL;
    }
    return new LibusbLink(usb, h);
}

// The library cannot list a UPS whose chip is dead, because it asks the chip for its number first. The
// driver still knows the device, so this part talks to the driver itself. The numbers are those of
// driver_api.h in libusb-win32: a request is 24 bytes, first the timeout in ms, then the parameters.

static bool AskDriver(HANDLE device, DWORD function, DWORD parameter, void *reply, DWORD size)
{
    DWORD request[6] = { 5000, parameter, 0, 0, 0, 0 }, got = 0;
    OVERLAPPED io;
    ZeroMemory(&io, sizeof(io));
    io.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    BOOL ok = DeviceIoControl(device, CTL_CODE(FILE_DEVICE_UNKNOWN, function, METHOD_BUFFERED, FILE_ANY_ACCESS),
                              request, sizeof(request), reply, size, NULL, &io);
    if (!ok && GetLastError() == ERROR_IO_PENDING) {
        if (WaitForSingleObject(io.hEvent, 8000) != WAIT_OBJECT_0)
            CancelIo(device);
        ok = GetOverlappedResult(device, &io, &got, TRUE);
    }
    CloseHandle(io.hEvent);
    return ok != FALSE;
}

bool ReplugThroughLibusb()
{
    const DWORD getProperty = 0x900, hardwareId = 1, resetDevice = 0x810, resetDeviceEx = 0x817;
    const DWORD resetAndCycle = 3;      // reset the port, then have the hub drop the device and find it again
    bool done = false;
    for (int i = 1; i < 256 && !done; i++) {
        HANDLE device = CreateFileW(Fmt(L"\\\\.\\libusb0-%04d", i).c_str(), 0, 0, NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
        if (device == INVALID_HANDLE_VALUE)
            continue;
        wchar_t id[256] = L"";
        if (AskDriver(device, getProperty, hardwareId, id, sizeof(id) - sizeof(wchar_t)) && Lower(id).find(UsbId) != std::wstring::npos)
            done = AskDriver(device, resetDeviceEx, resetAndCycle, NULL, 0) || AskDriver(device, resetDevice, 0, NULL, 0);
        CloseHandle(device);
    }
    return done;
}
