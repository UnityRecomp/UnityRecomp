#include "pc_input.h"

#include "il2cpp-api.h"
#include "il2cpp-class-internals.h"
#include "recomp_log.h"
#include "vm/InternalCalls.h"
#include "vm/String.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <Xinput.h>
#include <roapi.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Data.Json.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

extern "C" Il2CppObject* dur_orig_il2cpp_runtime_invoke(const MethodInfo*, void*, void**, Il2CppException**);

namespace recomp::pc
{
    namespace
    {
        enum Action { Jump, Slide, Left, Right, LeanLeft, LeanRight, Pause, Fullscreen, ActionCount };
        using Keys = std::array<std::vector<int>, ActionCount>;
        struct Settings
        {
            std::filesystem::path root;
            bool enabled = false, fullScreen = false, xinput = true;
            bool nativeEscape = false;
            int width = 1920, height = 1080, fps = 60;
            float sensitivity = 0.85f, volume = 1.0f;
            Keys keys{{{ 'W', VK_UP, VK_SPACE }, { 'S', VK_DOWN }, { VK_LEFT }, { VK_RIGHT },
                       { 'A' }, { 'D' }, { VK_ESCAPE }, { VK_F11 }}};
            std::string updateClass, pauseMethod, startedField, overField, pausedField;
        };

        int VirtualKey(std::wstring_view name)
        {
            if (name.size() == 1 && name.front() >= L'0' && name.front() <= L'Z' &&
                (name.front() <= L'9' || name.front() >= L'A'))
                return name.front();
            static const std::pair<std::wstring_view, int> names[] = {
                {L"UP", VK_UP}, {L"DOWN", VK_DOWN}, {L"LEFT", VK_LEFT}, {L"RIGHT", VK_RIGHT},
                {L"SPACE", VK_SPACE}, {L"ESC", VK_ESCAPE}, {L"ENTER", VK_RETURN},
                {L"SHIFT", VK_SHIFT}, {L"CTRL", VK_CONTROL}, {L"TAB", VK_TAB},
            };
            for (const auto& pair : names)
                if (name == pair.first)
                    return pair.second;
            if (name.size() >= 2 && name.size() <= 3 && name.front() == L'F' &&
                std::all_of(name.begin() + 1, name.end(), [](wchar_t digit) { return digit >= L'0' && digit <= L'9'; }))
            {
                int n = std::stoi(std::wstring(name.substr(1)));
                if (n >= 1 && n <= 24)
                    return VK_F1 + n - 1;
            }
            return 0;
        }

        Settings LoadSettings()
        {
            wchar_t path[32768];
            DWORD size = GetModuleFileNameW(nullptr, path, DWORD(std::size(path)));
            Settings cfg;
            if (!size || size == std::size(path))
                return cfg;
            cfg.root = std::filesystem::path(std::wstring(path, size)).parent_path();
            std::ifstream file(cfg.root / L"PCSettings.json", std::ios::binary);
            if (!file)
                return cfg;
            cfg.enabled = true;
            try
            {
                const std::string utf8((std::istreambuf_iterator<char>(file)), {});
                using winrt::Windows::Data::Json::JsonObject;
                // The JSON reader is a WinRT component. Unity may already have
                // initialized the main thread as STA.
                const HRESULT init = RoInitialize(RO_INIT_MULTITHREADED);
                struct Apartment
                {
                    HRESULT status;
                    ~Apartment() { if (SUCCEEDED(status)) RoUninitialize(); }
                } apartment{init};
                auto json = JsonObject::Parse(winrt::to_hstring(utf8));
                auto number = [&](const wchar_t* key, double fallback, double min, double max) {
                    double value = json.GetNamedNumber(key, fallback);
                    return std::isfinite(value) ? std::clamp(value, min, max) : fallback;
                };
                auto resolution = json.GetNamedObject(L"resolution", JsonObject());
                cfg.width = int(std::clamp(resolution.GetNamedNumber(L"width", cfg.width), 640.0, 7680.0));
                cfg.height = int(std::clamp(resolution.GetNamedNumber(L"height", cfg.height), 360.0, 4320.0));
                cfg.fullScreen = json.GetNamedBoolean(L"fullscreen", cfg.fullScreen);
                cfg.xinput = json.GetNamedBoolean(L"xinput", cfg.xinput);
                int fps = int(number(L"fpsLimit", cfg.fps, 0, 120));
                if (fps == 0 || fps == 60 || fps == 120)
                    cfg.fps = fps;
                cfg.sensitivity = float(number(L"lateralSensitivity", cfg.sensitivity, 0, 2));
                cfg.volume = float(number(L"volume", cfg.volume, 0, 1));
                auto game = json.GetNamedObject(L"game", JsonObject());
                cfg.nativeEscape = game.GetNamedBoolean(L"nativeEscape", false);
                cfg.updateClass = winrt::to_string(game.GetNamedString(L"updateClass", L""));
                cfg.pauseMethod = winrt::to_string(game.GetNamedString(L"pauseMethod", L""));
                cfg.startedField = winrt::to_string(game.GetNamedString(L"startedField", L""));
                cfg.overField = winrt::to_string(game.GetNamedString(L"overField", L""));
                cfg.pausedField = winrt::to_string(game.GetNamedString(L"pausedField", L""));
                auto keys = json.GetNamedObject(L"keys", JsonObject());
                const wchar_t* names[] = {L"jump", L"slide", L"turnLeft", L"turnRight",
                    L"leanLeft", L"leanRight", L"pause", L"fullscreen"};
                for (size_t i = 0; i < cfg.keys.size(); ++i)
                {
                    if (!keys.HasKey(names[i]))
                        continue;
                    std::vector<int> bindings;
                    for (const auto& item : keys.GetNamedArray(names[i]))
                    {
                        const auto name = item.GetString();
                        int key = VirtualKey({name.c_str(), name.size()});
                        if (key)
                            bindings.push_back(key);
                    }
                    if (!bindings.empty())
                        cfg.keys[i] = std::move(bindings);
                }
            }
            catch (const winrt::hresult_error& error)
            {
                Log("PC input: could not read PCSettings.json (0x%08x)", unsigned(error.code().value));
            }
            return cfg;
        }

