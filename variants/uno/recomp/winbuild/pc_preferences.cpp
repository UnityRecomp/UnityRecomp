#include "pc_input.h"
#include "il2cpp-object-internals.h"
#include "recomp_log.h"
#include "vm/InternalCalls.h"
#include "vm/String.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <variant>

namespace recomp::pc
{
    namespace
    {
        using Value = std::variant<std::monostate, int32_t, float, std::wstring>;
        constexpr uint32_t fileId = 0x31504344; // DCP1

        std::wstring ReadManaged(Il2CppString* str)
        {
            return str ? std::wstring(reinterpret_cast<const wchar_t*>(str->chars), str->length) : std::wstring();
        }

        Il2CppString* Managed(const std::wstring& str)
        {
            return il2cpp::vm::String::NewUtf16(reinterpret_cast<const Il2CppChar*>(str.data()), int(str.size()));
        }

        template<class T>
        bool Read(std::istream& file, T& value)
        {
            return bool(file.read(reinterpret_cast<char*>(&value), sizeof(value)));
        }

        bool Read(std::istream& file, std::wstring& text)
        {
            uint32_t length;
            if (!Read(file, length) || length > 4 * 1024 * 1024)
                return false;
            text.resize(length);
            return bool(file.read(reinterpret_cast<char*>(text.data()), length * sizeof(wchar_t)));
        }

        template<class T>
        void Write(std::ostream& file, const T& value)
        {
            file.write(reinterpret_cast<const char*>(&value), sizeof(value));
        }

        void Write(std::ostream& file, const std::wstring& text)
        {
            Write(file, uint32_t(text.size()));
            file.write(reinterpret_cast<const char*>(text.data()), text.size() * sizeof(wchar_t));
        }

        struct Preferences
        {
            std::mutex mutex;
            std::map<std::wstring, Value> values;
            bool inherit = true;
            bool readable = true;
            std::filesystem::path path = Root() / "userdata" / "pc-prefs.dat";

            Preferences()
            {
                if (!std::filesystem::exists(path))
                    return;
                std::ifstream file(path, std::ios::binary);
                uint32_t magic, count;
                uint8_t inherited;
                if (!Read(file, magic) || magic != fileId || !Read(file, inherited) ||
                    !Read(file, count) || count > 100000)
                {
                    readable = false;
                    return;
                }
                inherit = inherited != 0;
                for (uint32_t i = 0; i < count; ++i)
                {
                    std::wstring key, string;
                    uint8_t type;
                    int32_t integer;
                    float number;
                    if (!Read(file, key) || !Read(file, type))
                        break;
                    if (type == 0) values.emplace(std::move(key), std::monostate{});
                    else if (type == 1 && Read(file, integer)) values.emplace(std::move(key), integer);
                    else if (type == 2 && Read(file, number)) values.emplace(std::move(key), number);
                    else if (type == 3 && Read(file, string)) values.emplace(std::move(key), std::move(string));
                    else break;
                }
                readable = values.size() == count;
            }

            bool WriteFile()
            {
                if (!readable)
                {
                    Log("PC preferences: unreadable save retained at its existing path");
                    return false;
                }
                auto tmp = path;
                tmp += L".tmp";
                std::ofstream file(tmp, std::ios::binary | std::ios::trunc);
                Write(file, fileId);
                Write(file, uint8_t(inherit));
                Write(file, uint32_t(values.size()));
                for (const auto& pair : values)
                {
                    Write(file, pair.first);
                    Write(file, uint8_t(pair.second.index()));
                    if (auto value = std::get_if<int32_t>(&pair.second)) Write(file, *value);
                    if (auto value = std::get_if<float>(&pair.second)) Write(file, *value);
                    if (auto value = std::get_if<std::wstring>(&pair.second)) Write(file, *value);
                }
                file.close();
                if (!file || !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
                {
                    Log("PC preferences: could not commit the save file");
                    return false;
                }
                return true;
            }

            bool Put(Il2CppString* key, Value value)
            {
                std::lock_guard<std::mutex> lock(mutex);
                values[ReadManaged(key)] = std::move(value);
                return WriteFile();
            }

            template<class T, class Legacy>
            T Get(Il2CppString* key, T fallback, Legacy readLegacy)
            {
                std::lock_guard<std::mutex> lock(mutex);
                auto found = values.find(ReadManaged(key));
                if (found == values.end())
                    return inherit ? readLegacy() : fallback;
                const auto value = std::get_if<T>(&found->second);
                return value ? *value : fallback;
            }
        };

