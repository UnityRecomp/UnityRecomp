#pragma once

// Windows input -> Android input codes (UnityRecomp, phase 4): what a host
// window delivers to Android code as KeyEvent / MotionEvent values.
//   AKEYCODE_*            (android/keycodes.h)
//   AKEY_EVENT_ACTION_*   DOWN 0, UP 1
//   AMOTION_EVENT_ACTION_* DOWN 0, UP 1, MOVE 2, CANCEL 3, SCROLL 8
// The mouse is a single touch pointer (left button), as Android sees a
// touch screen.
#include <cstdint>

namespace recomp::android_input
{
    inline int32_t KeyCode(uint32_t vk)
    {
        if (vk >= 'A' && vk <= 'Z')
            return 29 + int32_t(vk - 'A');  // AKEYCODE_A..Z
        if (vk >= '0' && vk <= '9')
            return 7 + int32_t(vk - '0');   // AKEYCODE_0..9
        if (vk >= 0x60 && vk <= 0x69)
            return 144 + int32_t(vk - 0x60);  // numpad 0..9
        if (vk >= 0x70 && vk <= 0x7B)
            return 131 + int32_t(vk - 0x70);  // F1..F12
        switch (vk)
        {
        case 0x08: return 67;   // BACK -> AKEYCODE_DEL
        case 0x09: return 61;   // TAB
        case 0x0D: return 66;   // ENTER
        case 0x10: return 59;   // SHIFT -> SHIFT_LEFT
        case 0x11: return 113;  // CONTROL -> CTRL_LEFT
        case 0x12: return 57;   // MENU -> ALT_LEFT
        case 0x1B: return 4;    // ESCAPE -> AKEYCODE_BACK (Android's back button)
        case 0x20: return 62;   // SPACE
        case 0x25: return 21;   // LEFT -> DPAD_LEFT
        case 0x26: return 19;   // UP
        case 0x27: return 22;   // RIGHT
        case 0x28: return 20;   // DOWN
        case 0x2E: return 112;  // DELETE -> FORWARD_DEL
        case 0xBA: return 74;   // ; SEMICOLON
        case 0xBC: return 55;   // , COMMA
        case 0xBD: return 69;   // - MINUS
        case 0xBE: return 56;   // . PERIOD
        default: return 0;      // AKEYCODE_UNKNOWN
        }
    }

    // window message -> AMOTION_EVENT_ACTION_* (or -1: not a touch event)
    inline int32_t MotionAction(uint32_t msg, bool buttonDown)
    {
        switch (msg)
        {
        case 0x0201: return 0;                     // WM_LBUTTONDOWN
        case 0x0202: return 1;                     // WM_LBUTTONUP
        case 0x0200: return buttonDown ? 2 : -1;   // WM_MOUSEMOVE (only while touching)
        case 0x020A: return 8;                     // WM_MOUSEWHEEL -> SCROLL
        default: return -1;
        }
    }
}