        const Settings& Config()
        {
            static const Settings settings = LoadSettings();
            return settings;
        }

        template<class T>
        T Resolve(const char* name)
        {
            return reinterpret_cast<T>(il2cpp::vm::InternalCalls::Resolve(name));
        }

        HWND UnityWindow()
        {
            HWND result = nullptr;
            EnumWindows([](HWND hwnd, LPARAM found) -> BOOL {
                DWORD pid;
                GetWindowThreadProcessId(hwnd, &pid);
                wchar_t name[32];
                if (pid == GetCurrentProcessId() && GetClassNameW(hwnd, name, int(std::size(name))) &&
                    std::wcscmp(name, L"UnityWndClass") == 0)
                {
                    *reinterpret_cast<HWND*>(found) = hwnd;
                    return FALSE;
                }
                return TRUE;
            }, reinterpret_cast<LPARAM>(&result));
            return result;
        }

        using GetPadState = DWORD (WINAPI*)(DWORD, XINPUT_STATE*);
        GetPadState LoadXInput()
        {
            HMODULE module = LoadLibraryExW(L"xinput1_4.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            return module ? reinterpret_cast<GetPadState>(GetProcAddress(module, "XInputGetState")) : nullptr;
        }

        HWND window;
        RECT windowedRect{};
        LONG_PTR windowedStyle = WS_OVERLAPPEDWINDOW;
        bool borderless, applied;
        bool pausePressed;
        float tilt;
        Swipe currentSwipe{};
        int swipeStep = 3;
        int lastFrame = -1;
        std::array<bool, ActionCount> previous{};
        std::deque<Action> queued;

        bool TraceInput()
        {
            static const bool tracing = GetEnvironmentVariableW(L"DUR_PC_TRACE", nullptr, 0) != 0;
            return tracing;
        }

        void TraceFrame(int frame)
        {
            if (!TraceInput())
                return;
            using Clock = std::chrono::steady_clock;
            auto now = Clock::now();
            static auto time = now;
            static int first = frame;
            const double elapsed = std::chrono::duration<double>(now - time).count();
            if (elapsed >= 5.0)
            {
                Log("PC input: %.1f measured FPS", (frame - first) / elapsed);
                time = now;
                first = frame;
            }
        }

        struct RefreshRate { uint32_t numerator, denominator; };
        bool SetUnityResolution(bool fullscreen)
        {
            using SetResolution = void (*)(int, int, int, const RefreshRate*);
            static auto set = Resolve<SetResolution>(
                "UnityEngine.Screen::SetResolution_Injected(System.Int32,System.Int32,UnityEngine.FullScreenMode,UnityEngine.RefreshRate&)");
            if (!set)
                return false;
            const auto& cfg = Config();
            const RefreshRate preferred{0, 1};
            set(cfg.width, cfg.height, fullscreen ? 1 : 3, &preferred);
            borderless = fullscreen;
            return true;
        }

        void ToggleFullscreen()
        {
            if (!window)
                return;
            if (SetUnityResolution(!borderless))
            {
                Log("PC input: Unity fullscreen %s", borderless ? "on" : "off");
                return;
            }
            if (borderless)
            {
                SetWindowLongPtrW(window, GWL_STYLE, windowedStyle);
                SetWindowPos(window, nullptr, windowedRect.left, windowedRect.top,
                    windowedRect.right - windowedRect.left, windowedRect.bottom - windowedRect.top,
                    SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOACTIVATE);
            }
            else
            {
                MONITORINFO info{sizeof(info)};
                if (!GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &info) || !GetWindowRect(window, &windowedRect))
                    return;
                windowedStyle = GetWindowLongPtrW(window, GWL_STYLE);
                SetWindowLongPtrW(window, GWL_STYLE, (windowedStyle & ~WS_OVERLAPPEDWINDOW) | WS_POPUP);
                const auto& rect = info.rcMonitor;
                SetWindowPos(window, nullptr, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
                    SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOACTIVATE);
            }
            borderless = !borderless;
            Log("PC input: fullscreen %s", borderless ? "on" : "off");
        }

