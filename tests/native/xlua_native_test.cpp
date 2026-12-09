// Test of a recompiled libxlua (dur.bat native UNO libxlua.so): loads xlua.dll
// from a folder (with xlua_host.dll and native\libxlua.so), creates a LuaJIT
// state through the forwarded API and runs Lua code against the translated
// NetEase extensions (cjson.safe, corelib, perflib, Serializable, tolua).
//   xlua_native_test DIR [PACK_DIR]
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <windows.h>

typedef struct lua_State lua_State;
typedef int (*lua_CFunction)(lua_State*);

#define API(r, n, p) static r(*n) p
API(lua_State*, luaL_newstate, ());
API(void, luaL_openlibs, (lua_State*));
API(int, luaL_loadstring, (lua_State*, const char*));
API(int, lua_pcall, (lua_State*, int, int, int));
API(const char*, lua_tolstring, (lua_State*, int, size_t*));
API(void, lua_settop, (lua_State*, int));
API(int, lua_gettop, (lua_State*));
API(void, lua_pushcclosure, (lua_State*, lua_CFunction, int));
API(void, lua_setfield, (lua_State*, int, const char*));
API(void, lua_close, (lua_State*));
API(int, luaopen_cjson_safe, (lua_State*));
API(int, luaopen_corelib, (lua_State*));
API(int, luaopen_perflib, (lua_State*));
API(void, Serializable_Register, (lua_State*));
API(void, PropertySerializer_Register, (lua_State*));
API(void, RegisterWrapDLLFun, (lua_State*));
API(void, core_Init, ());
API(void, core_SetAppPath, (const char*, const char*));
API(int, core_OpenFilePack2Game, (const char*));
API(int, core_ExistFileInPack, (const char*));
API(void*, core_ReadFileContentInPack, (const char*, int*));
API(void, core_DeleteHeapBuffer, (void*));
API(void, core_Destroy, ());

static HMODULE g_dll;
template <typename T> static void Get(T& f, const char* name)
{
    f = reinterpret_cast<T>(GetProcAddress(g_dll, name));
    if (!f) { printf("FAIL: export %s missing\n", name); exit(2); }
}

static int failures = 0;
static void Run(lua_State* L, const char* name, const char* code)
{
    int top = lua_gettop(L);
    if (luaL_loadstring(L, code) || lua_pcall(L, 0, 1, 0))
    {
        printf("FAIL %-28s %s\n", name, lua_tolstring(L, -1, nullptr));
        failures++;
    }
    else
        printf("ok   %-28s %s\n", name, lua_tolstring(L, -1, nullptr) ? lua_tolstring(L, -1, nullptr) : "(nil)");
    lua_settop(L, top);
}

