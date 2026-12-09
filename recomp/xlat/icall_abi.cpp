// Calling convention of engine icalls reached through a pointer.
//
// The translated code calls an icall (UnityEngine.* extern method bound at run time by
// il2cpp_codegen_resolve_icall) the way AAPCS64 places the arguments: integers in x0-x7,
// float/double in v0-v7, homogeneous float structs in consecutive v registers. The
// Windows player's function takes the Win64 convention (one slot per argument; the first
// four in RCX/RDX/R8/R9 or XMM0-3 by position). The plain fallback of recomp_runtime.cpp
// passes x0-x7 only, which is right for integer/pointer signatures and wrong for any
// float: Material.SetFloatImpl(int, float) received whatever XMM2 held, so Free Fire's
// UI materials got Blend Zero Zero and drew black (gl_trace, 2026-12-08). Here each
// resolved icall is looked up in the metadata (class, name, parameter types) and, when
// its signature has a float, double or struct by value, registered with its argument
// kinds for pinvoke_typed.cpp, which moves each value to its Win64 slot.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "il2cpp-config.h"
#include "il2cpp-api.h"
#include "il2cpp-class-internals.h"
#include "il2cpp-object-internals.h"
#include "il2cpp-tabledefs.h"

#include "recomp_log.h"

namespace recomp
{
    void RegisterTypedTarget(uint64_t target, const char* params, const char* ret, const char* name);

    namespace icall_abi
    {
        namespace
        {
            std::string TypeName(const Il2CppType* t)
            {
                char* n = il2cpp_type_get_name(t);
                std::string s = n ? n : "";
                il2cpp_free(n);
                return s;
            }

            // All instance fields, nested structs flattened, of one float kind: an HFA
            // when there are 1..4 of them (AAPCS64 passes it in v registers).
            bool Flatten(Il2CppClass* k, int& count, int& kind, int depth)
            {
                if (depth > 4)
                    return false;
                void* iter = nullptr;
                while (FieldInfo* f = il2cpp_class_get_fields(k, &iter))
                {
                    const Il2CppType* ft = il2cpp_field_get_type(f);
                    if (il2cpp_field_get_flags(f) & FIELD_ATTRIBUTE_STATIC)
                        continue;
                    int t = il2cpp_type_get_type(ft);
                    if (t == IL2CPP_TYPE_R4 || t == IL2CPP_TYPE_R8)
                    {
                        if (kind && kind != t)
                            return false;
                        kind = t;
                        count++;
                    }
                    else if (t == IL2CPP_TYPE_VALUETYPE && !ft->byref)
                    {
                        Il2CppClass* nk = il2cpp_class_from_type(ft);
                        if (!nk || il2cpp_class_is_enum(nk) || !Flatten(nk, count, kind, depth + 1))
                            return false;
                    }
                    else
                        return false;
                }
                return true;
            }

            // The kind string pinvoke_typed.cpp parses, and whether it is not a plain integer.
            std::string Kind(const Il2CppType* t, bool& special)
            {
                if (t->byref)
                    return "intptr_t";
                switch (il2cpp_type_get_type(t))
                {
                case IL2CPP_TYPE_R4: special = true; return "float";
                case IL2CPP_TYPE_R8: special = true; return "double";
                case IL2CPP_TYPE_VALUETYPE:
                case IL2CPP_TYPE_GENERICINST:
                {
                    Il2CppClass* k = il2cpp_class_from_type(t);
                    if (!k || !il2cpp_class_is_valuetype(k) || il2cpp_class_is_enum(k))
                        return "intptr_t";  // enums and reference generic instances: one integer
                    uint32_t align = 0;
                    int32_t size = il2cpp_class_value_size(k, &align);
                    if (align == 0)
                        align = 1;
                    special = true;
                    int count = 0, kind = 0;
                    char buf[64];
                    if (Flatten(k, count, kind, 0) && count >= 1 && count <= 4)
                        snprintf(buf, sizeof buf, "S%d_%u_hfa%d%c", size, align, count, kind == IL2CPP_TYPE_R4 ? 'f' : 'd');
                    else
                        snprintf(buf, sizeof buf, "S%d_%u_", size, align);
                    return buf;
                }
                default:
                    return "intptr_t";
                }
            }

            // "Ns.Class::Method(T1,T2)" -> class, method, parameter type names
            bool Split(const char* name, std::string& ns, std::string& cls, std::string& method, std::vector<std::string>& params)
            {
                const char* colons = std::strstr(name, "::");
                const char* open = colons ? std::strchr(colons, '(') : nullptr;
                const char* close = open ? std::strrchr(open, ')') : nullptr;
                if (!colons || !open || !close)
                    return false;
                std::string full(name, colons);
                size_t dot = full.rfind('.');
                ns = dot == std::string::npos ? "" : full.substr(0, dot);
                cls = dot == std::string::npos ? full : full.substr(dot + 1);
                method.assign(colons + 2, open);
                std::string p(open + 1, close), cur;
                for (char ch : p)
                {
                    if (ch == ',') { params.push_back(cur); cur.clear(); }
                    else cur += ch;
                }
                if (!cur.empty())
                    params.push_back(cur);
                return true;
            }