        Preferences& Prefs()
        {
            static Preferences data;
            return data;
        }

        template<class T>
        T Legacy(const char* name)
        {
            return reinterpret_cast<T>(il2cpp::vm::InternalCalls::Resolve(name));
        }

        bool SetInt(Il2CppString* key, int32_t val) { return Prefs().Put(key, val); }
        bool SetFloat(Il2CppString* key, float val) { return Prefs().Put(key, val); }
        bool SetString(Il2CppString* key, Il2CppString* val) { return Prefs().Put(key, ReadManaged(val)); }

        int32_t GetInt(Il2CppString* key, int32_t fallback)
        {
            static auto orig = Legacy<decltype(&GetInt)>("UnityEngine.PlayerPrefs::GetInt(System.String,System.Int32)");
            return Prefs().Get(key, fallback, [&] { return orig ? orig(key, fallback) : fallback; });
        }
        float GetFloat(Il2CppString* key, float fallback)
        {
            static auto orig = Legacy<decltype(&GetFloat)>("UnityEngine.PlayerPrefs::GetFloat(System.String,System.Single)");
            return Prefs().Get(key, fallback, [&] { return orig ? orig(key, fallback) : fallback; });
        }
        Il2CppString* GetString(Il2CppString* key, Il2CppString* fallback)
        {
            static auto orig = Legacy<decltype(&GetString)>("UnityEngine.PlayerPrefs::GetString(System.String,System.String)");
            return Managed(Prefs().Get(key, ReadManaged(fallback), [&] { return ReadManaged(orig ? orig(key, fallback) : fallback); }));
        }
        bool HasKey(Il2CppString* key)
        {
            static auto orig = Legacy<decltype(&HasKey)>("UnityEngine.PlayerPrefs::HasKey(System.String)");
            auto& prefs = Prefs();
            std::lock_guard<std::mutex> lock(prefs.mutex);
            auto it = prefs.values.find(ReadManaged(key));
            if (it != prefs.values.end())
                return it->second.index() != 0;
            return prefs.inherit && orig && orig(key);
        }
        void DeleteKey(Il2CppString* key) { Prefs().Put(key, std::monostate{}); }
        void DeleteAll()
        {
            auto& prefs = Prefs();
            std::lock_guard<std::mutex> lock(prefs.mutex);
            prefs.inherit = false;
            prefs.values.clear();
            prefs.WriteFile();
        }
        void Save()
        {
            auto& prefs = Prefs();
            std::lock_guard<std::mutex> lock(prefs.mutex);
            prefs.WriteFile();
        }
        Il2CppString* PersistentDataPath()
        {
            auto path = Root() / "userdata" / "game";
            std::error_code error;
            std::filesystem::create_directories(path, error);
            return Managed(path.generic_wstring());
        }
    }

    void* PreferenceIcall(const char* name)
    {
        constexpr char prefix[] = "UnityEngine.PlayerPrefs::";
        if (std::strncmp(name, prefix, sizeof(prefix) - 1) != 0)
            return std::strcmp(name, "UnityEngine.Application::get_persistentDataPath()") == 0
                ? reinterpret_cast<void*>(&PersistentDataPath) : nullptr;
        name += sizeof(prefix) - 1;
        const std::pair<const char*, void*> methods[] = {
            {"TrySetInt(System.String,System.Int32)", reinterpret_cast<void*>(&SetInt)},
            {"TrySetFloat(System.String,System.Single)", reinterpret_cast<void*>(&SetFloat)},
            {"TrySetSetString(System.String,System.String)", reinterpret_cast<void*>(&SetString)},
            {"GetInt(System.String,System.Int32)", reinterpret_cast<void*>(&GetInt)},
            {"GetFloat(System.String,System.Single)", reinterpret_cast<void*>(&GetFloat)},
            {"GetString(System.String,System.String)", reinterpret_cast<void*>(&GetString)},
            {"HasKey(System.String)", reinterpret_cast<void*>(&HasKey)},
            {"DeleteKey(System.String)", reinterpret_cast<void*>(&DeleteKey)},
            {"DeleteAll()", reinterpret_cast<void*>(&DeleteAll)},
            {"Save()", reinterpret_cast<void*>(&Save)},
        };
        for (const auto& entry : methods)
            if (std::strcmp(entry.first, name) == 0)
                return entry.second;
        return nullptr;
    }
}