        void ApplySettings(const Settings& cfg)
        {
            if (applied || !window)
                return;
            applied = true;
            const bool nativeResolution = SetUnityResolution(cfg.fullScreen);
            if (!nativeResolution)
            {
                RECT rect{0, 0, cfg.width, cfg.height};
                AdjustWindowRectEx(&rect, DWORD(GetWindowLongPtrW(window, GWL_STYLE)), FALSE,
                    DWORD(GetWindowLongPtrW(window, GWL_EXSTYLE)));
                SetWindowPos(window, nullptr, 0, 0, rect.right - rect.left, rect.bottom - rect.top,
                    SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
                if (cfg.fullScreen) ToggleFullscreen();
            }
            auto frameRate = Resolve<void (*)(int)>("UnityEngine.Application::set_targetFrameRate(System.Int32)");
            auto sync = Resolve<void (*)(int)>("UnityEngine.QualitySettings::set_vSyncCount(System.Int32)");
            auto volume = Resolve<void (*)(float)>("UnityEngine.AudioListener::set_volume(System.Single)");
            if (sync) sync(0);
            if (frameRate) frameRate(cfg.fps ? cfg.fps : -1);
            if (volume) volume(cfg.volume);
            Log("PC input: keyboard/XInput enabled, %dx%d, Unity resolution=%s, FPS API=%s, vsync API=%s, volume API=%s",
                cfg.width, cfg.height, nativeResolution ? "available" : "missing",
                frameRate ? "available" : "missing", sync ? "available" : "missing",
                volume ? "available" : "missing");
        }

        struct Vector3 { float x, y, z; };
        void Acceleration(Vector3* result)
        {
            *result = {Tilt(), 0.0f, -1.0f};
        }

        bool StateFlag(const MethodInfo* method, void* object, const std::string& name, bool whenUnavailable)
        {
            if (name.empty())
                return whenUnavailable;
            auto field = il2cpp_class_get_field_from_name(method->klass, name.c_str());
            if (!field)
                return whenUnavailable;
            bool value = false;
            il2cpp_field_get_value(static_cast<Il2CppObject*>(object), field, &value);
            return value;
        }
    }

    bool Enabled() { return Config().enabled; }
    const std::filesystem::path& Root() { return Config().root; }