            std::string Strip(std::string s)
            {
                if (!s.empty() && s.back() == '&')
                    s.pop_back();
                return s;
            }

            Il2CppClass* FindClass(const std::string& ns, const std::string& cls)
            {
                // nested types are written Outer/Inner in icall names
                std::string outer = cls, inner;
                size_t slash = cls.find('/');
                if (slash != std::string::npos)
                {
                    outer = cls.substr(0, slash);
                    inner = cls.substr(slash + 1);
                }
                size_t n = 0;
                const Il2CppAssembly** assemblies = il2cpp_domain_get_assemblies(il2cpp_domain_get(), &n);
                for (size_t i = 0; i < n; i++)
                {
                    const Il2CppImage* image = il2cpp_assembly_get_image(assemblies[i]);
                    Il2CppClass* k = il2cpp_class_from_name(image, ns.c_str(), outer.c_str());
                    if (!k)
                        continue;
                    if (inner.empty())
                        return k;
                    void* iter = nullptr;
                    while (Il2CppClass* nk = il2cpp_class_get_nested_types(k, &iter))
                        if (inner == il2cpp_class_get_name(nk))
                            return nk;
                }
                return nullptr;
            }

            const MethodInfo* FindMethod(Il2CppClass* k, const std::string& method, const std::vector<std::string>& params)
            {
                void* iter = nullptr;
                while (const MethodInfo* m = il2cpp_class_get_methods(k, &iter))
                {
                    if (method != il2cpp_method_get_name(m) || il2cpp_method_get_param_count(m) != params.size())
                        continue;
                    bool same = true;
                    for (uint32_t i = 0; i < params.size() && same; i++)
                        same = Strip(TypeName(il2cpp_method_get_param(m, i))) == Strip(params[i]);
                    if (same)
                        return m;
                }
                return nullptr;
            }
        }

        // Called for every icall the translated code resolves, with the pointer it gets.
        void Register(const char* name, const void* target)
        {
            if (!name || !target)
                return;
            // cheap filter: only names that can involve a float or a struct by value
            // (a struct parameter appears as a type name without '&'; returns are not in
            // the name, so every icall is looked up once)
            std::string ns, cls, method;
            std::vector<std::string> params;
            if (!Split(name, ns, cls, method, params))
                return;
            Il2CppClass* k = FindClass(ns, cls);
            const MethodInfo* m = k ? FindMethod(k, method, params) : nullptr;
            if (!m)
            {
                // integer-only names are right with the plain call; say so only when it matters
                bool floats = std::strstr(name, "System.Single") || std::strstr(name, "System.Double");
                if (floats)
                    Log("FATAL: icall abi: no metadata for %s; its float arguments cannot be placed for the native call", name);
                return;
            }
            bool special = false;
            std::string kinds;
            uint32_t iflags = 0;
            if (!(il2cpp_method_get_flags(m, &iflags) & METHOD_ATTRIBUTE_STATIC))
                kinds = "P";  // this
            for (uint32_t i = 0; i < params.size(); i++)
            {
                if (!kinds.empty())
                    kinds += ",";
                kinds += Kind(il2cpp_method_get_param(m, i), special);
            }
            const Il2CppType* rt = il2cpp_method_get_return_type(m);
            std::string ret = "void";
            if (rt && il2cpp_type_get_type(rt) != IL2CPP_TYPE_VOID)
            {
                bool retSpecial = false;
                ret = Kind(rt, retSpecial);
                if (retSpecial && ret[0] == 'S')
                {
                    // AAPCS64 and Win64 return structs differently; pinvoke_typed.cpp has no
                    // conversion for it yet
                    Log("FATAL: icall abi: %s returns a struct by value (%s); the native call cannot return it correctly", name, ret.c_str());
                    return;
                }
                special |= retSpecial;
            }
            if (!special)
                return;
            // the strings live as long as the process (the registry keeps the pointers)
            static std::mutex lock;
            static std::vector<std::string*> keep;
            std::lock_guard<std::mutex> hold(lock);
            auto* p = new std::string(kinds);
            auto* r = new std::string(ret);
            auto* n = new std::string(name);
            keep.push_back(p);
            keep.push_back(r);
            keep.push_back(n);
            RegisterTypedTarget(reinterpret_cast<uint64_t>(target), p->c_str(), r->c_str(), n->c_str());
            static int logged;
            if (logged++ < 400)
                Log("icall abi: %s -> (%s) %s", name, p->c_str(), r->c_str());
        }
    }
}
