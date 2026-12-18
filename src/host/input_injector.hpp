// C:\Users\tuan\Desktop\AeroDes\src\host\input_injector.hpp
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "common/protocol.hpp"

#include <mutex>
#include <set>
#include <string>

namespace aerodes {

class InputInjector {
public:
    void setMonitorRect(RECT rect);

    void onMouseMove(const MouseMoveMsg& msg);
    void onMouseButton(const MouseButtonMsg& msg);
    void onMouseWheel(const MouseWheelMsg& msg);
    void onKeyEvent(const KeyEventMsg& msg);

    bool setClipboardUtf8(const std::string& utf8);
    std::string getClipboardUtf8();

    // Release any held keys or mouse buttons on client disconnect.
    void releaseAll();

private:
    void toVirtualDesktopAbs(uint16_t normX, uint16_t normY, LONG& outAbsX, LONG& outAbsY) const;

    mutable std::mutex mtx_;
    RECT monitorRect_{0, 0, 1920, 1080};
    std::set<uint8_t> pressedButtons_;
    std::set<uint32_t> pressedKeys_; // (extended ? 0x10000 : 0) | scanCode
    std::set<uint32_t> pressedVks_;  // (extended ? 0x10000 : 0) | vkCode
};

} // namespace aerodes