int main(int argc, char** argv)
{
    if (argc < 2) { printf("usage: xlua_native_test DIR [PACK_DIR]\n"); return 2; }
    SetDllDirectoryA(argv[1]);
    std::string dll = std::string(argv[1]) + "/xlua.dll";
    g_dll = LoadLibraryA(dll.c_str());
    if (!g_dll) { printf("FAIL: LoadLibrary %s: %lu\n", dll.c_str(), GetLastError()); return 2; }
    Get(luaL_newstate, "luaL_newstate"); Get(luaL_openlibs, "luaL_openlibs"); Get(luaL_loadstring, "luaL_loadstring");
    Get(lua_pcall, "lua_pcall"); Get(lua_tolstring, "lua_tolstring"); Get(lua_settop, "lua_settop");
    Get(lua_gettop, "lua_gettop"); Get(lua_pushcclosure, "lua_pushcclosure"); Get(lua_setfield, "lua_setfield");
    Get(lua_close, "lua_close"); Get(luaopen_cjson_safe, "luaopen_cjson_safe"); Get(luaopen_corelib, "luaopen_corelib");
    Get(luaopen_perflib, "luaopen_perflib"); Get(Serializable_Register, "Serializable_Register");
    Get(PropertySerializer_Register, "PropertySerializer_Register"); Get(RegisterWrapDLLFun, "RegisterWrapDLLFun");
    Get(core_Init, "core_Init"); Get(core_SetAppPath, "core_SetAppPath"); Get(core_OpenFilePack2Game, "core_OpenFilePack2Game");
    Get(core_ExistFileInPack, "core_ExistFileInPack"); Get(core_ReadFileContentInPack, "core_ReadFileContentInPack");
    Get(core_DeleteHeapBuffer, "core_DeleteHeapBuffer"); Get(core_Destroy, "core_Destroy");

    lua_State* L = luaL_newstate();
    luaL_openlibs(L);
    Run(L, "luajit", "return jit and jit.version or _VERSION");
    // the extensions as XLua registers them: package.preload / globals
    const char* reg = "package.preload['cjson.safe'] = ...";
    (void)reg;
    lua_pushcclosure(L, luaopen_cjson_safe, 0);
    lua_setfield(L, -10002, "luaopen_cjson_safe_fn");
    lua_pushcclosure(L, luaopen_corelib, 0);
    lua_setfield(L, -10002, "luaopen_corelib_fn");
    lua_pushcclosure(L, luaopen_perflib, 0);
    lua_setfield(L, -10002, "luaopen_perflib_fn");
    Run(L, "cjson.safe open", "cjson = luaopen_cjson_safe_fn(); return type(cjson)");
    Run(L, "cjson.encode", "return cjson.encode({a=1, b={true,false,'x'}, c=1.5})");
    Run(L, "cjson.decode", "local t = cjson.decode('{\"n\":[1,2,3],\"s\":\"uno\",\"f\":2.25}') return t.s..#t.n..t.f");
    Run(L, "cjson.safe bad json", "local v, e = cjson.decode('{bad') return tostring(v)..' / '..tostring(e)");
    Run(L, "cjson round trip", "local s = cjson.encode(cjson.decode('[1,\"a\",{\"k\":null}]')) return s");
    Run(L, "corelib open", "local r = luaopen_corelib_fn(); corelib = corelib or r; local t = corelib; local n = {} for k in pairs(t or {}) do n[#n+1]=k end table.sort(n) return type(t)..': '..table.concat(n, ',')");
    Run(L, "perflib open", "local r = luaopen_perflib_fn(); local t = perflib or r; local n = {} for k in pairs(type(t)=='table' and t or {}) do n[#n+1]=k end table.sort(n) return type(t)..': '..table.concat(n, ',')");
    Serializable_Register(L);
    PropertySerializer_Register(L);
    RegisterWrapDLLFun(L);
    Run(L, "globals after register", "local n = {} for k, v in pairs(_G) do if type(v)=='function' and not ({print=1}) [k] then n[#n+1]=k end end table.sort(n) return table.concat(n, ',')");
    Run(L, "Serializable tables", "local n = {} for k, v in pairs(_G) do if type(k)=='string' and (k:find('Serial') or k:find('Prop') or k:find('Wrap')) then n[#n+1]=k..':'..type(v) end end table.sort(n) return table.concat(n, ' ')");
    Run(L, "cjson.safe unsupported type", "local v, e = cjson.encode(function() end) return tostring(v)..' / '..tostring(e)");
    Run(L, "luaL_argerror via guest", "local ok, e = pcall(corelib.CreatePack) return tostring(ok)..' / '..tostring(e)");
    Run(L, "error from guest fn", "local ok, e = pcall(Prop_LoadFromString, 1, 2, 3) return tostring(ok)..' / '..tostring(e)");
    Run(L, "guest call after errors", "return cjson.encode({ok=true})");
    Run(L, "gc with guest objects", "for i = 1, 2000 do local t = cjson.decode('{\"k\":[1,2,3]}') end collectgarbage() return tostring(collectgarbage('count') > 0)");

    core_Init();
    printf("ok   core_Init\n");
    if (argc > 2)
    {
        std::string dir = argv[2];
        core_SetAppPath(dir.c_str(), dir.c_str());
        printf("ok   core_SetAppPath(%s)\n", dir.c_str());
    }
    core_Destroy();
    printf("ok   core_Destroy\n");
    lua_close(L);
    printf("%s (%d failures)\n", failures ? "FAILED" : "PASSED", failures);
    return failures ? 1 : 0;
}
