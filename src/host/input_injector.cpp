// C:\Users\tuan\Desktop\AeroDes\src\host\input_injector.cpp
#include "host/input_injector.hpp"

#include <algorithm>
#include <cstring>

namespace aerodes {

void InputInjector::setMonitorRect(RECT rect) {
    std::lock_guard<std::mutex> lk(mtx_);
    monitorRect_ = rect;
}

void InputInjector::toVirtualDesktopAbs(uint16_t normX, uint16_t normY, LONG& outAbsX, LONG& outAbsY) const {
    const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (vw <= 1) vw = GetSystemMetrics(SM_CXSCREEN);
    if (vh <= 1) vh = GetSystemMetrics(SM_CYSCREEN);
    if (vw <= 1) vw = 1920;
    if (vh <= 1) vh = 1080;

    const double monW = static_cast<double>(std::max<LONG>(1, monitorRect_.right - monitorRect_.left));
    const double monH = static_cast<double>(std::max<LONG>(1, monitorRect_.bottom - monitorRect_.top));

    const double px = static_cast<double>(monitorRect_.left) + (static_cast<double>(normX) / 65535.0) * (monW - 1.0);
    const double py = static_cast<double>(monitorRect_.top) + (static_cast<double>(normY) / 65535.0) * (monH - 1.0);

    const double ax = ((px - vx) * 65535.0) / static_cast<double>(vw - 1);
    const double ay = ((py - vy) * 65535.0) / static_cast<double>(vh - 1);

    outAbsX = static_cast<LONG>(std::clamp(ax, 0.0, 65535.0));
    outAbsY = static_cast<LONG>(std::clamp(ay, 0.0, 65535.0));
}

void InputInjector::onMouseMove(const MouseMoveMsg& msg) {
    LONG ax = 0, ay = 0;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        toVirtualDesktopAbs(msg.normX, msg.normY, ax, ay);
    }

    INPUT inp{};
    inp.type = INPUT_MOUSE;
    inp.mi.dx = ax;
    inp.mi.dy = ay;
    inp.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    SendInput(1, &inp, sizeof(inp));
}

void InputInjector::onMouseButton(const MouseButtonMsg& msg) {
    LONG ax = 0, ay = 0;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        toVirtualDesktopAbs(msg.normX, msg.normY, ax, ay);
        if (msg.isDown) {
            pressedButtons_.insert(msg.button);
        } else {
            pressedButtons_.erase(msg.button);
        }
    }

    DWORD flag = 0;
    DWORD mouseData = 0;
    switch (msg.button) {
        case kMouseBtnLeft:
            flag = msg.isDown ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP;
            break;
        case kMouseBtnRight:
            flag = msg.isDown ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP;
            break;
        case kMouseBtnMiddle:
            flag = msg.isDown ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP;
            break;
        case kMouseBtnX1:
            flag = msg.isDown ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP;
            mouseData = XBUTTON1;
            break;
        case kMouseBtnX2:
            flag = msg.isDown ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP;
            mouseData = XBUTTON2;
            break;
        default:
            return;
    }

    INPUT inp{};
    inp.type = INPUT_MOUSE;
    inp.mi.dx = ax;
    inp.mi.dy = ay;
    inp.mi.mouseData = mouseData;
    inp.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK | flag;
    SendInput(1, &inp, sizeof(inp));
}

void InputInjector::onMouseWheel(const MouseWheelMsg& msg) {
    LONG ax = 0, ay = 0;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        toVirtualDesktopAbs(msg.normX, msg.normY, ax, ay);
    }

    INPUT inp{};
    inp.type = INPUT_MOUSE;
    inp.mi.dx = ax;
    inp.mi.dy = ay;
    inp.mi.mouseData = static_cast<DWORD>(static_cast<LONG>(msg.delta));
    inp.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK |
                     (msg.isHorizontal ? MOUSEEVENTF_HWHEEL : MOUSEEVENTF_WHEEL);
    SendInput(1, &inp, sizeof(inp));
}

