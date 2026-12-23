// usb_link.h - the USB cable to the UPS, through either of the two drivers it can have on Windows.
#pragma once
#include <windows.h>
#include <string>

// The UPS shows up as USB device 0665:5161 (a Cypress USB-to-serial chip that poses as a HID device).
// Commands and replies travel as text in packets of 8 bytes.
class UsbLink
{
public:
    virtual ~UsbLink() {}
    virtual const wchar_t *Name() const = 0;
    virtual bool Send(const BYTE packet[8]) = 0;
    virtual int  Receive(BYTE packet[8], DWORD timeoutMs) = 0;  // number of bytes, 0 = timeout, -1 = error
    virtual void Flush() = 0;                                   // drops replies that nobody asked for
};

// Windows' own HID driver. Returns NULL and a reason when it cannot be opened.
UsbLink *OpenHidLink(std::wstring &why);

// The libusb-win32 driver (libusb0) that NUT for Windows installs.
// inUse is set when another program has the UPS.
UsbLink *OpenLibusbLink(std::wstring &why, bool &inUse);

// Does in software what unplugging and plugging the cable does. Needs no administrator rights, but the
// libusb-win32 driver has to be there. Works even when the USB chip of the UPS does not react at all.
bool ReplugThroughLibusb();

// Finds the UPS in the device list. Returns false when it is not connected.
// service gets the name of its driver: HidUsb, libusb0, WinUSB, ... or empty when it has none.
bool FindUsbDevice(std::wstring &service);
