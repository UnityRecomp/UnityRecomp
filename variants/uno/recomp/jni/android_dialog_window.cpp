#include "jvm_host.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <algorithm>
#include <memory>
#include <string>
#include <vector>

namespace dur::jni::android
{
    namespace
    {
        struct DialogWindow
        {
            HWND hwnd = nullptr;
            jobject target = nullptr;
            JNIEnv* dispatchEnv = nullptr;
            jmethodID input = nullptr;
            int width, height;
            std::vector<jint> pixels;
        };

        void Event(DialogWindow& window, int type, int a = 0, int b = 0)
        {
            if (JNIEnv* e = window.dispatchEnv; e && window.target && !e->ExceptionCheck())
                e->CallVoidMethod(window.target, window.input, type, a, b);
        }

        LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM w, LPARAM l)
        {
            if (message == WM_NCCREATE)
            {
                const auto* create = reinterpret_cast<const CREATESTRUCTW*>(l);
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
            }
            auto* window = reinterpret_cast<DialogWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
            if (!window)
                return DefWindowProcW(hwnd, message, w, l);
            switch (message)
            {
            case WM_PRINTCLIENT:
            case WM_PAINT:
            {
                PAINTSTRUCT paint;
                const bool printing = message == WM_PRINTCLIENT;
                HDC dc = printing ? reinterpret_cast<HDC>(w) : BeginPaint(hwnd, &paint);
                if (!window->pixels.empty())
                {
                    BITMAPINFO bitmap{};
                    bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                    bitmap.bmiHeader.biWidth = window->width;
                    bitmap.bmiHeader.biHeight = -window->height;
                    bitmap.bmiHeader.biPlanes = 1;
                    bitmap.bmiHeader.biBitCount = 32;
                    bitmap.bmiHeader.biCompression = BI_RGB;
                    SetDIBitsToDevice(dc, 0, 0, window->width, window->height, 0, 0, 0, window->height,
                                      window->pixels.data(), &bitmap, DIB_RGB_COLORS);
                }
                if (!printing) EndPaint(hwnd, &paint);
                return 0;
            }
            case WM_ERASEBKGND: return 1;
            case WM_LBUTTONDOWN:
                SetCapture(hwnd);
                Event(*window, 0, GET_X_LPARAM(l), GET_Y_LPARAM(l));
                return 0;
            case WM_MOUSEMOVE:
                if ((w & MK_LBUTTON) != 0)
                    Event(*window, 2, GET_X_LPARAM(l), GET_Y_LPARAM(l));
                return 0;
            case WM_LBUTTONUP:
                Event(*window, 1, GET_X_LPARAM(l), GET_Y_LPARAM(l));
                if (GetCapture() == hwnd) ReleaseCapture();
                return 0;
            case WM_CHAR:
                if (w >= 32) Event(*window, 3, static_cast<int>(w));
                return 0;
            case WM_KEYDOWN: case WM_KEYUP:
                Event(*window, message == WM_KEYDOWN ? 4 : 5, static_cast<int>(w));
                return 0;
            case WM_SETFOCUS: case WM_KILLFOCUS:
                Event(*window, 6, message == WM_SETFOCUS);
                return 0;
            case WM_CLOSE:
                Event(*window, 7);
                return 0;
            default:
                return DefWindowProcW(hwnd, message, w, l);
            }
        }

        HWND UnityOwner()
        {
            HWND result = nullptr;
            EnumWindows([](HWND candidate, LPARAM argument) -> BOOL
            {
                DWORD pid = 0;
                GetWindowThreadProcessId(candidate, &pid);
                wchar_t name[32];
                if (pid != GetCurrentProcessId() || !GetClassNameW(candidate, name, 32) ||
                    wcscmp(name, L"UnityWndClass") != 0)
                    return TRUE;
                *reinterpret_cast<HWND*>(argument) = candidate;
                return FALSE;
            }, reinterpret_cast<LPARAM>(&result));
            return result;
        }