void InputInjector::onKeyEvent(const KeyEventMsg& msg) {
    const bool isUp = (msg.flags & kKeyFlagUp) != 0;
    bool isExt = (msg.flags & kKeyFlagExtended) != 0;

    INPUT inp{};
    inp.type = INPUT_KEYBOARD;

    // Windows shell hotkeys (Win, Win+Tab, Win+D, Win+R, PrintScreen, Apps)
    // require VK injection (not pure SCANCODE with wVk=0) to trigger reliably.
    const bool preferVk =
        msg.vkCode == VK_LWIN ||
        msg.vkCode == VK_RWIN ||
        msg.vkCode == VK_APPS ||
        msg.vkCode == VK_SNAPSHOT ||
        msg.vkCode == VK_PAUSE;

    if (preferVk || (msg.scanCode == 0 && msg.vkCode != 0)) {
        if (msg.vkCode == VK_LWIN || msg.vkCode == VK_RWIN || msg.vkCode == VK_APPS) {
            isExt = true;
        }
        inp.ki.wVk = msg.vkCode;
        inp.ki.wScan = msg.scanCode != 0
            ? msg.scanCode
            : static_cast<WORD>(MapVirtualKeyW(msg.vkCode, MAPVK_VK_TO_VSC) & 0xFF);
        inp.ki.dwFlags = isUp ? KEYEVENTF_KEYUP : 0;
        if (isExt) inp.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;

        const uint32_t trackId = (isExt ? 0x10000u : 0u) | msg.vkCode;
        std::lock_guard<std::mutex> lk(mtx_);
        if (isUp) {
            pressedVks_.erase(trackId);
        } else {
            pressedVks_.insert(trackId);
        }
    } else if (msg.scanCode != 0) {
        inp.ki.wScan = msg.scanCode;
        inp.ki.dwFlags = KEYEVENTF_SCANCODE;
        if (isExt) inp.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
        if (isUp) inp.ki.dwFlags |= KEYEVENTF_KEYUP;

        const uint32_t trackId = (isExt ? 0x10000u : 0u) | msg.scanCode;
        std::lock_guard<std::mutex> lk(mtx_);
        if (isUp) {
            pressedKeys_.erase(trackId);
        } else {
            pressedKeys_.insert(trackId);
        }
    } else {
        return;
    }

    SendInput(1, &inp, sizeof(inp));
}

bool InputInjector::setClipboardUtf8(const std::string& utf8) {
    if (utf8.empty()) {
        return false;
    }
    int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (wlen <= 0) {
        return false;
    }

    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, static_cast<size_t>(wlen + 1) * sizeof(wchar_t));
    if (!hMem) {
        return false;
    }
    wchar_t* dst = static_cast<wchar_t*>(GlobalLock(hMem));
    if (!dst) {
        GlobalFree(hMem);
        return false;
    }
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), dst, wlen);
    dst[wlen] = L'\0';
    GlobalUnlock(hMem);

    if (!OpenClipboard(nullptr)) {
        GlobalFree(hMem);
        return false;
    }
    EmptyClipboard();
    if (!SetClipboardData(CF_UNICODETEXT, hMem)) {
        GlobalFree(hMem);
        CloseClipboard();
        return false;
    }
    CloseClipboard();
    return true;
}

std::string InputInjector::getClipboardUtf8() {
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT) || !OpenClipboard(nullptr)) {
        return {};
    }
    std::string out;
    HANDLE hData = GetClipboardData(CF_UNICODETEXT);
    if (hData) {
        const wchar_t* wstr = static_cast<const wchar_t*>(GlobalLock(hData));
        if (wstr) {
            int len = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, nullptr, 0, nullptr, nullptr);
            if (len > 1) {
                out.resize(static_cast<size_t>(len - 1));
                WideCharToMultiByte(CP_UTF8, 0, wstr, -1, out.data(), len, nullptr, nullptr);
            }
            GlobalUnlock(hData);
        }
    }
    CloseClipboard();
    return out;
}

void InputInjector::releaseAll() {
    std::set<uint8_t> btns;
    std::set<uint32_t> keys;
    std::set<uint32_t> vks;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        btns.swap(pressedButtons_);
        keys.swap(pressedKeys_);
        vks.swap(pressedVks_);
    }

    for (uint8_t b : btns) {
        INPUT inp{};
        inp.type = INPUT_MOUSE;
        switch (b) {
            case kMouseBtnLeft:   inp.mi.dwFlags = MOUSEEVENTF_LEFTUP; break;
            case kMouseBtnRight:  inp.mi.dwFlags = MOUSEEVENTF_RIGHTUP; break;
            case kMouseBtnMiddle: inp.mi.dwFlags = MOUSEEVENTF_MIDDLEUP; break;
            case kMouseBtnX1:     inp.mi.dwFlags = MOUSEEVENTF_XUP; inp.mi.mouseData = XBUTTON1; break;
            case kMouseBtnX2:     inp.mi.dwFlags = MOUSEEVENTF_XUP; inp.mi.mouseData = XBUTTON2; break;
            default: continue;
        }
        SendInput(1, &inp, sizeof(inp));
    }

    for (uint32_t k : keys) {
        INPUT inp{};
        inp.type = INPUT_KEYBOARD;
        inp.ki.wScan = static_cast<WORD>(k & 0xFFFFu);
        inp.ki.dwFlags = KEYEVENTF_SCANCODE | KEYEVENTF_KEYUP;
        if (k & 0x10000u) {
            inp.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
        }
        SendInput(1, &inp, sizeof(inp));
    }

    for (uint32_t v : vks) {
        INPUT inp{};
        inp.type = INPUT_KEYBOARD;
        inp.ki.wVk = static_cast<WORD>(v & 0xFFFFu);
        inp.ki.dwFlags = KEYEVENTF_KEYUP;
        if (v & 0x10000u) {
            inp.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
        }
        SendInput(1, &inp, sizeof(inp));
    }
}

} // namespace aerodes
