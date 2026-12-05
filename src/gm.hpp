// Minimal interop with the GameMaker Studio 2.2-era VM runner of "Honey, I Joined a Cult".
// Addresses come from static analysis of this exact exe build (no ASLR, ImageBase 0x400000).
#pragma once
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace gm
{
    struct CInstance;

    struct RefString
    {
        const char* m_thing;
        int m_refCount;
        int m_size;
    };

    enum Kind : uint32_t
    {
        VALUE_REAL = 0,
        VALUE_STRING = 1,
        VALUE_ARRAY = 2,
        VALUE_PTR = 3,
        VALUE_UNDEFINED = 5,
        VALUE_OBJECT = 6,
        VALUE_INT32 = 7,
        VALUE_INT64 = 10,
        VALUE_BOOL = 13,
    };

    struct RValue
    {
        union
        {
            double m_Real;
            int32_t m_i32;
            int64_t m_i64;
            void* m_Pointer;
            RefString* m_String;
        };
        uint32_t m_Flags;
        uint32_t m_Kind;

        uint32_t kind() const { return m_Kind & 0x00FFFFFF; }
        bool isNumber() const
        {
            uint32_t k = kind();
            return k == VALUE_REAL || k == VALUE_BOOL || k == VALUE_INT32 || k == VALUE_INT64;
        }
        double asNumber() const
        {
            switch (kind())
            {
            case VALUE_INT32: return m_i32;
            case VALUE_INT64: return (double)m_i64;
            default: return m_Real;
            }
        }
        bool isString() const { return kind() == VALUE_STRING; }
        std::string asString() const
        {
            return (m_String && m_String->m_thing) ? std::string(m_String->m_thing) : std::string();
        }
    };
    static_assert(sizeof(RValue) == 16, "RValue layout");

    typedef void (*TRoutine)(RValue* Result, CInstance* Self, CInstance* Other, int Argc, RValue* Args);

    struct RFunction
    {
        char f_name[64];
        TRoutine f_routine;
        int f_argnumb;
        int f_usage;
    };
    static_assert(sizeof(RFunction) == 0x4C, "RFunction layout");

    // The runner's built-in function table (filled by its Function_Add). Located at start-up by
    // LocateFunctionTable(); the defaults are this game build's addresses.
    inline RFunction** kFunctions = reinterpret_cast<RFunction**>(0xACF8F4);
    inline int* kFunctionCount = reinterpret_cast<int*>(0xACF8F8);

    // Finds Function_Add through the code that registers "variable_global_get" (push <name>; call
    // Function_Add), then reads the table/count addresses from Function_Add's first instruction
    // (mov edx, [count]); the array pointer sits right before the count. Survives game updates
    // that move code and data around.
    inline bool LocateFunctionTable(char* why, size_t whyLen)
    {
        auto base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
        auto nt = reinterpret_cast<PIMAGE_NT_HEADERS>(base + reinterpret_cast<PIMAGE_DOS_HEADER>(base)->e_lfanew);
        auto sec = IMAGE_FIRST_SECTION(nt);
        uint8_t *text = nullptr, *rdata = nullptr;
        size_t textSize = 0, rdataSize = 0;
        for (WORD i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++)
        {
            if (!memcmp(sec->Name, ".text", 6)) { text = base + sec->VirtualAddress; textSize = sec->Misc.VirtualSize; }
            if (!memcmp(sec->Name, ".rdata", 7)) { rdata = base + sec->VirtualAddress; rdataSize = sec->Misc.VirtualSize; }
        }
        if (!text || !rdata)
        {
            snprintf(why, whyLen, "no .text/.rdata section");
            return false;
        }
        static const char name[] = "variable_global_get";
        uint8_t* str = nullptr;
        for (size_t i = 1; i + sizeof(name) <= rdataSize; i++)
            if (rdata[i - 1] == 0 && !memcmp(rdata + i, name, sizeof(name)))
            {
                str = rdata + i;
                break;
            }
        if (!str)
        {
            snprintf(why, whyLen, "string not found");
            return false;
        }
        uint32_t strVa = reinterpret_cast<uint32_t>(str);
        for (size_t i = 0; i + 10 <= textSize; i++)
        {
            if (text[i] != 0x68 || memcmp(text + i + 1, &strVa, 4) != 0 || text[i + 5] != 0xE8)
                continue;
            int32_t rel;
            memcpy(&rel, text + i + 6, 4);
            uint8_t* fn = text + i + 10 + rel;
            if (fn < text || fn + 16 > text + textSize || fn[0] != 0x8B || fn[1] != 0x15)
                continue;
            uint32_t countVa;
            memcpy(&countVa, fn + 2, 4);
            // Sanity: Function_Add also pushes the array's address (for its realloc) early on.
            uint32_t arrayVa = countVa - 4;
            bool pushesArray = false;
            for (int k = 0; k < 0x40; k++)
                if (fn[k] == 0x68 && !memcmp(fn + k + 1, &arrayVa, 4))
                    pushesArray = true;
            if (!pushesArray)
                continue;
            kFunctions = reinterpret_cast<RFunction**>(arrayVa);
            kFunctionCount = reinterpret_cast<int*>(countVa);
            snprintf(why, whyLen, "Function_Add at %p, table at %08X, count at %08X", fn, arrayVa, countVa);
            return true;
        }
        snprintf(why, whyLen, "registration call not found");
        return false;
    }

    constexpr double kAll = -3.0;

    inline RValue Real(double v)
    {
        RValue r{};
        r.m_Real = v;
        r.m_Kind = VALUE_REAL;
        return r;
    }

    inline RValue Undefined()
    {
        RValue r{};
        r.m_Kind = VALUE_UNDEFINED;
        return r;
    }

    // String argument backed by storage the caller keeps alive for the duration of the call.
    // The huge refcount stops the runner from ever freeing it.
    inline RValue TempString(RefString& storage, const char* s)
    {
        storage.m_thing = s;
        storage.m_refCount = 0x10000000;
        storage.m_size = (int)strlen(s);
        RValue r{};
        r.m_String = &storage;
        r.m_Kind = VALUE_STRING;
        return r;
    }

    // String the runner may keep (e.g. stored into a variable): heap-allocated and never freed.
    inline RValue PersistentString(const std::string& s)
    {
        char* text = static_cast<char*>(HeapAlloc(GetProcessHeap(), 0, s.size() + 1));
        memcpy(text, s.c_str(), s.size() + 1);
        RefString* rs = static_cast<RefString*>(HeapAlloc(GetProcessHeap(), 0, sizeof(RefString)));
        rs->m_thing = text;
        rs->m_refCount = 0x10000000;
        rs->m_size = (int)s.size();
        RValue r{};
        r.m_String = rs;
        r.m_Kind = VALUE_STRING;
        return r;
    }

    inline int FunctionCount() { return *kFunctionCount; }

    inline TRoutine Find(const char* name)
    {
        RFunction* arr = *kFunctions;
        int count = *kFunctionCount;
        if (!arr || count <= 0)
            return nullptr;
        for (int i = 0; i < count; i++)
            if (strcmp(arr[i].f_name, name) == 0)
                return arr[i].f_routine;
        return nullptr;
    }

    // Built-ins we use. Resolved once the runner has registered all of its functions.
    struct Api
    {
        TRoutine variable_global_get = nullptr;
        TRoutine variable_global_set = nullptr;
        TRoutine variable_global_exists = nullptr;
        TRoutine variable_instance_get = nullptr;
        TRoutine variable_instance_set = nullptr;
        TRoutine instance_find = nullptr;
        TRoutine instance_number = nullptr;
        TRoutine instance_exists = nullptr;
        TRoutine instance_create_depth = nullptr;
        TRoutine instance_destroy = nullptr;
        TRoutine object_get_name = nullptr;
        TRoutine object_is_ancestor = nullptr;
        TRoutine asset_get_index = nullptr;
        TRoutine variable_instance_get_names = nullptr;
        TRoutine array_length_1d = nullptr;
        TRoutine array_get = nullptr;
        TRoutine ds_exists = nullptr;
        TRoutine ds_list_create = nullptr, ds_list_write = nullptr, ds_list_read = nullptr;
        TRoutine ds_map_create = nullptr, ds_map_write = nullptr, ds_map_read = nullptr;
        TRoutine ds_grid_create = nullptr, ds_grid_write = nullptr, ds_grid_read = nullptr;

        bool ResolveDeepCopy()
        {
            variable_instance_get_names = Find("variable_instance_get_names");
            array_length_1d = Find("array_length_1d");
            array_get = Find("array_get");
            ds_exists = Find("ds_exists");
            ds_list_create = Find("ds_list_create");
            ds_list_write = Find("ds_list_write");
            ds_list_read = Find("ds_list_read");
            ds_map_create = Find("ds_map_create");
            ds_map_write = Find("ds_map_write");
            ds_map_read = Find("ds_map_read");
            ds_grid_create = Find("ds_grid_create");
            ds_grid_write = Find("ds_grid_write");
            ds_grid_read = Find("ds_grid_read");
            return variable_instance_get_names && array_length_1d && array_get && ds_exists &&
                ds_list_create && ds_list_write && ds_list_read && ds_map_create && ds_map_write &&
                ds_map_read && ds_grid_create && ds_grid_write && ds_grid_read;
        }

        bool Resolve()
        {
            variable_global_get = Find("variable_global_get");
            variable_global_set = Find("variable_global_set");
            variable_global_exists = Find("variable_global_exists");
            variable_instance_get = Find("variable_instance_get");
            variable_instance_set = Find("variable_instance_set");
            instance_find = Find("instance_find");
            instance_number = Find("instance_number");
            instance_exists = Find("instance_exists");
            instance_create_depth = Find("instance_create_depth");
            instance_destroy = Find("instance_destroy");
            object_get_name = Find("object_get_name");
            object_is_ancestor = Find("object_is_ancestor");
            asset_get_index = Find("asset_get_index");
            return variable_global_get && variable_global_set && variable_global_exists &&
                variable_instance_get && variable_instance_set && instance_find && instance_number &&
                instance_exists && instance_create_depth && instance_destroy && object_get_name &&
                object_is_ancestor && asset_get_index;
        }
    };

    inline RValue Call(TRoutine f, int argc, RValue* args)
    {
        RValue r = Undefined();
        f(&r, nullptr, nullptr, argc, args);
        return r;
    }
}