        jlong JNICALL Create(JNIEnv* e, jobject self, jint width, jint height, jstring title)
        {
            if (width < 1 || height < 1 || width > 8192 || height > 8192)
                return 0;
            static constexpr wchar_t name[] = L"UnityRecompAndroidDialog";
            static const ATOM type = []()
            {
                WNDCLASSW cls{};
                cls.lpfnWndProc = WindowProc;
                cls.hInstance = GetModuleHandleW(nullptr);
                cls.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)); // IDC_ARROW
                cls.lpszClassName = name;
                return RegisterClassW(&cls);
            }();
            if (!type)
                return 0;
            auto data = std::make_unique<DialogWindow>();
            data->dispatchEnv = e;
            data->width = width;
            data->height = height;
            data->input = e->GetMethodID(e->GetObjectClass(self), "queueInput", "(III)V");
            if (!data->input)
                return 0;
            const auto* chars = title ? e->GetStringChars(title, nullptr) : nullptr;
            std::wstring caption = chars ? std::wstring(reinterpret_cast<const wchar_t*>(chars), e->GetStringLength(title))
                                        : L"Android";
            if (chars) e->ReleaseStringChars(title, chars);
            if (e->ExceptionCheck())
                return 0;
            constexpr DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
            constexpr DWORD exStyle = WS_EX_DLGMODALFRAME;
            RECT bounds{0, 0, width, height};
            AdjustWindowRectEx(&bounds, style, FALSE, exStyle);
            int outerWidth = bounds.right - bounds.left, outerHeight = bounds.bottom - bounds.top;
            HWND owner = UnityOwner();
            RECT parent{};
            MONITORINFO monitor{};
            monitor.cbSize = sizeof(monitor);
            if (!GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTOPRIMARY), &monitor))
                SystemParametersInfoW(SPI_GETWORKAREA, 0, &monitor.rcWork, 0);
            if (!owner || !GetWindowRect(owner, &parent))
                parent = monitor.rcWork;
            const RECT& work = monitor.rcWork;
            LONG x = std::clamp((parent.left + parent.right - outerWidth) / 2,
                                work.left, std::max<LONG>(work.left, work.right - outerWidth));
            LONG y = std::clamp((parent.top + parent.bottom - outerHeight) / 2,
                                work.top, std::max<LONG>(work.top, work.bottom - outerHeight));
            data->hwnd = CreateWindowExW(exStyle, name, caption.c_str(), style, x, y,
                                        outerWidth, outerHeight, owner, nullptr, GetModuleHandleW(nullptr), data.get());
            if (!data->hwnd)
                return 0;
            data->target = e->NewGlobalRef(self);
            if (!data->target)
            {
                DestroyWindow(data->hwnd);
                return 0;
            }
            return reinterpret_cast<jlong>(data.release());
        }

        void JNICALL Present(JNIEnv* e, jobject, jlong handle, jintArray pixels)
        {
            auto& window = *reinterpret_cast<DialogWindow*>(handle);
            auto size = jsize(window.width * window.height);
            if (!pixels || e->GetArrayLength(pixels) != size)
                return;
            window.pixels.resize(size);
            e->GetIntArrayRegion(pixels, 0, size, window.pixels.data());
            if (e->ExceptionCheck())
                return;
            if (!IsWindowVisible(window.hwnd))
            {
                ShowWindow(window.hwnd, SW_SHOWNORMAL);
                SetForegroundWindow(window.hwnd);
            }
            InvalidateRect(window.hwnd, nullptr, FALSE);
        }

        void JNICALL Pump(JNIEnv* e, jobject, jlong)
        {
            MSG message{};
            for (int i = 0; i < 64 && !e->ExceptionCheck() && PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE); ++i)
            {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
        }

        void JNICALL Destroy(JNIEnv* e, jobject, jlong handle)
        {
            std::unique_ptr<DialogWindow> window(reinterpret_cast<DialogWindow*>(handle));
            DestroyWindow(window->hwnd);
            e->DeleteGlobalRef(window->target);
        }

        jboolean JNICALL OpenExternalUri(JNIEnv* e, jclass, jstring url)
        {
            const auto* chars = e->GetStringChars(url, nullptr);
            if (!chars) return JNI_FALSE;
            std::wstring value(reinterpret_cast<const wchar_t*>(chars), e->GetStringLength(url));
            e->ReleaseStringChars(url, chars);
            auto result = ShellExecuteW(nullptr, L"open", value.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            return reinterpret_cast<INT_PTR>(result) > 32 ? JNI_TRUE : JNI_FALSE;
        }

        void JNICALL SetTaskLabel(JNIEnv* e, jclass, jstring label)
        {
            HWND owner = UnityOwner();
            if (!owner || !label)
                return;
            const auto* chars = e->GetStringChars(label, nullptr);
            if (!chars)
                return;
            std::wstring caption(reinterpret_cast<const wchar_t*>(chars), e->GetStringLength(label));
            e->ReleaseStringChars(label, chars);
            SetWindowTextW(owner, caption.c_str());
        }

        jfloat JNICALL RefreshRate(JNIEnv*, jclass)
        {
            HWND owner = UnityOwner();
            HMONITOR monitor = MonitorFromWindow(owner, MONITOR_DEFAULTTOPRIMARY);
            MONITORINFOEXW info{};
            info.cbSize = sizeof(info);
            DEVMODEW mode{};
            mode.dmSize = sizeof(mode);
            if (GetMonitorInfoW(monitor, &info) &&
                EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode) &&
                mode.dmDisplayFrequency > 1)
                return static_cast<jfloat>(mode.dmDisplayFrequency);
            return 60.0f; // Conventional scheduler interval when the desktop reports no frequency.
        }

        jfloat JNICALL AnimationScale(JNIEnv* e, jclass)
        {
            BOOL enabled = FALSE;
            if (!SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0))
            {
                auto error = e->FindClass("java/lang/IllegalStateException");
                if (error) e->ThrowNew(error, "GetClientAreaAnimation failed");
            }
            return enabled ? 1.0f : 0.0f;
        }
    }

    HWND DialogWindowHandle(jlong handle)
    {
        return handle ? reinterpret_cast<DialogWindow*>(handle)->hwnd : nullptr;
    }

    int RegisterDialogWindow(JNIEnv* e)
    {
        auto cls = e->FindClass("android/view/DurSoftwareDialog");
        if (!cls)
        {
            e->ExceptionClear();
            return 0;
        }
        #define ENTRY(name, desc, func) {const_cast<char*>(name), const_cast<char*>(desc), reinterpret_cast<void*>(func)}
        const JNINativeMethod methods[] = {
            ENTRY("createWindow", "(IILjava/lang/String;)J", Create),
            ENTRY("presentWindow", "(J[I)V", Present),
            ENTRY("pumpWindow", "(J)V", Pump),
            ENTRY("destroyWindow", "(J)V", Destroy),
            ENTRY("systemAnimationScale", "()F", AnimationScale),
            ENTRY("systemRefreshRate", "()F", RefreshRate),
            ENTRY("setTaskLabel", "(Ljava/lang/String;)V", SetTaskLabel),
            ENTRY("openExternalUri", "(Ljava/lang/String;)Z", OpenExternalUri),
        };
        #undef ENTRY
        constexpr int count = sizeof(methods) / sizeof(methods[0]);
        int result = e->RegisterNatives(cls, methods, count);
        e->DeleteLocalRef(cls);
        return result == JNI_OK ? count : 0;
    }
}