    void Tick()
    {
        if (!Enabled())
            return;
        static auto frameCount = Resolve<int (*)()>("UnityEngine.Time::get_frameCount()");
        if (!frameCount || frameCount() == lastFrame)
            return;
        lastFrame = frameCount();
        TraceFrame(lastFrame);
        if (!window || !IsWindow(window))
            window = UnityWindow();
        const auto& cfg = Config();
        ApplySettings(cfg);
        if (!window || GetForegroundWindow() != window)
        {
            // Sample held buttons again when focus returns without generating edges.
            previous.fill(true);
            queued.clear();
            swipeStep = 3;
            pausePressed = false;
            tilt = 0;
            return;
        }

        std::array<bool, ActionCount> down{};
        for (size_t i = 0; i < down.size(); ++i)
            for (int key : cfg.keys[i])
                if (i != Pause || key != VK_ESCAPE || !cfg.nativeEscape)
                    down[i] = down[i] || (GetAsyncKeyState(key) & 0x8000);
        static auto xinput = cfg.xinput ? LoadXInput() : nullptr;
        float stick = 0;
        if (xinput)
        {
            for (DWORD i = 0; i < XUSER_MAX_COUNT; ++i)
            {
                XINPUT_STATE state{};
                if (xinput(i, &state) != ERROR_SUCCESS)
                    continue;
                const WORD buttons = state.Gamepad.wButtons;
                down[Jump] = down[Jump] || (buttons & (XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_DPAD_UP));
                down[Slide] = down[Slide] || (buttons & (XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_DPAD_DOWN));
                down[Left] = down[Left] || (buttons & XINPUT_GAMEPAD_DPAD_LEFT);
                down[Right] = down[Right] || (buttons & XINPUT_GAMEPAD_DPAD_RIGHT);
                down[Pause] = down[Pause] || (buttons & XINPUT_GAMEPAD_START);
                const int raw = state.Gamepad.sThumbLX;
                const int amount = std::abs(raw) - XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE;
                if (amount > 0)
                    stick = std::copysign(std::min(1.0f, float(amount) / (32767 - XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE)), float(raw));
                break;
            }
        }
        float keyboard = float(down[LeanRight]) - float(down[LeanLeft]);
        const float sample = std::clamp((keyboard != 0 ? keyboard : stick) * cfg.sensitivity, -1.0f, 1.0f);
        if (TraceInput() && std::abs(tilt - sample) > 0.1f)
            Log("PC input: lateral tilt %+.2f", sample);
        tilt = sample;
        pausePressed = down[Pause] && !previous[Pause];
        if (down[Fullscreen] && !previous[Fullscreen])
            ToggleFullscreen();
        for (int i = Jump; i <= Right; ++i)
            if (down[i] && !previous[i] && queued.size() < 8)
                queued.push_back(Action(i));
        previous = down;

        if (swipeStep < 3)
            ++swipeStep;
        if (swipeStep == 3 && !queued.empty() && !(GetAsyncKeyState(VK_LBUTTON) & 0x8000))
        {
            RECT rect{};
            GetClientRect(window, &rect);
            const auto direction = queued.front();
            queued.pop_front();
            if (TraceInput())
            {
                static const char* names[] = {"jump", "slide", "turn left", "turn right"};
                Log("PC input: %s swipe", names[direction]);
            }
            const float distance = float(std::min(rect.right, rect.bottom)) * 0.42f;
            currentSwipe = {0, rect.right * 0.5f, rect.bottom * 0.5f,
                direction == Left ? -distance : direction == Right ? distance : 0.0f,
                direction == Slide ? -distance : direction == Jump ? distance : 0.0f};
            swipeStep = 0;
        }
    }

    bool GetSwipe(Swipe& swipe)
    {
        if (swipeStep == 3)
            return false;
        swipe = currentSwipe;
        if (swipeStep != 0)
        {
            swipe.x += swipe.dx;
            swipe.y += swipe.dy;
        }
        if (swipeStep != 1)
            swipe.dx = swipe.dy = 0;
        swipe.phase = swipeStep == 2 ? 3 : swipeStep;
        return true;
    }

    float Tilt()
    {
        Tick();
        return tilt;
    }

    void OnUpdate(const MethodInfo* method, void* object)
    {
        const auto& cfg = Config();
        if (!cfg.enabled || !object || !method || cfg.updateClass.empty() || cfg.updateClass != method->klass->name ||
            std::strcmp(method->name, "Update") != 0)
            return;
        Tick();
        if (!pausePressed || cfg.pauseMethod.empty())
            return;
        pausePressed = false;
        if (!StateFlag(method, object, cfg.startedField, cfg.startedField.empty()) ||
            StateFlag(method, object, cfg.overField, false) || StateFlag(method, object, cfg.pausedField, false))
            return;
        if (auto pause = il2cpp_class_get_method_from_name(method->klass, cfg.pauseMethod.c_str(), 0))
        {
            Il2CppException* exception = nullptr;
            dur_orig_il2cpp_runtime_invoke(pause, object, nullptr, &exception);
            if (exception)
                Log("PC input: the game's pause callback raised an exception");
            else if (TraceInput())
                Log("PC input: original pause callback invoked");
        }
    }

    void* Icall(const char* name)
    {
        if (!name || !Enabled())
            return nullptr;
        if (std::strcmp(name, "UnityEngine.Input::get_acceleration_Injected(UnityEngine.Vector3&)") == 0)
            return reinterpret_cast<void*>(&Acceleration);
        return PreferenceIcall(name);
    }
}
