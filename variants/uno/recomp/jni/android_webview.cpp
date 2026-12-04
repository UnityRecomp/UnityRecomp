#include "jvm_host.h"
#include "../../downloads/webview2-1.0.3856.49/include/WebView2.h"

#include <windows.h>
#include <wrl.h>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace dur::jni::android
{
    HWND DialogWindowHandle(jlong);

    namespace
    {
        using Microsoft::WRL::Callback;
        using Microsoft::WRL::ComPtr;
        using StartBrowser = HRESULT (STDAPICALLTYPE *)(PCWSTR, PCWSTR, ICoreWebView2EnvironmentOptions*,
            ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*);

        struct Browser
        {
            JNIEnv* env;
            jobject target;
            jmethodID completed;
            jmethodID intercept;
            jmethodID readAsset;
            ComPtr<ICoreWebView2Environment> environment;
            ComPtr<ICoreWebView2Controller> controller;
            ComPtr<ICoreWebView2> view;
            RECT bounds{};
            std::wstring pending;
            bool visible = false;
            bool appNavigation = false;

            Browser(JNIEnv* e, jobject object) : env(e), target(e->NewGlobalRef(object))
            {
                jclass cls = e->GetObjectClass(object);
                completed = e->GetMethodID(cls, "navigationComplete", "(Ljava/lang/String;Z)V");
                intercept = e->GetMethodID(cls, "navigationRequested", "(Ljava/lang/String;)Z");
                readAsset = e->GetMethodID(cls, "readPackagedAsset", "(Ljava/lang/String;)[B");
                e->DeleteLocalRef(cls);
            }

            ~Browser()
            {
                if (controller) controller->Close();
                if (target) env->DeleteGlobalRef(target);
            }

            void Result(PCWSTR url, bool success)
            {
                if (!target || env->ExceptionCheck()) return;
                jstring value = url ? env->NewString(reinterpret_cast<const jchar*>(url),
                                                     static_cast<jsize>(wcslen(url))) : nullptr;
                env->CallVoidMethod(target, completed, value, jboolean(success));
                if (value) env->DeleteLocalRef(value);
            }

            HRESULT ReadAsset(ICoreWebView2WebResourceRequestedEventArgs* args)
            {
                constexpr std::wstring_view assetOrigin = L"https://android-apk.invalid/";
                ComPtr<ICoreWebView2WebResourceRequest> request;
                if (FAILED(args->get_Request(&request))) return E_FAIL;
                wchar_t* value = nullptr;
                if (FAILED(request->get_Uri(&value)) || !value) return E_FAIL;
                std::wstring uri(value);
                CoTaskMemFree(value);
                if (uri.compare(0, assetOrigin.size(), assetOrigin) != 0) return S_OK;

                ComPtr<IStream> stream;
                auto url = env->NewString(reinterpret_cast<const jchar*>(uri.data()), static_cast<jsize>(uri.size()));
                auto bytes = url ? static_cast<jbyteArray>(env->CallObjectMethod(target, readAsset, url)) : nullptr;
                if (url) env->DeleteLocalRef(url);
                bool found = false;
                if (bytes && !env->ExceptionCheck())
                {
                    HRESULT hr = CreateStreamOnHGlobal(nullptr, TRUE, &stream);
                    jsize length = env->GetArrayLength(bytes);
                    auto* body = env->GetByteArrayElements(bytes, nullptr);
                    if (SUCCEEDED(hr) && body)
                    {
                        LARGE_INTEGER start{};
                        found = SUCCEEDED(stream->Write(body, length, nullptr)) &&
                                SUCCEEDED(stream->Seek(start, STREAM_SEEK_SET, nullptr));
                    }
                    if (body) env->ReleaseByteArrayElements(bytes, body, JNI_ABORT);
                }
                if (bytes) env->DeleteLocalRef(bytes);
                if (env->ExceptionCheck()) return E_FAIL;

                auto end = uri.find_first_of(L"?#");
                std::wstring_view path(uri.data(), end == std::wstring::npos ? uri.size() : end);
                auto dot = path.rfind(L'.');
                auto type = dot == std::wstring_view::npos ? std::wstring_view{} : path.substr(dot);
                PCWSTR headers = L"Content-Type: application/octet-stream";
                if (type == L".html" || type == L".htm") headers = L"Content-Type: text/html; charset=utf-8";
                else if (type == L".css") headers = L"Content-Type: text/css; charset=utf-8";
                else if (type == L".png") headers = L"Content-Type: image/png";
                else if (type == L".jpg" || type == L".jpeg") headers = L"Content-Type: image/jpeg";
                else if (type == L".svg") headers = L"Content-Type: image/svg+xml";
                else if (type == L".gif") headers = L"Content-Type: image/gif";
                ComPtr<ICoreWebView2WebResourceResponse> response;
                HRESULT result = environment->CreateWebResourceResponse(found ? stream.Get() : nullptr,
                    found ? 200 : 404, found ? L"OK" : L"Not Found", headers, &response);
                return SUCCEEDED(result) ? args->put_Response(response.Get()) : result;
            }

            void Layout()
            {
                if (!controller) return;
                controller->put_Bounds(bounds);
                controller->put_IsVisible(visible);
            }

            void Navigate()
            {
                if (!view || pending.empty()) return;
                auto url = std::move(pending);
                pending.clear();
                appNavigation = true;
                if (FAILED(view->Navigate(url.c_str())))
                {
                    appNavigation = false;
                    Result(url.c_str(), false);
                }
            }
        };

        using BrowserHandle = std::shared_ptr<Browser>;

        StartBrowser Loader()
        {
            static auto create = []()
            {
                auto dll = LoadLibraryExW(L"WebView2Loader.dll", nullptr, LOAD_LIBRARY_SEARCH_APPLICATION_DIR);
                return dll ? reinterpret_cast<StartBrowser>(
                    GetProcAddress(dll, "CreateCoreWebView2EnvironmentWithOptions")) : nullptr;
            }();
            return create;
        }

        jlong JNICALL Open(JNIEnv* e, jobject target, jlong dialog)
        {
            auto create = Loader();
            HWND owner = DialogWindowHandle(dialog);

            wchar_t data[32768];
            DWORD length = GetEnvironmentVariableW(L"ANDROID_DATA", data, DWORD(std::size(data)));
            if (!create || !owner || !length || length >= std::size(data)) return 0;
            std::wstring profile(data, length);

            thread_local const HRESULT apartment = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            if (FAILED(apartment)) return 0;
            profile += L"\\webview2";
            auto browser = std::make_shared<Browser>(e, target);
            if (e->ExceptionCheck() || !browser->target) return 0;
            std::weak_ptr<Browser> reference = browser;
            auto envReady = Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
                [reference, owner](HRESULT result, ICoreWebView2Environment* environment) -> HRESULT
                {
                    auto state = reference.lock();
                    if (!state) return S_OK;
                    if (FAILED(result) || !environment) { state->Result(nullptr, false); return S_OK; }
                    state->environment = environment;
                    auto ready = Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                        [reference](HRESULT result, ICoreWebView2Controller* controller) -> HRESULT
                        {
                            auto state = reference.lock();
                            if (!state) { if (controller) controller->Close(); return S_OK; }
                            if (FAILED(result) || !controller ||
                                FAILED(controller->get_CoreWebView2(&state->view)))
                            {
                                state->Result(nullptr, false);
                                return S_OK;
                            }
                            ComPtr<ICoreWebView2Settings> settings;
                            if (FAILED(state->view->get_Settings(&settings)) ||
                                FAILED(settings->put_IsScriptEnabled(FALSE)) ||
                                FAILED(settings->put_AreHostObjectsAllowed(FALSE)) ||
                                FAILED(settings->put_IsWebMessageEnabled(FALSE)) ||
                                FAILED(settings->put_AreDevToolsEnabled(FALSE)))
                            {
                                state->Result(nullptr, false);
                                return S_OK;
                            }
                            state->controller = controller;
                            state->Layout();
                            EventRegistrationToken token{};
                            auto navigating = Callback<ICoreWebView2NavigationStartingEventHandler>(
                                [reference](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT
                                {
                                    auto state = reference.lock();
                                    BOOL user = FALSE;
                                    if (!state || std::exchange(state->appNavigation, false) || FAILED(args->get_IsUserInitiated(&user)) || !user ||
                                        state->env->ExceptionCheck()) return S_OK;
                                    wchar_t* url = nullptr;
                                    if (SUCCEEDED(args->get_Uri(&url)) && url)
                                    {
                                        auto e = state->env;
                                        auto text = e->NewString(reinterpret_cast<const jchar*>(url),
                                                                 static_cast<jsize>(wcslen(url)));
                                        if (text && e->CallBooleanMethod(state->target, state->intercept, text))
                                            args->put_Cancel(TRUE);
                                        if (text) e->DeleteLocalRef(text);
                                    }
                                    CoTaskMemFree(url);
                                    return S_OK;
                                });
                            auto complete = Callback<ICoreWebView2NavigationCompletedEventHandler>(
                                [reference](ICoreWebView2* view, ICoreWebView2NavigationCompletedEventArgs* args)
                                    -> HRESULT
                                {
                                    auto state = reference.lock();
                                    if (!state) return S_OK;
                                    wchar_t* source = nullptr;
                                    BOOL success = FALSE;
                                    view->get_Source(&source);
                                    args->get_IsSuccess(&success);
                                    state->Result(source, success != FALSE);
                                    CoTaskMemFree(source);
                                    return S_OK;
                                });
                            auto readAsset = Callback<ICoreWebView2WebResourceRequestedEventHandler>(
                                [reference](ICoreWebView2*, ICoreWebView2WebResourceRequestedEventArgs* args) -> HRESULT
                                {
                                    auto state = reference.lock();
                                    return state ? state->ReadAsset(args) : S_OK;
                                });
                            if (FAILED(state->view->AddWebResourceRequestedFilter(L"https://android-apk.invalid/*",
                                    COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL)) ||
                                FAILED(state->view->add_WebResourceRequested(readAsset.Get(), &token)) ||
                                FAILED(state->view->add_NavigationStarting(navigating.Get(), &token)) ||
                                FAILED(state->view->add_NavigationCompleted(complete.Get(), &token)))
                            {
                                state->Result(nullptr, false);
                                return S_OK;
                            }
                            state->Navigate();
                            return S_OK;
                        });
                    if (FAILED(environment->CreateCoreWebView2Controller(owner, ready.Get())))
                        state->Result(nullptr, false);
                    return S_OK;
                });
            if (FAILED(create(nullptr, profile.c_str(), nullptr, envReady.Get()))) return 0;
            return reinterpret_cast<jlong>(new BrowserHandle(std::move(browser)));
        }

        void JNICALL Close(JNIEnv*, jobject, jlong handle)
        {
            delete reinterpret_cast<BrowserHandle*>(handle);
        }

        void JNICALL Layout(JNIEnv*, jobject, jlong handle, jint x, jint y, jint w, jint h, jboolean visible)
        {
            auto& state = **reinterpret_cast<BrowserHandle*>(handle);
            state.bounds = {x, y, x + w, y + h};
            state.visible = visible != JNI_FALSE;
            state.Layout();
        }

        void JNICALL Navigate(JNIEnv* e, jobject, jlong handle, jstring url)
        {
            if (!url) return;
            auto state = *reinterpret_cast<BrowserHandle*>(handle);
            const jchar* text = e->GetStringChars(url, nullptr);
            if (!text) return;
            state->pending.assign(reinterpret_cast<const wchar_t*>(text), e->GetStringLength(url));
            e->ReleaseStringChars(url, text);
            state->Navigate();
        }
    }

    int RegisterWebView(JNIEnv* e)
    {
        jclass cls = e->FindClass("android/webkit/DurWebView");
        if (!cls) { e->ExceptionClear(); return 0; }
        #define N(name, sig, fn) {const_cast<char*>(name), const_cast<char*>(sig), reinterpret_cast<void*>(fn)}
        const JNINativeMethod methods[] = {
            N("open", "(J)J", Open),
            N("close", "(J)V", Close),
            N("layout", "(JIIIIZ)V", Layout),
            N("navigate", "(JLjava/lang/String;)V", Navigate),
        };
        #undef N
        int status = e->RegisterNatives(cls, methods, int(std::size(methods)));
        e->DeleteLocalRef(cls);
        return status == JNI_OK ? int(std::size(methods)) : 0;
    }
}
