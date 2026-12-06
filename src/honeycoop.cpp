// HoneyCoop: network co-op for "Honey, I Joined a Cult" — one shared cult, two PCs.
// Loaded as a plain native DLL from mods\native\ (Aurie's mods\aurie\ path is unusable here).
// Host runs the simulation and streams state; the client mirrors it and sends its player's changes.
#include "net.hpp"
#include "gm.hpp"
#include <tlhelp32.h>
#include <csetjmp>
#include <cstdarg>
#include <cstdio>
#include <algorithm>
#include <fstream>
#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using gm::RValue;

namespace
{
    // ---------------------------------------------------------------- config / logging

    struct Config
    {
        bool isHost = true;
        std::string hostIp = "127.0.0.1";
        uint16_t port = 27777;
        bool clientFreeze = true;
        bool syncGlobals = true;
        bool syncInstances = true;
        bool clientDestroyExtra = true;
        bool autoSync = false;
        int varInstancesPerTick = 4;
        bool cursorNeedsFocus = true;
        double cursorDrawOffset = 0;
        std::string playerName;           // shown under this player's cursor on the other screen
        uint32_t cursorRgb = 0xFFFFFFFF;  // 0xRRGGBB; default: host orange, guest light blue
        int globalDsPerTick = 8;
        int globalsPerTick = 1500;
        int globalsIntervalMs = 100;
        int instancesIntervalMs = 250;
        std::vector<std::string> instanceParents;
        std::vector<std::string> globalExclude;
        std::string shareSave = "auto";
        std::string receiveSaveAs = "SaveGame5.sav";
    };

    Config g_cfg;
    std::string g_dir;
    HANDLE g_logFile = INVALID_HANDLE_VALUE;
    CRITICAL_SECTION g_logLock;

    void Log(const char* fmt, ...)
    {
        char buf[1024];
        SYSTEMTIME t;
        GetLocalTime(&t);
        int n = snprintf(buf, sizeof(buf), "[%02d:%02d:%02d.%03d] ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
        va_list ap;
        va_start(ap, fmt);
        n += vsnprintf(buf + n, sizeof(buf) - n, fmt, ap);
        va_end(ap);
        if (n > (int)sizeof(buf) - 1)
            n = sizeof(buf) - 1;
        EnterCriticalSection(&g_logLock);
        if (g_logFile != INVALID_HANDLE_VALUE)
        {
            DWORD w;
            WriteFile(g_logFile, buf, n, &w, nullptr);
        }
        LeaveCriticalSection(&g_logLock);
    }

    std::string Trim(std::string s)
    {
        while (!s.empty() && isspace((unsigned char)s.back())) s.pop_back();
        size_t i = 0;
        while (i < s.size() && isspace((unsigned char)s[i])) i++;
        return s.substr(i);
    }

    std::string Lower(std::string s)
    {
        for (auto& c : s) c = (char)tolower((unsigned char)c);
        return s;
    }

    std::vector<std::string> SplitList(const std::string& v)
    {
        std::vector<std::string> out;
        size_t start = 0;
        while (start <= v.size())
        {
            size_t comma = v.find(',', start);
            std::string item = Trim(v.substr(start, comma == std::string::npos ? std::string::npos : comma - start));
            if (!item.empty())
                out.push_back(item);
            if (comma == std::string::npos)
                break;
            start = comma + 1;
        }
        return out;
    }

    void LoadConfig()
    {
        // Every character (cultists, leader, visitors, special characters, corpses) descends from
        // obj_allNpcParent; everything placed in the world (furniture, beds, doors, decor, lights) from
        // obj_roomCollisionParent. (The obj_build*Parent objects are build-menu buttons, not placed things.)
        g_cfg.instanceParents = { "obj_allNpcParent", "obj_roomCollisionParent" };
        g_cfg.globalExclude = { "cam", "view", "mouse", "zoom", "gui", "menu", "hover", "select", "click",
            "button", "scroll", "drag", "key_", "gamespeed", "save", "load", "tooltip", "cursor", "window",
            "screen", "display", "fullscreen", "volume", "music", "sound", "audio", "language", "setting", "version",
            "spr_", "surf" }; // runtime sprites/surfaces (e.g. spr_pictureLeader) only exist in the process that made them

        std::ifstream f(g_dir + "honeycoop.ini");
        std::string line;
        while (std::getline(f, line))
        {
            line = Trim(line);
            if (line.empty() || line[0] == ';' || line[0] == '#' || line[0] == '[')
                continue;
            size_t eq = line.find('=');
            if (eq == std::string::npos)
                continue;
            std::string k = Lower(Trim(line.substr(0, eq))), v = Trim(line.substr(eq + 1));
            if (k == "role") g_cfg.isHost = Lower(v) != "client";
            else if (k == "host_ip") g_cfg.hostIp = v;
            else if (k == "port") g_cfg.port = (uint16_t)atoi(v.c_str());
            else if (k == "client_freeze") g_cfg.clientFreeze = atoi(v.c_str()) != 0;
            else if (k == "sync_globals") g_cfg.syncGlobals = atoi(v.c_str()) != 0;
            else if (k == "sync_instances") g_cfg.syncInstances = atoi(v.c_str()) != 0;
            else if (k == "client_destroy_extra") g_cfg.clientDestroyExtra = atoi(v.c_str()) != 0;
            else if (k == "auto_sync") g_cfg.autoSync = atoi(v.c_str()) != 0;
            else if (k == "var_instances_per_tick") g_cfg.varInstancesPerTick = std::max(1, atoi(v.c_str()));
            else if (k == "cursor_needs_focus") g_cfg.cursorNeedsFocus = atoi(v.c_str()) != 0;
            else if (k == "cursor_draw_offset") g_cfg.cursorDrawOffset = atof(v.c_str());
            else if (k == "player_name") g_cfg.playerName = v.substr(0, 40);
            else if (k == "cursor_color") g_cfg.cursorRgb = (uint32_t)strtoul(v.c_str(), nullptr, 16) & 0xFFFFFF;
            else if (k == "global_ds_per_tick") g_cfg.globalDsPerTick = std::max(1, atoi(v.c_str()));
            else if (k == "globals_per_tick") g_cfg.globalsPerTick = std::max(1, atoi(v.c_str()));
            else if (k == "globals_interval_ms") g_cfg.globalsIntervalMs = std::max(10, atoi(v.c_str()));
            else if (k == "instances_interval_ms") g_cfg.instancesIntervalMs = std::max(20, atoi(v.c_str()));
            else if (k == "instance_parents") g_cfg.instanceParents = SplitList(v);
            else if (k == "global_exclude") { g_cfg.globalExclude.clear(); for (auto& s : SplitList(v)) g_cfg.globalExclude.push_back(Lower(s)); }
            else if (k == "share_save") g_cfg.shareSave = v;
            else if (k == "receive_save_as") g_cfg.receiveSaveAs = v;
        }
    }

    std::string SaveDir()
    {
        char buf[MAX_PATH];
        DWORD n = GetEnvironmentVariableA("LOCALAPPDATA", buf, MAX_PATH);
        return std::string(buf, n) + "\\Honey_I_Joined_A_Cult\\";
    }

    // ---------------------------------------------------------------- state

    net::Link g_link;
    gm::Api g_api;
    bool g_apiReady = false;
    bool g_syncOn = false;
    DWORD g_mainTid = 0;
    HWND g_gameWnd = nullptr;
    std::string g_lastTitle;

    struct Value
    {
        bool valid = false;
        bool isStr = false;
        double num = 0;
        std::string str;
        bool operator==(const Value& o) const
        {
            return valid == o.valid && isStr == o.isStr && (isStr ? str == o.str : num == o.num);
        }
    };

    std::vector<std::string> g_globalNames;
    std::unordered_map<std::string, int> g_globalIndex;
    std::vector<Value> g_globalLast;   // last value sent (host) / last value known from host (client)
    std::vector<bool> g_globalSeeded;  // client: host has told us this global's value
    std::vector<bool> g_globalEngine;  // client: seen changing with nobody acting -> the engine's, never reported
    size_t g_globalCursor = 0;

    struct InstState
    {
        int32_t id;
        int32_t obj;
        double x, y, sprite, image, xscale, depth;
        bool buildable = false; // placed by the player (furniture, rooms, decor...) rather than an NPC
    };

    int g_timerObj = -1;        // obj_timer only exists while a save is loaded and running
    int g_loadObj = -1;         // cont_load exists while a save is being loaded
    int g_loaderParentObj = -1; // parent of every loader controller (cont_contLoad, cont_loadSavedCult...)
    bool g_peerInGame = false;  // host: the client reported a loaded save
    int g_reportedInGame = -1;  // client: last in-game state sent to the host
    bool g_saveReceived = false; // client: the host's save arrived (slot 5)

    std::vector<int> g_parentObjs;
    std::vector<bool> g_parentBuildable;
    std::unordered_map<int32_t, int32_t> g_hostToLocal;      // client only
    std::unordered_set<int32_t> g_mirrorCreated;             // client only
    std::unordered_set<int32_t> g_preexisting;               // client only
    bool g_firstSnapshotApplied = false;

    DWORD g_lastGlobalsTick = 0, g_lastInstancesTick = 0, g_lastStatusTick = 0;
    bool g_builtinVarsOk = true;
    int g_globalsSent = 0, g_globalsApplied = 0, g_instancesApplied = 0;

    // ---------------------------------------------------------------- GML helpers

    Value ReadGlobal(const std::string& name)
    {
        Value v;
        gm::RefString rs;
        RValue arg = gm::TempString(rs, name.c_str());
        RValue exists = gm::Call(g_api.variable_global_exists, 1, &arg);
        if (!exists.isNumber() || exists.asNumber() == 0.0)
            return v;
        RValue r = gm::Call(g_api.variable_global_get, 1, &arg);
        if (r.isNumber())
        {
            v.valid = true;
            v.num = r.asNumber();
        }
        else if (r.isString())
        {
            v.valid = true;
            v.isStr = true;
            v.str = r.asString();
        }
        return v;
    }

    void WriteGlobal(const std::string& name, const Value& v)
    {
        gm::RefString rs;
        RValue args[2];
        args[0] = gm::TempString(rs, name.c_str());
        args[1] = v.isStr ? gm::PersistentString(v.str) : gm::Real(v.num);
        gm::Call(g_api.variable_global_set, 2, args);
    }

    double InstGet(int32_t id, const char* var)
    {
        gm::RefString rs;
        RValue args[2] = { gm::Real(id), gm::TempString(rs, var) };
        RValue r = gm::Call(g_api.variable_instance_get, 2, args);
        if (!r.isNumber())
        {
            if (g_builtinVarsOk && !strcmp(var, "x"))
            {
                g_builtinVarsOk = false;
                Log("WARNING: variable_instance_get(id, \"x\") returned kind %u, built-in vars may be unsupported\n", r.kind());
            }
            return 0;
        }
        return r.asNumber();
    }

    void InstSet(int32_t id, const char* var, double value)
    {
        gm::RefString rs;
        RValue args[3] = { gm::Real(id), gm::TempString(rs, var), gm::Real(value) };
        gm::Call(g_api.variable_instance_set, 3, args);
    }

    bool InstExists(int32_t id)
    {
        RValue a = gm::Real(id);
        RValue r = gm::Call(g_api.instance_exists, 1, &a);
        return r.isNumber() && r.asNumber() != 0.0;
    }

    void InstDestroy(int32_t id)
    {
        RValue a = gm::Real(id);
        gm::Call(g_api.instance_destroy, 1, &a);
    }

    int32_t InstCreate(double x, double y, double depth, int32_t obj)
    {
        RValue args[4] = { gm::Real(x), gm::Real(y), gm::Real(depth), gm::Real(obj) };
        RValue r = gm::Call(g_api.instance_create_depth, 4, args);
        return r.isNumber() ? (int32_t)r.asNumber() : -1;
    }

    int AssetIndex(const std::string& name)
    {
        gm::RefString rs;
        RValue a = gm::TempString(rs, name.c_str());
        RValue r = gm::Call(g_api.asset_get_index, 1, &a);
        return r.isNumber() ? (int)r.asNumber() : -1;
    }

    int CountOf(int obj)
    {
        if (obj < 0)
            return 0;
        RValue a = gm::Real(obj);
        RValue n = gm::Call(g_api.instance_number, 1, &a);
        return n.isNumber() ? (int)n.asNumber() : 0;
    }

    // A save is loaded *and finished loading*: obj_timer exists, the loader (cont_load) is gone, and that
    // has held for a few seconds. Syncing during the load creates mirrors before the game's own globals
    // exist, which makes their Create events fail.
    bool InGame()
    {
        static DWORD stableSince = 0;
        bool now = CountOf(g_timerObj) > 0 && CountOf(g_loadObj) == 0 && CountOf(g_loaderParentObj) == 0;
        if (!now)
        {
            stableSince = 0;
            return false;
        }
        if (!stableSince)
            stableSince = GetTickCount();
        return GetTickCount() - stableSince >= 10000;
    }

    std::vector<InstState> CollectInstances()
    {
        std::vector<InstState> out;
        std::unordered_set<int32_t> seen;
        for (size_t pi = 0; pi < g_parentObjs.size(); pi++)
        {
            int parent = g_parentObjs[pi];
            RValue a = gm::Real(parent);
            RValue n = gm::Call(g_api.instance_number, 1, &a);
            int count = n.isNumber() ? (int)n.asNumber() : 0;
            for (int i = 0; i < count; i++)
            {
                RValue args[2] = { gm::Real(parent), gm::Real(i) };
                RValue r = gm::Call(g_api.instance_find, 2, args);
                if (!r.isNumber())
                    continue;
                int32_t id = (int32_t)r.asNumber();
                if (id < 0 || !seen.insert(id).second)
                    continue;
                InstState s;
                s.id = id;
                s.obj = (int32_t)InstGet(id, "object_index");
                s.x = InstGet(id, "x");
                s.y = InstGet(id, "y");
                s.sprite = InstGet(id, "sprite_index");
                s.image = InstGet(id, "image_index");
                s.xscale = InstGet(id, "image_xscale");
                s.depth = InstGet(id, "depth");
                s.buildable = g_parentBuildable[pi];
                out.push_back(s);
            }
        }
        return out;
    }

    // What the mod is doing right now, written to the log if the game crashes.
    char g_breadcrumb[256] = "idle";
    void Crumb(const char* fmt, ...)
    {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(g_breadcrumb, sizeof(g_breadcrumb), fmt, ap);
        va_end(ap);
    }

    LONG CALLBACK CrashLogger(PEXCEPTION_POINTERS info)
    {
        DWORD code = info->ExceptionRecord->ExceptionCode;
        if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_ILLEGAL_INSTRUCTION && code != EXCEPTION_STACK_OVERFLOW)
            return EXCEPTION_CONTINUE_SEARCH;
        static int logged = 0;
        if (logged++ < 5)
            Log("CRASH 0x%08lX at %p (thread %lu) while: %s\n", code, info->ExceptionRecord->ExceptionAddress,
                GetCurrentThreadId(), g_breadcrumb);
        return EXCEPTION_CONTINUE_SEARCH;
    }

    // Guard for the start-up probe only: GML calls made before the runner has created its global
    // object fault; an access violation inside the guard is turned into "not ready yet".
    jmp_buf g_guardJmp;
    volatile bool g_guardActive = false;
    volatile DWORD g_guardTid = 0;

    LONG CALLBACK GuardHandler(PEXCEPTION_POINTERS info)
    {
        if (g_guardActive && GetCurrentThreadId() == g_guardTid &&
            info->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION)
        {
            g_guardActive = false;
            longjmp(g_guardJmp, 1);
        }
        return EXCEPTION_CONTINUE_SEARCH;
    }

    bool GuardedGameReady()
    {
        static PVOID handler = nullptr;
        if (!handler)
            handler = AddVectoredExceptionHandler(1, GuardHandler);
        static bool ready;
        ready = false;
        g_guardTid = GetCurrentThreadId();
        if (setjmp(g_guardJmp) == 0)
        {
            g_guardActive = true;
            ready = ReadGlobal("day").valid;
            g_guardActive = false;
        }
        else
            Log("start probe faulted (runner not ready yet)\n");
        return ready;
    }

    // ---------------------------------------------------------------- globals sync

    int HandleType(const std::string& n);
    bool TranslateId(double& v, int dir);

    // Globals holding ds_list/ds_grid/... handles: the number is a per-process id, never data to copy.
    bool IsHandleName(const std::string& n)
    {
        static const char* camel[] = { "List", "Grid", "Map", "Queue", "Stack", "Buffer", "Surface", "Priority" };
        for (auto c : camel)
            if (n.find(c) != std::string::npos)
                return true;
        static const char* prefixes[] = { "list", "grid", "ds_", "surf", "buffer", "queue", "stack" };
        for (auto p : prefixes)
            if (n.compare(0, strlen(p), p) == 0)
                return true;
        return false;
    }

    // Globals the game's simulation controllers (obj_timer, cont_* Step/Alarm events) maintain — taken from
    // the bytecode (data\engine_globals.txt). The client's own copy of those controllers keeps running and
    // recomputes them from its partial view (e.g. "no lectern, sermon cost 99999"): never report them.
    std::unordered_set<std::string> g_presetEngine;

    void LoadEngineGlobals()
    {
        std::ifstream f(g_dir + "engine_globals.txt");
        std::string line;
        while (std::getline(f, line))
            if (!(line = Trim(line)).empty())
                g_presetEngine.insert(line);
        Log("engine globals (never reported by the client): %zu\n", g_presetEngine.size());
    }

    void LoadGlobalNames()
    {
        std::ifstream f(g_dir + "globals.txt");
        std::string line;
        while (std::getline(f, line))
        {
            line = Trim(line);
            if (line.empty())
                continue;
            std::string low = Lower(line);
            bool excluded = false;
            for (auto& ex : g_cfg.globalExclude)
                if (low.find(ex) != std::string::npos) { excluded = true; break; }
            if (excluded || IsHandleName(line) || HandleType(line) != 0)
                continue;
            g_globalIndex[line] = (int)g_globalNames.size();
            g_globalNames.push_back(line);
        }
        g_globalLast.assign(g_globalNames.size(), Value{});
        g_globalSeeded.assign(g_globalNames.size(), false);
        g_globalEngine.assign(g_globalNames.size(), false);
        Log("globals: %zu synced names loaded from globals.txt\n", g_globalNames.size());
    }

    void WriteValue(net::Writer& w, const std::string& name, const Value& v)
    {
        w.str(name);
        w.u8(v.isStr ? 1 : 0);
        if (v.isStr) w.str(v.str); else w.f64(v.num);
    }

    // Host: send globals whose value changed since last sent (round robin, a slice per tick).
    void ScanGlobals()
    {
        if (g_globalNames.empty())
            return;
        net::Writer w;
        uint32_t count = 0;
        w.u32(0);
        size_t n = std::min<size_t>(g_cfg.globalsPerTick, g_globalNames.size());
        for (size_t k = 0; k < n; k++)
        {
            size_t i = g_globalCursor;
            g_globalCursor = (g_globalCursor + 1) % g_globalNames.size();
            Value v = ReadGlobal(g_globalNames[i]);
            if (!v.valid || v == g_globalLast[i])
                continue;
            g_globalLast[i] = v;
            WriteValue(w, g_globalNames[i], v);
            count++;
        }
        if (!count)
            return;
        memcpy(w.buf.data(), &count, 4);
        g_link.Send(net::MSG_GLOBALS, w.buf);
        g_globalsSent += count;
    }

    void ApplyGlobals(const std::vector<uint8_t>& data)
    {
        net::Reader r(data);
        uint32_t count = r.u32();
        for (uint32_t k = 0; k < count && r.ok(); k++)
        {
            std::string name = r.str();
            Value v;
            v.valid = true;
            v.isStr = r.u8() != 0;
            if (v.isStr) v.str = r.str(); else v.num = r.f64();
            if (!r.ok())
                break;
            auto it = g_globalIndex.find(name);
            if (it == g_globalIndex.end())
                continue;
            if (!g_cfg.isHost && !v.isStr)
                TranslateId(v.num, +1);
            WriteGlobal(name, v);
            g_globalLast[it->second] = v;
            g_globalSeeded[it->second] = true;
            g_globalsApplied++;
        }
    }

    // ---------------------------------------------------------------- handle types (from the game's bytecode)

    enum VarType : uint8_t { VT_REAL = 0, VT_STRING = 1, VT_LIST = 2, VT_MAP = 3, VT_GRID = 4 };
    enum DsType { DS_MAP = 1, DS_LIST = 2, DS_GRID = 5 };
    bool g_deepCopyOk = false;

    // name -> handle type, inferred offline from the game's own bytecode (tools\handle_types.py).
    // 0 = not a handle; DS_LIST/DS_MAP/DS_GRID = copy contents; -1 = other handle (particles, paths,
    // surfaces, queues...): never copied, each side keeps the one its own code made.
    std::unordered_map<std::string, int> g_handleTypes;

    struct GlobalDs
    {
        std::string name;
        int type = 0;
        size_t lastHash = 0;
        size_t lastLen = 0;
        bool seeded = false;
        bool engine = false; // client: changes with nobody acting -> never reported
        std::string sentBase; // last contents sent to the peer (deltas are made against it)
        std::string recvBase; // last contents received from the peer, before id translation
    };
    std::vector<GlobalDs> g_globalDs;
    std::unordered_map<std::string, size_t> g_globalDsIndex;
    size_t g_globalDsCursor = 0;

    bool Excluded(const std::string& name)
    {
        std::string low = Lower(name);
        for (auto& ex : g_cfg.globalExclude)
            if (low.find(ex) != std::string::npos)
                return true;
        return false;
    }

    void LoadHandleTypes()
    {
        std::ifstream f(g_dir + "handles.txt");
        std::string line;
        while (std::getline(f, line))
        {
            size_t t1 = line.find('\t');
            if (t1 == std::string::npos)
                continue;
            size_t t2 = line.find('\t', t1 + 1);
            std::string name = line.substr(0, t1), type = line.substr(t1 + 1, t2 - t1 - 1);
            std::string scope = t2 == std::string::npos ? "" : Trim(line.substr(t2 + 1));
            int code = type == "list" ? DS_LIST : type == "map" ? DS_MAP : type == "grid" ? DS_GRID : -1;
            auto it = g_handleTypes.find(name);
            if (it == g_handleTypes.end() || it->second == -1)
                g_handleTypes[name] = code;
            if (scope == "global" && code > 0 && !Excluded(name) && !g_globalDsIndex.count(name))
            {
                g_globalDsIndex[name] = g_globalDs.size();
                GlobalDs gd;
                gd.name = name;
                gd.type = code;
                g_globalDs.push_back(gd);
            }
        }
        Log("handle types: %zu variables, %zu global ds structures to sync\n", g_handleTypes.size(), g_globalDs.size());
    }

    int HandleType(const std::string& n)
    {
        auto it = g_handleTypes.find(n);
        return it == g_handleTypes.end() ? 0 : it->second;
    }

    bool DsExists(double id, int type)
    {
        if (id < 0 || id != (double)(int64_t)id)
            return false;
        RValue args[2] = { gm::Real(id), gm::Real(type) };
        RValue r = gm::Call(g_api.ds_exists, 2, args);
        return r.isNumber() && r.asNumber() != 0.0;
    }

    std::string DsWrite(double id, int type)
    {
        RValue a = gm::Real(id);
        gm::TRoutine f = type == DS_LIST ? g_api.ds_list_write : type == DS_MAP ? g_api.ds_map_write : g_api.ds_grid_write;
        RValue r = gm::Call(f, 1, &a);
        return r.isString() ? r.asString() : std::string();
    }

    void DsRead(double id, int type, const std::string& data)
    {
        RValue args[2] = { gm::Real(id), gm::PersistentString(data) };
        gm::Call(type == DS_LIST ? g_api.ds_list_read : type == DS_MAP ? g_api.ds_map_read : g_api.ds_grid_read, 2, args);
    }

    double DsCreate(int type)
    {
        RValue id;
        if (type == DS_LIST) id = gm::Call(g_api.ds_list_create, 0, nullptr);
        else if (type == DS_MAP) id = gm::Call(g_api.ds_map_create, 0, nullptr);
        else
        {
            RValue wh[2] = { gm::Real(1), gm::Real(1) };
            id = gm::Call(g_api.ds_grid_create, 2, wh);
        }
        return id.isNumber() ? id.asNumber() : -1;
    }

    // ---------------------------------------------------------------- instance-id translation (client only)

    std::unordered_map<int32_t, int32_t> g_localToHost;

    void MapSet(int32_t host, int32_t local)
    {
        auto old = g_hostToLocal.find(host);
        if (old != g_hostToLocal.end())
            g_localToHost.erase(old->second);
        g_hostToLocal[host] = local;
        g_localToHost[local] = host;
    }

    // dir +1: host id -> our id. dir -1: our id -> host id.
    bool TranslateId(double& v, int dir)
    {
        if (v < 100000 || v >= 10000000 || v != (double)(int64_t)v)
            return false;
        auto& m = dir > 0 ? g_hostToLocal : g_localToHost;
        auto it = m.find((int32_t)v);
        if (it == m.end() || it->first == it->second)
            return false;
        v = it->second;
        return true;
    }

    int HexDigit(char c)
    {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        return -1;
    }

    // Rewrites instance ids inside a ds_*_write blob. The blob is only touched if it parses exactly
    // (header, element count, every element) — anything unexpected leaves it as is.
    bool TranslateBlob(int type, std::string& hex, int dir)
    {
        if ((dir > 0 ? g_hostToLocal : g_localToHost).empty() || hex.size() % 2)
            return false;
        size_t n = hex.size() / 2;
        std::vector<uint8_t> b(n);
        for (size_t i = 0; i < n; i++)
        {
            int hi = HexDigit(hex[2 * i]), lo = HexDigit(hex[2 * i + 1]);
            if (hi < 0 || lo < 0)
                return false;
            b[i] = (uint8_t)(hi << 4 | lo);
        }
        size_t p = 4;
        auto rd32 = [&](int32_t& v) { if (p + 4 > n) return false; memcpy(&v, &b[p], 4); p += 4; return true; };
        int64_t elems = 0;
        int32_t a = 0, c = 0;
        if (type == DS_GRID)
        {
            if (!rd32(a) || !rd32(c) || a < 0 || c < 0) return false;
            elems = (int64_t)a * c;
        }
        else
        {
            if (!rd32(a) || a < 0) return false;
            elems = type == DS_MAP ? 2LL * a : a;
        }
        std::vector<size_t> reals;
        for (int64_t e = 0; e < elems; e++)
        {
            int32_t kind;
            if (!rd32(kind)) return false;
            switch (kind)
            {
            case 0: if (p + 8 > n) return false; reals.push_back(p); p += 8; break;
            case 1: { int32_t len; if (!rd32(len) || len < 0 || p + len > n) return false; p += len; break; }
            case 5: break;
            case 7: if (p + 4 > n) return false; p += 4; break;
            case 10: case 13: if (p + 8 > n) return false; p += 8; break;
            default: return false;
            }
        }
        if (p != n)
        {
            static int warned = 0;
            if (warned++ < 5)
                Log("blob layout not recognised (type %d, %zu bytes, parsed %zu) - ids inside not translated\n", type, n, p);
            return false;
        }
        bool changed = false;
        for (size_t pos : reals)
        {
            double d;
            memcpy(&d, &b[pos], 8);
            if (TranslateId(d, dir))
            {
                memcpy(&b[pos], &d, 8);
                changed = true;
            }
        }
        if (!changed)
            return false;
        static const char* digits = "0123456789ABCDEF";
        for (size_t i = 0; i < n; i++)
        {
            hex[2 * i] = digits[b[i] >> 4];
            hex[2 * i + 1] = digits[b[i] & 15];
        }
        return true;
    }

    // ---------------------------------------------------------------- instance variables

    struct VarEntry
    {
        std::string name;
        uint8_t type = VT_REAL;
        double num = 0;
        std::string str; // string value or ds blob
    };

    bool InstanceVarExcluded(const std::string& name)
    {
        std::string low = Lower(name);
        static const char* per_player[] = { "mouse", "hover", "click", "select", "tooltip", "cursor" };
        for (auto s : per_player)
            if (low.find(s) != std::string::npos)
                return true;
        return false;
    }

    // Every user variable of one instance; ds_list/map/grid contents serialized, other handles skipped.
    std::vector<VarEntry> DumpVars(int32_t id)
    {
        std::vector<VarEntry> out;
        Crumb("DumpVars #%d get_names", id);
        RValue a = gm::Real(id);
        RValue names = gm::Call(g_api.variable_instance_get_names, 1, &a);
        RValue lenR = gm::Call(g_api.array_length_1d, 1, &names);
        int len = lenR.isNumber() ? (int)lenR.asNumber() : 0;
        out.reserve(len);
        for (int i = 0; i < len; i++)
        {
            RValue args[2] = { names, gm::Real(i) };
            RValue nameR = gm::Call(g_api.array_get, 2, args);
            if (!nameR.isString())
                continue;
            VarEntry e;
            e.name = nameR.asString();
            if (InstanceVarExcluded(e.name))
                continue;
            Crumb("DumpVars #%d var %s", id, e.name.c_str());
            gm::RefString rs;
            RValue gargs[2] = { gm::Real(id), gm::TempString(rs, e.name.c_str()) };
            RValue v = gm::Call(g_api.variable_instance_get, 2, gargs);
            int handle = HandleType(e.name);
            if (v.isString())
            {
                e.type = VT_STRING;
                e.str = v.asString();
            }
            else if (v.isNumber())
            {
                e.num = v.asNumber();
                if (handle == -1)
                    continue;
                if (handle)
                {
                    if (!DsExists(e.num, handle))
                        continue;
                    e.type = handle == DS_LIST ? VT_LIST : handle == DS_MAP ? VT_MAP : VT_GRID;
                    e.str = DsWrite(e.num, handle);
                }
            }
            else
                continue; // arrays/structs: not supported yet
            out.push_back(std::move(e));
        }
        return out;
    }

    void WriteEntries(net::Writer& w, const std::vector<VarEntry>& es)
    {
        w.u32((uint32_t)es.size());
        for (auto& e : es)
        {
            w.str(e.name);
            w.u8(e.type);
            if (e.type == VT_REAL) w.f64(e.num); else w.str(e.str);
        }
    }

    bool ReadEntries(net::Reader& r, std::vector<VarEntry>& es)
    {
        uint32_t n = r.u32();
        for (uint32_t k = 0; k < n && r.ok(); k++)
        {
            VarEntry e;
            e.name = r.str();
            e.type = r.u8();
            if (e.type == VT_REAL) e.num = r.f64(); else e.str = r.str();
            if (r.ok())
                es.push_back(std::move(e));
        }
        return r.ok();
    }

    int DsTypeOf(uint8_t vt) { return vt == VT_LIST ? DS_LIST : vt == VT_MAP ? DS_MAP : DS_GRID; }

    void TranslateEntries(std::vector<VarEntry>& es, int dir)
    {
        for (auto& e : es)
        {
            if (e.type == VT_REAL) TranslateId(e.num, dir);
            else if (e.type != VT_STRING) TranslateBlob(DsTypeOf(e.type), e.str, dir);
        }
    }

    // Sets variables on one of our instances. ds contents go into the structure the instance already
    // has (made by its own Create event: right type, no leak); one is created only if it has none.
    int ApplyEntries(int32_t local, const std::vector<VarEntry>& es)
    {
        int structs = 0;
        for (auto& e : es)
        {
            Crumb("ApplyEntries #%d var %s type %d", local, e.name.c_str(), e.type);
            gm::RefString rs;
            RValue args[3] = { gm::Real(local), gm::TempString(rs, e.name.c_str()), gm::Undefined() };
            if (e.type == VT_REAL)
                args[2] = gm::Real(e.num);
            else if (e.type == VT_STRING)
                args[2] = gm::PersistentString(e.str);
            else
            {
                int type = DsTypeOf(e.type);
                RValue cur = gm::Call(g_api.variable_instance_get, 2, args);
                structs++;
                if (cur.isNumber() && DsExists(cur.asNumber(), type))
                {
                    DsRead(cur.asNumber(), type, e.str);
                    continue;
                }
                double id = DsCreate(type);
                if (id < 0)
                    continue;
                DsRead(id, type, e.str);
                args[2] = gm::Real(id);
            }
            gm::Call(g_api.variable_instance_set, 3, args);
        }
        return structs;
    }

    // ---------------------------------------------------------------- full copies (host -> client)

    void SendInstanceFull(int32_t id)
    {
        if (!InstExists(id))
            return;
        net::Writer w;
        w.i32(id);
        w.i32((int32_t)InstGet(id, "object_index"));
        w.f64(InstGet(id, "x"));
        w.f64(InstGet(id, "y"));
        w.f64(InstGet(id, "depth"));
        WriteEntries(w, DumpVars(id));
        g_link.Send(net::MSG_INST_FULL, w.buf);
    }

    std::unordered_map<int32_t, DWORD> g_pendingFull; // client: host id -> when requested

    // Client: last value of each instance variable as the host sent it (by our instance id), and variable
    // names seen changing with nobody acting (the client's own engine) — those are never reported.
    std::unordered_map<int32_t, std::unordered_map<std::string, std::string>> g_clientVarKnown;
    std::unordered_set<std::string> g_engineVarNames;
    std::unordered_set<int32_t> g_npcLocals; // our ids of mapped characters
    bool IsProtectedLookVar(int32_t local, const std::string& name);
    void StripProtectedLook(int32_t local, std::vector<VarEntry>& es);
    DWORD g_syncStartedAt = 0;
    void RememberClientVars(int32_t local, const std::vector<VarEntry>& es);

    // Client: create the mirror of a host instance with all its variables set before any of its events run.
    void ApplyInstanceFull(const std::vector<uint8_t>& data)
    {
        net::Reader r(data);
        int32_t hostId = r.i32(), obj = r.i32();
        double x = r.f64(), y = r.f64(), depth = r.f64();
        std::vector<VarEntry> es;
        if (!r.ok() || !ReadEntries(r, es))
            return;
        g_pendingFull.erase(hostId);
        auto it = g_hostToLocal.find(hostId);
        if (it != g_hostToLocal.end() && InstExists(it->second))
            return;
        int32_t local = InstCreate(x, y, depth, obj);
        if (local < 0)
            return;
        TranslateEntries(es, +1);
        int structs = ApplyEntries(local, es);
        RememberClientVars(local, es);
        MapSet(hostId, local);
        g_mirrorCreated.insert(local);
        Log("instances: created mirror of host #%d (obj %d) as #%d with %zu vars (%d ds structures)\n",
            hostId, obj, local, es.size(), structs);
    }

    // ---------------------------------------------------------------- continuous variable diffs (host -> client)

    std::unordered_map<int32_t, std::unordered_map<std::string, std::string>> g_varCache; // host: last sent
    size_t g_varCursor = 0;
    int g_varUpdatesSent = 0, g_varUpdatesApplied = 0;

    std::string EntryKey(const VarEntry& e)
    {
        std::string k(1, (char)e.type);
        if (e.type == VT_REAL) k.append(reinterpret_cast<const char*>(&e.num), 8);
        else k += e.str;
        return k;
    }

    void RememberClientVars(int32_t local, const std::vector<VarEntry>& es)
    {
        auto& known = g_clientVarKnown[local];
        for (auto& e : es)
            known[e.name] = EntryKey(e);
    }

    // Client: compare one of our mapped instances with what the host last told us. Returns the variables
    // that differ and aren't engine-owned, and records the new values as known.
    std::vector<VarEntry> ClientChangedVars(int32_t local)
    {
        std::vector<VarEntry> changed;
        auto kit = g_clientVarKnown.find(local);
        if (kit == g_clientVarKnown.end() || !InstExists(local))
            return changed;
        for (auto& e : DumpVars(local))
        {
            if (g_engineVarNames.count(e.name) || IsProtectedLookVar(local, e.name))
                continue;
            auto k = kit->second.find(e.name);
            if (k == kit->second.end())
                continue; // no baseline from the host yet
            std::string key = EntryKey(e);
            if (k->second == key)
                continue;
            k->second = std::move(key);
            changed.push_back(std::move(e));
        }
        return changed;
    }

    // Host: the client player changed these variables on one of our instances.
    void ApplyClientInstanceVars(const std::vector<uint8_t>& data)
    {
        net::Reader r(data);
        int32_t id = r.i32();
        std::vector<VarEntry> es;
        if (!r.ok() || !ReadEntries(r, es) || !InstExists(id))
            return;
        ApplyEntries(id, es);
        auto& cache = g_varCache[id];
        std::string names;
        for (auto& e : es)
        {
            cache[e.name] = EntryKey(e); // already on the client: don't echo it back
            if (names.size() < 300)
                names += (names.empty() ? "" : ", ") + e.name;
        }
        Log("client action on #%d: %zu vars (%s)\n", id, es.size(), names.c_str());
    }

    void SendVarDiffs(const std::vector<InstState>& list)
    {
        if (list.empty())
            return;
        // Characters change all the time, furniture rarely: check `varInstancesPerTick` characters and one
        // placed object per tick, each list round robin.
        std::vector<int32_t> npcs, things;
        for (auto& s : list)
            (s.buildable ? things : npcs).push_back(s.id);
        static size_t thingCursor = 0;
        std::vector<int32_t> batch;
        for (int k = 0; k < g_cfg.varInstancesPerTick && !npcs.empty() && k < (int)npcs.size(); k++)
            batch.push_back(npcs[g_varCursor++ % npcs.size()]);
        if (!things.empty())
            batch.push_back(things[thingCursor++ % things.size()]);
        for (int32_t id : batch)
        {
            auto& cache = g_varCache[id];
            std::vector<VarEntry> changed;
            for (auto& e : DumpVars(id))
            {
                std::string key = EntryKey(e);
                auto c = cache.find(e.name);
                if (c != cache.end() && c->second == key)
                    continue;
                cache[e.name] = std::move(key);
                changed.push_back(std::move(e));
            }
            if (changed.empty())
                continue;
            net::Writer w;
            w.i32(id);
            WriteEntries(w, changed);
            g_link.Send(net::MSG_INST_VARS, w.buf);
            g_varUpdatesSent += (int)changed.size();
        }
        if (g_varCache.size() > list.size() * 2)
        {
            std::unordered_set<int32_t> live;
            for (auto& s : list) live.insert(s.id);
            for (auto it = g_varCache.begin(); it != g_varCache.end();)
                it = live.count(it->first) ? std::next(it) : g_varCache.erase(it);
        }
    }

    void ApplyVarDiffs(const std::vector<uint8_t>& data)
    {
        net::Reader r(data);
        int32_t hostId = r.i32();
        std::vector<VarEntry> es;
        if (!r.ok() || !ReadEntries(r, es))
            return;
        auto it = g_hostToLocal.find(hostId);
        if (it == g_hostToLocal.end() || !InstExists(it->second))
            return;
        TranslateEntries(es, +1);
        StripProtectedLook(it->second, es);
        ApplyEntries(it->second, es);
        RememberClientVars(it->second, es);
        g_varUpdatesApplied += (int)es.size();
    }

    // ---------------------------------------------------------------- things the client player builds

    std::unordered_set<int32_t> g_clientCreatePending; // client: our ids sent to the host, awaiting its id

    void SendClientCreate(int32_t local)
    {
        net::Writer w;
        w.i32(local);
        w.i32((int32_t)InstGet(local, "object_index"));
        w.f64(InstGet(local, "x"));
        w.f64(InstGet(local, "y"));
        w.f64(InstGet(local, "depth"));
        std::vector<VarEntry> es = DumpVars(local);
        TranslateEntries(es, -1);
        WriteEntries(w, es);
        g_link.Send(net::MSG_CLIENT_CREATE, w.buf);
        g_clientCreatePending.insert(local);
        Log("client build: sent our #%d (obj %d) to the host\n", local, (int32_t)InstGet(local, "object_index"));
    }

    // Host: the client player built something — make it real here and tell the client our id for it.
    void ApplyClientCreate(const std::vector<uint8_t>& data)
    {
        net::Reader r(data);
        int32_t clientId = r.i32(), obj = r.i32();
        double x = r.f64(), y = r.f64(), depth = r.f64();
        std::vector<VarEntry> es;
        if (!r.ok() || !ReadEntries(r, es))
            return;
        int32_t id = InstCreate(x, y, depth, obj);
        if (id < 0)
            return;
        InstSet(id, "x", x);
        InstSet(id, "y", y);
        ApplyEntries(id, es);
        net::Writer w;
        w.i32(clientId);
        w.i32(id);
        g_link.Send(net::MSG_CREATE_ACK, w.buf);
        Log("client build: created client's #%d (obj %d) here as #%d\n", clientId, obj, id);
    }

    void ApplyCreateAck(const std::vector<uint8_t>& data)
    {
        net::Reader r(data);
        int32_t clientId = r.i32(), hostId = r.i32();
        if (!r.ok())
            return;
        g_clientCreatePending.erase(clientId);
        MapSet(hostId, clientId);
        Log("client build: host confirmed our #%d as its #%d\n", clientId, hostId);
    }

    // ---------------------------------------------------------------- global ds contents (both ways)

    int g_dsSent = 0, g_dsApplied = 0;

    uint32_t Fnv(const std::string& s)
    {
        uint32_t h = 2166136261u;
        for (unsigned char c : s) { h ^= c; h *= 16777619u; }
        return h;
    }

    // One structure as a change against what this side sent last; the peer keeps the same base, so a
    // 3.7 MB grid with a few changed cells costs a few hundred bytes. Modes: 0 whole, 1 changed 64-char
    // chunks (same size), 2 one changed span (size changed).
    void WriteDsDelta(net::Writer& w, GlobalDs& gd, const std::string& blob)
    {
        w.str(gd.name);
        const std::string& base = gd.sentBase;
        const size_t C = 64;
        if (!base.empty() && base.size() == blob.size())
        {
            std::vector<uint32_t> idx;
            for (size_t i = 0; i < blob.size(); i += C)
                if (memcmp(base.data() + i, blob.data() + i, std::min(C, blob.size() - i)) != 0)
                    idx.push_back((uint32_t)(i / C));
            if (idx.size() * C < blob.size() / 2)
            {
                w.u8(1);
                w.u32(Fnv(base));
                w.u32((uint32_t)idx.size());
                for (uint32_t k : idx)
                {
                    w.u32(k);
                    w.str(blob.substr((size_t)k * C, std::min(C, blob.size() - (size_t)k * C)));
                }
                gd.sentBase = blob;
                return;
            }
        }
        else if (!base.empty())
        {
            size_t mx = std::min(base.size(), blob.size()), p = 0, sfx = 0;
            while (p < mx && base[p] == blob[p]) p++;
            while (sfx < mx - p && base[base.size() - 1 - sfx] == blob[blob.size() - 1 - sfx]) sfx++;
            size_t mid = blob.size() - p - sfx;
            if (mid < blob.size() / 2)
            {
                w.u8(2);
                w.u32(Fnv(base));
                w.u32((uint32_t)p);
                w.u32((uint32_t)sfx);
                w.str(blob.substr(p, mid));
                gd.sentBase = blob;
                return;
            }
        }
        w.u8(0);
        w.str(blob);
        gd.sentBase = blob;
    }

    // 1 = ok (out = full contents, base updated), 0 = our base doesn't match (ask for it whole), -1 = bad data.
    int ReadDsDelta(net::Reader& r, std::string& base, std::string& out)
    {
        uint8_t mode = r.u8();
        if (mode == 0)
        {
            out = r.str();
            if (!r.ok()) return -1;
            base = out;
            return 1;
        }
        uint32_t h = r.u32();
        bool match = Fnv(base) == h;
        if (mode == 1)
        {
            const size_t C = 64;
            uint32_t n = r.u32();
            out = base;
            for (uint32_t i = 0; i < n && r.ok(); i++)
            {
                uint32_t k = r.u32();
                std::string chunk = r.str();
                size_t at = (size_t)k * C;
                if (match && at + chunk.size() <= out.size())
                    memcpy(&out[at], chunk.data(), chunk.size());
                else
                    match = false;
            }
        }
        else if (mode == 2)
        {
            uint32_t p = r.u32(), sfx = r.u32();
            std::string mid = r.str();
            if (match && (size_t)p + sfx <= base.size())
                out = base.substr(0, p) + mid + base.substr(base.size() - sfx);
            else
                match = false;
        }
        else
            return -1;
        if (!r.ok()) return -1;
        if (!match) return 0;
        base = out;
        return 1;
    }

    // Host: send global ds structures whose contents changed (round robin, a slice per tick).
    void ScanGlobalDs()
    {
        if (g_globalDs.empty())
            return;
        net::Writer w;
        w.u32(0);
        uint32_t count = 0;
        size_t n = std::min<size_t>(g_cfg.globalDsPerTick, g_globalDs.size());
        for (size_t k = 0; k < n; k++)
        {
            GlobalDs& gd = g_globalDs[g_globalDsCursor];
            g_globalDsCursor = (g_globalDsCursor + 1) % g_globalDs.size();
            Crumb("ScanGlobalDs %s", gd.name.c_str());
            Value v = ReadGlobal(gd.name);
            if (!v.valid || v.isStr || !DsExists(v.num, gd.type))
                continue;
            std::string blob = DsWrite(v.num, gd.type);
            size_t h = std::hash<std::string>()(blob);
            if (h == gd.lastHash && blob.size() == gd.lastLen)
                continue;
            gd.lastHash = h;
            gd.lastLen = blob.size();
            if (blob.size() > (8u << 20))
            {
                Log("global ds %s too big to sync (%zu bytes)\n", gd.name.c_str(), blob.size());
                continue;
            }
            WriteDsDelta(w, gd, blob);
            count++;
        }
        if (!count)
            return;
        memcpy(w.buf.data(), &count, 4);
        g_link.Send(net::MSG_DS_DELTA, w.buf);
        g_dsSent += count;
    }

    // ---------------------------------------------------------------- client player actions
    //
    // The client's own engine keeps changing state (its alarms, the Create events of mirrored instances...),
    // none of which may be sent to the host. So the client only reports what changed *around a player
    // action*: snapshot when a mouse button goes down, compare shortly after it comes back up.

    // After a player action: compare every non-engine global / global ds with its last known value,
    // spread over several frames so the game doesn't hitch. Last known values stay current without a
    // snapshot: host updates set them, and anything that changes on its own is engine state (skipped).
    struct ActionScan
    {
        bool active = false;
        size_t gi = 0, di = 0, ii = 0;
        net::Writer gw, dw;
        uint32_t gcount = 0, dcount = 0;
        std::vector<std::pair<int32_t, int32_t>> insts; // (host id, our id)
    } g_scan;

    void ClientStartActionScan()
    {
        g_scan = ActionScan{};
        g_scan.active = true;
        g_scan.gw.u32(0);
        g_scan.dw.u32(0);
        // Player actions on things show up in globals / global grids and new instances; per-instance
        // variables are only compared for characters (comparing ~2000 objects per click would be far too slow),
        // and only once the first seconds of background learning have sorted out their animation/AI variables.
        if (GetTickCount() - g_syncStartedAt < 20000)
            return;
        for (auto& m : g_hostToLocal)
            if (g_npcLocals.count(m.second))
                g_scan.insts.push_back(m);
    }

    void ClientStepActionScan()
    {
        size_t gEnd = std::min(g_scan.gi + 2500, g_globalNames.size());
        for (; g_scan.gi < gEnd; g_scan.gi++)
        {
            size_t i = g_scan.gi;
            if (!g_globalSeeded[i] || g_globalEngine[i])
                continue;
            Value v = ReadGlobal(g_globalNames[i]);
            if (!v.valid || v == g_globalLast[i])
                continue;
            g_globalLast[i] = v;
            Value out = v;
            if (!out.isStr)
                TranslateId(out.num, -1);
            WriteValue(g_scan.gw, g_globalNames[i], out);
            g_scan.gcount++;
            if (v.isStr) Log("client action: %s = \"%s\"\n", g_globalNames[i].c_str(), v.str.c_str());
            else Log("client action: %s = %g\n", g_globalNames[i].c_str(), v.num);
        }
        size_t dEnd = std::min(g_scan.di + 150, g_globalDs.size());
        for (; g_scan.di < dEnd; g_scan.di++)
        {
            GlobalDs& gd = g_globalDs[g_scan.di];
            if (!gd.seeded || gd.engine)
                continue;
            Value v = ReadGlobal(gd.name);
            if (!v.valid || v.isStr || !DsExists(v.num, gd.type))
                continue;
            std::string blob = DsWrite(v.num, gd.type);
            size_t h = std::hash<std::string>()(blob);
            if (h == gd.lastHash && blob.size() == gd.lastLen)
                continue;
            gd.lastHash = h;
            gd.lastLen = blob.size();
            TranslateBlob(gd.type, blob, -1);
            size_t before = g_scan.dw.buf.size();
            WriteDsDelta(g_scan.dw, gd, blob);
            g_scan.dcount++;
            Log("client action: global ds %s (%zu bytes, sent %zu)\n", gd.name.c_str(), blob.size(),
                g_scan.dw.buf.size() - before);
        }
        size_t iEnd = std::min(g_scan.ii + 4, g_scan.insts.size());
        for (; g_scan.ii < iEnd; g_scan.ii++)
        {
            auto [hostId, local] = g_scan.insts[g_scan.ii];
            std::vector<VarEntry> changed = ClientChangedVars(local);
            if (changed.empty())
                continue;
            std::string names;
            for (auto& e : changed)
                if (names.size() < 300)
                    names += (names.empty() ? "" : ", ") + e.name;
            Log("client action on host #%d: %zu vars (%s)\n", hostId, changed.size(), names.c_str());
            TranslateEntries(changed, -1);
            net::Writer w;
            w.i32(hostId);
            WriteEntries(w, changed);
            g_link.Send(net::MSG_CLIENT_INST_VARS, w.buf);
        }
        if (g_scan.gi < g_globalNames.size() || g_scan.di < g_globalDs.size() || g_scan.ii < g_scan.insts.size())
            return;
        if (g_scan.gcount)
        {
            memcpy(g_scan.gw.buf.data(), &g_scan.gcount, 4);
            g_link.Send(net::MSG_CLIENT_GLOBALS, g_scan.gw.buf);
            g_globalsSent += g_scan.gcount;
        }
        if (g_scan.dcount)
        {
            memcpy(g_scan.dw.buf.data(), &g_scan.dcount, 4);
            g_link.Send(net::MSG_DS_DELTA, g_scan.dw.buf);
            g_dsSent += g_scan.dcount;
        }
        g_scan.active = false;
    }

    // Background, while the player isn't acting: whatever changes locally (and didn't come from the host)
    // is the client's own engine at work. Those globals/structures are never reported afterwards.
    void ClientLearnEngine()
    {
        static int learned = 0;
        size_t n = std::min<size_t>(g_cfg.globalsPerTick, g_globalNames.size());
        for (size_t k = 0; k < n && !g_globalNames.empty(); k++)
        {
            size_t i = g_globalCursor;
            g_globalCursor = (g_globalCursor + 1) % g_globalNames.size();
            if (!g_globalSeeded[i] || g_globalEngine[i])
                continue;
            Value v = ReadGlobal(g_globalNames[i]);
            if (!v.valid || v == g_globalLast[i])
                continue;
            g_globalLast[i] = v;
            g_globalEngine[i] = true;
            if (learned++ < 200)
                Log("client: '%s' changes on its own, treated as engine state\n", g_globalNames[i].c_str());
        }
        size_t m = std::min<size_t>(g_cfg.globalDsPerTick, g_globalDs.size());
        for (size_t k = 0; k < m && !g_globalDs.empty(); k++)
        {
            GlobalDs& gd = g_globalDs[g_globalDsCursor];
            g_globalDsCursor = (g_globalDsCursor + 1) % g_globalDs.size();
            if (!gd.seeded || gd.engine)
                continue;
            Value v = ReadGlobal(gd.name);
            if (!v.valid || v.isStr || !DsExists(v.num, gd.type))
                continue;
            std::string blob = DsWrite(v.num, gd.type);
            size_t h = std::hash<std::string>()(blob);
            if (h == gd.lastHash && blob.size() == gd.lastLen)
                continue;
            gd.lastHash = h;
            gd.lastLen = blob.size();
            gd.engine = true;
            if (learned++ < 200)
                Log("client: global ds '%s' changes on its own, treated as engine state\n", gd.name.c_str());
        }

        // One mapped instance per tick: variables that drift from the host's values with nobody acting.
        static std::vector<int32_t> order;
        static size_t cursor = 0;
        if (cursor >= order.size())
        {
            order.assign(g_npcLocals.begin(), g_npcLocals.end());
            cursor = 0;
        }
        if (cursor < order.size())
        {
            for (auto& e : ClientChangedVars(order[cursor++]))
                if (g_engineVarNames.insert(e.name).second && learned++ < 400)
                    Log("client: instance var '%s' changes on its own, treated as engine state\n", e.name.c_str());
        }
    }

    void ClientTrackInput()
    {
        static bool wasDown = false;
        static DWORD reportAt = 0;
        static DWORD lastLearn = 0;
        HWND f = GetForegroundWindow();
        DWORD pid = 0;
        if (f) GetWindowThreadProcessId(f, &pid);
        bool focused = pid == GetCurrentProcessId();
        bool down = focused && ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) || (GetAsyncKeyState(VK_RBUTTON) & 0x8000));
        if (!down && wasDown)
            reportAt = GetTickCount() + 400; // let the game run the action first
        wasDown = down;
        if (reportAt && GetTickCount() >= reportAt && !g_scan.active)
        {
            reportAt = 0;
            ClientStartActionScan();
        }
        if (g_scan.active)
            ClientStepActionScan();
        bool acting = down || reportAt || g_scan.active;
        if (!acting && GetTickCount() - lastLearn >= (DWORD)g_cfg.globalsIntervalMs)
        {
            lastLearn = GetTickCount();
            ClientLearnEngine();
        }
    }

    void ApplyGlobalDs(const std::vector<uint8_t>& data, bool delta)
    {
        net::Reader r(data);
        uint32_t count = r.u32();
        for (uint32_t k = 0; k < count && r.ok(); k++)
        {
            std::string name = r.str(), blob;
            auto it = g_globalDsIndex.find(name);
            if (delta)
            {
                std::string dummy;
                int res = ReadDsDelta(r, it == g_globalDsIndex.end() ? dummy : g_globalDs[it->second].recvBase, blob);
                if (res < 0)
                    break;
                if (res == 0)
                {
                    Log("global ds %s: delta doesn't match our copy, asking for it whole\n", name.c_str());
                    net::Writer w;
                    w.str(name);
                    g_link.Send(net::MSG_DS_RESYNC, w.buf);
                    continue;
                }
            }
            else
                blob = r.str();
            if (!r.ok())
                break;
            if (it == g_globalDsIndex.end())
                continue;
            GlobalDs& gd = g_globalDs[it->second];
            Crumb("ApplyGlobalDs %s", name.c_str());
            if (!g_cfg.isHost)
                TranslateBlob(gd.type, blob, +1);
            Value v = ReadGlobal(name);
            double id = (v.valid && !v.isStr && DsExists(v.num, gd.type)) ? v.num : -1;
            if (id < 0)
            {
                id = DsCreate(gd.type);
                if (id < 0)
                    continue;
                WriteGlobal(name, Value{ true, false, id, {} });
            }
            DsRead(id, gd.type, blob);
            std::string after = DsWrite(id, gd.type);
            gd.lastHash = std::hash<std::string>()(after);
            gd.lastLen = after.size();
            gd.seeded = true;
            g_dsApplied++;
        }
    }

    // The peer's copy didn't match our delta: send that structure whole.
    void ResendGlobalDs(const std::vector<uint8_t>& data)
    {
        net::Reader r(data);
        std::string name = r.str();
        auto it = g_globalDsIndex.find(name);
        if (!r.ok() || it == g_globalDsIndex.end())
            return;
        GlobalDs& gd = g_globalDs[it->second];
        Value v = ReadGlobal(gd.name);
        if (!v.valid || v.isStr || !DsExists(v.num, gd.type))
            return;
        std::string blob = DsWrite(v.num, gd.type);
        if (!g_cfg.isHost)
            TranslateBlob(gd.type, blob, -1);
        gd.sentBase.clear();
        net::Writer w;
        w.u32(1);
        WriteDsDelta(w, gd, blob);
        g_link.Send(net::MSG_DS_DELTA, w.buf);
        Log("global ds %s: resent whole (%zu bytes)\n", name.c_str(), blob.size());
    }

    // ---------------------------------------------------------------- instance sync
    //
    // Host -> client, three streams:
    //   MSG_INSTANCES  only instances whose position/sprite changed (static furniture costs nothing),
    //   MSG_INST_IDS   every 2 s, the full list of synced ids (removals, recovery of lost copies),
    //   MSG_INST_VARS  variable diffs, characters checked far more often than furniture.

    std::unordered_map<int32_t, InstState> g_instSent; // host: last state sent per instance
    DWORD g_lastIdsSent = 0;

    // Placed objects animate on their own on each screen (lights, machines...): their animation frame is not
    // a change worth sending — otherwise ~1400 animated objects count as "moved" every tick.
    bool SameState(const InstState& a, const InstState& b)
    {
        return a.obj == b.obj && a.x == b.x && a.y == b.y && a.sprite == b.sprite &&
            (b.buildable || a.image == b.image) && a.xscale == b.xscale && a.depth == b.depth;
    }

    void SendInstances()
    {
        std::vector<InstState> list = CollectInstances();
        net::Writer w;
        w.u32(0);
        uint32_t count = 0;
        for (auto& s : list)
        {
            auto it = g_instSent.find(s.id);
            if (it != g_instSent.end() && SameState(it->second, s))
                continue;
            g_instSent[s.id] = s;
            w.i32(s.id); w.i32(s.obj);
            w.f64(s.x); w.f64(s.y); w.f64(s.sprite); w.f64(s.image); w.f64(s.xscale); w.f64(s.depth);
            w.u8(s.buildable ? 0 : 1);
            count++;
        }
        if (count)
        {
            memcpy(w.buf.data(), &count, 4);
            g_link.Send(net::MSG_INSTANCES, w.buf);
        }

        DWORD now = GetTickCount();
        if (now - g_lastIdsSent >= 2000)
        {
            g_lastIdsSent = now;
            net::Writer iw;
            iw.u32((uint32_t)list.size());
            std::unordered_set<int32_t> live;
            for (auto& s : list)
            {
                iw.i32(s.id);
                live.insert(s.id);
            }
            g_link.Send(net::MSG_INST_IDS, iw.buf);
            for (auto it = g_instSent.begin(); it != g_instSent.end();)
                it = live.count(it->first) ? std::next(it) : g_instSent.erase(it);
        }

        if (g_deepCopyOk)
            SendVarDiffs(list);
    }

    void RequestFullCopies(const std::vector<int32_t>& ids)
    {
        if (ids.empty())
            return;
        net::Writer w;
        w.u32((uint32_t)ids.size());
        for (int32_t id : ids)
            w.i32(id);
        g_link.Send(net::MSG_INST_REQUEST, w.buf);
    }

    // Client: map a host instance to one of ours, or ask for a full copy. Returns our id or -1.
    int32_t MapOrRequest(int32_t hostId, int32_t obj, std::vector<int32_t>& requests)
    {
        // Mapped already: trust the mapping (the 2-second id list cleans up removals); just make sure it exists.
        auto it = g_hostToLocal.find(hostId);
        if (it != g_hostToLocal.end() && InstExists(it->second))
            return it->second;
        if (InstExists(hostId) && (int32_t)InstGet(hostId, "object_index") == obj && !g_localToHost.count(hostId))
        {
            MapSet(hostId, hostId); // both sides loaded the same save: ids usually line up
            return hostId;
        }
        // Never create a bare instance: the game sets many variables right after creating one.
        DWORD t = GetTickCount();
        auto p = g_pendingFull.find(hostId);
        if (g_deepCopyOk && (p == g_pendingFull.end() || t - p->second > 3000))
        {
            g_pendingFull[hostId] = t;
            requests.push_back(hostId);
        }
        return -1;
    }

    void ApplyInstances(const std::vector<uint8_t>& data)
    {
        net::Reader r(data);
        uint32_t count = r.u32();
        std::vector<int32_t> requests;
        for (uint32_t k = 0; k < count && r.ok(); k++)
        {
            InstState s;
            s.id = r.i32(); s.obj = r.i32();
            s.x = r.f64(); s.y = r.f64(); s.sprite = r.f64(); s.image = r.f64(); s.xscale = r.f64(); s.depth = r.f64();
            bool npc = r.u8() != 0;
            if (!r.ok())
                break;
            int32_t local = MapOrRequest(s.id, s.obj, requests);
            if (local < 0)
                continue;
            if (npc)
                g_npcLocals.insert(local);
            InstSet(local, "x", s.x);
            InstSet(local, "y", s.y);
            InstSet(local, "sprite_index", s.sprite);
            if (npc)
                InstSet(local, "image_index", s.image); // placed objects animate by themselves
            InstSet(local, "image_xscale", s.xscale);
            g_instancesApplied++;
        }
        RequestFullCopies(requests);
        if (!g_firstSnapshotApplied || !requests.empty())
            Log("instances: %u updates, requested %zu full copies, mapped %zu\n", count, requests.size(), g_hostToLocal.size());
        g_firstSnapshotApplied = true;
    }

    // Client: the host's complete list of synced instances. Removes what the host no longer has, cleans up
    // our own leftovers, forwards what our player built, and re-requests copies that never arrived.
    void ApplyInstanceIds(const std::vector<uint8_t>& data)
    {
        net::Reader r(data);
        uint32_t count = r.u32();
        std::unordered_set<int32_t> hostIds;
        for (uint32_t k = 0; k < count && r.ok(); k++)
            hostIds.insert(r.i32());
        if (!r.ok())
            return;
        int destroyed = 0;

        for (auto it = g_hostToLocal.begin(); it != g_hostToLocal.end();)
        {
            if (!hostIds.count(it->first) && !g_clientCreatePending.count(it->second))
            {
                if (InstExists(it->second))
                {
                    InstDestroy(it->second);
                    destroyed++;
                }
                g_npcLocals.erase(it->second);
                g_clientVarKnown.erase(it->second);
                g_localToHost.erase(it->second);
                it = g_hostToLocal.erase(it);
            }
            else
                ++it;
        }

        std::vector<int32_t> requests;
        DWORD t = GetTickCount();
        for (int32_t id : hostIds)
        {
            if (g_hostToLocal.count(id))
                continue;
            auto p = g_pendingFull.find(id);
            if (g_deepCopyOk && (p == g_pendingFull.end() || t - p->second > 3000))
            {
                g_pendingFull[id] = t;
                requests.push_back(id);
            }
        }
        RequestFullCopies(requests);

        if (g_cfg.clientDestroyExtra)
        {
            for (auto& local : CollectInstances())
            {
                if (g_clientCreatePending.count(local.id) || g_localToHost.count(local.id))
                    continue;
                if (g_preexisting.count(local.id) || g_mirrorCreated.count(local.id) || !local.buildable)
                {
                    // Left over from our own load, or spawned by our own (frozen) simulation: the host owns those.
                    InstDestroy(local.id);
                    destroyed++;
                }
                else if (g_deepCopyOk)
                    SendClientCreate(local.id); // our player just built it
            }
        }

        if (destroyed || !requests.empty())
            Log("instances: host has %u, destroyed %d, re-requested %zu, mapped %zu\n",
                count, destroyed, requests.size(), g_hostToLocal.size());
    }

    // ---------------------------------------------------------------- the other player's cursor
    //
    // Each side sends its mouse position in room coordinates (cameras are independent, so the cursor lands on
    // the same spot of the map). The other player's cursor is drawn as a layer sprite element on our own
    // topmost layer: no instance, so no game code runs for it. Guest = blue, host = orange.

    struct CursorApi
    {
        gm::TRoutine device_mouse_x = nullptr, device_mouse_y = nullptr;
        gm::TRoutine layer_create = nullptr, layer_exists = nullptr;
        gm::TRoutine layer_sprite_create = nullptr, layer_sprite_exists = nullptr;
        gm::TRoutine layer_sprite_x = nullptr, layer_sprite_y = nullptr, layer_sprite_blend = nullptr;
        gm::TRoutine layer_sprite_xscale = nullptr, layer_sprite_yscale = nullptr;
        gm::TRoutine view_get_camera = nullptr, camera_get_view_width = nullptr, window_get_width = nullptr;
        bool ok = false;
    } g_cur;

    double g_cursorLayer = -1, g_cursorElem = -1;
    int g_cursorSpriteAsset = -1;
    double g_remoteX = 0, g_remoteY = 0;
    bool g_remoteVisible = false;
    DWORD g_remoteAt = 0;
    uint32_t g_remoteRgb = 0xFFFFFFFF;  // the other player's chosen colour (0xRRGGBB), unset until they send it
    std::string g_remoteName;           // the other player's name, drawn under their cursor
    uint32_t g_remoteRgbForName = 0;
    bool g_nameDirty = false;
    double g_appliedBlend = -1;
    int g_nameSprite = -1, g_nameElemSprite = -1, g_nameFileNo = 0;
    double g_nameElem = -1;

    uint32_t DefaultRgb(bool host) { return host ? 0xFFA040 : 0x78C8FF; } // host orange, guest light blue
    uint32_t MyRgb() { return g_cfg.cursorRgb != 0xFFFFFFFF ? g_cfg.cursorRgb : DefaultRgb(g_cfg.isHost); }
    double ToGmColour(uint32_t rgb) // GameMaker colours are BGR
    {
        return (double)(((rgb >> 16) & 0xFF) | (rgb & 0xFF00) | ((rgb & 0xFF) << 16));
    }

    // Minimal PNG writer (stored deflate blocks): enough for the small name label sprite.
    uint32_t Crc32(const uint8_t* p, size_t n, uint32_t c = 0xFFFFFFFF)
    {
        static uint32_t table[256];
        static bool init = false;
        if (!init)
        {
            for (uint32_t i = 0; i < 256; i++)
            {
                uint32_t v = i;
                for (int k = 0; k < 8; k++) v = (v & 1) ? 0xEDB88320u ^ (v >> 1) : v >> 1;
                table[i] = v;
            }
            init = true;
        }
        for (size_t i = 0; i < n; i++) c = table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
        return c;
    }

    bool WritePng(const std::string& path, int w, int h, const std::vector<uint8_t>& rgba)
    {
        std::vector<uint8_t> raw;
        for (int y = 0; y < h; y++)
        {
            raw.push_back(0);
            raw.insert(raw.end(), rgba.begin() + (size_t)y * w * 4, rgba.begin() + (size_t)(y + 1) * w * 4);
        }
        std::vector<uint8_t> z = { 0x78, 0x01 };
        size_t pos = 0;
        do
        {
            size_t n = std::min<size_t>(65535, raw.size() - pos);
            bool last = pos + n == raw.size();
            z.push_back(last ? 1 : 0);
            z.push_back(n & 0xFF); z.push_back(n >> 8);
            z.push_back(~n & 0xFF); z.push_back((~n >> 8) & 0xFF);
            z.insert(z.end(), raw.begin() + pos, raw.begin() + pos + n);
            pos += n;
        } while (pos < raw.size());
        uint32_t a = 1, b = 0;
        for (uint8_t c : raw) { a = (a + c) % 65521; b = (b + a) % 65521; }
        uint32_t adler = (b << 16) | a;
        for (int i = 3; i >= 0; i--) z.push_back((adler >> (i * 8)) & 0xFF);

        std::vector<uint8_t> out = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
        auto be32 = [](std::vector<uint8_t>& v, uint32_t x) { for (int i = 3; i >= 0; i--) v.push_back((x >> (i * 8)) & 0xFF); };
        auto chunk = [&](const char* type, const std::vector<uint8_t>& data)
        {
            be32(out, (uint32_t)data.size());
            std::vector<uint8_t> td(type, type + 4);
            td.insert(td.end(), data.begin(), data.end());
            out.insert(out.end(), td.begin(), td.end());
            be32(out, Crc32(td.data(), td.size()) ^ 0xFFFFFFFF);
        };
        std::vector<uint8_t> ihdr;
        be32(ihdr, w); be32(ihdr, h);
        ihdr.insert(ihdr.end(), { 8, 6, 0, 0, 0 });
        chunk("IHDR", ihdr);
        chunk("IDAT", z);
        chunk("IEND", {});
        FILE* f = fopen(path.c_str(), "wb");
        if (!f) return false;
        fwrite(out.data(), 1, out.size(), f);
        fclose(f);
        return true;
    }

    // Renders the name in the player's colour with a dark outline, transparent elsewhere.
    bool RenderNamePng(const std::string& path, const std::string& utf8, uint32_t rgb)
    {
        int n = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, nullptr, 0);
        if (n <= 1) return false;
        std::wstring text(n - 1, L'\0');
        MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, text.data(), n);
        HDC dc = CreateCompatibleDC(nullptr);
        HFONT font = CreateFontW(-22, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
        HGDIOBJ oldFont = SelectObject(dc, font);
        SIZE sz{};
        GetTextExtentPoint32W(dc, text.c_str(), (int)text.size(), &sz);
        const int pad = 3;
        int w = sz.cx + pad * 2, h = sz.cy + pad * 2;
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        void* bits = nullptr;
        HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        std::vector<uint8_t> mask((size_t)w * h);
        if (bmp && bits)
        {
            HGDIOBJ oldBmp = SelectObject(dc, bmp);
            memset(bits, 0, (size_t)w * h * 4);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(255, 255, 255));
            TextOutW(dc, pad, pad, text.c_str(), (int)text.size());
            GdiFlush();
            for (size_t i = 0; i < mask.size(); i++) mask[i] = static_cast<uint8_t*>(bits)[i * 4 + 1];
            SelectObject(dc, oldBmp);
            DeleteObject(bmp);
        }
        SelectObject(dc, oldFont);
        DeleteObject(font);
        DeleteDC(dc);
        if (!bmp) return false;

        double cr = (rgb >> 16) & 0xFF, cg = (rgb >> 8) & 0xFF, cb = rgb & 0xFF;
        const double dr = 25, dg = 18, db = 30; // outline
        std::vector<uint8_t> rgba((size_t)w * h * 4);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
            {
                double a = mask[(size_t)y * w + x] / 255.0, o = 0;
                for (int dy = -2; dy <= 2; dy++)
                    for (int dx = -2; dx <= 2; dx++)
                    {
                        int xx = x + dx, yy = y + dy;
                        if (dx * dx + dy * dy > 5 || xx < 0 || yy < 0 || xx >= w || yy >= h) continue;
                        o = std::max(o, mask[(size_t)yy * w + xx] / 255.0);
                    }
                double ob = o * (1 - a), al = a + ob;
                uint8_t* p = &rgba[((size_t)y * w + x) * 4];
                if (al > 0)
                {
                    p[0] = (uint8_t)((cr * a + dr * ob) / al);
                    p[1] = (uint8_t)((cg * a + dg * ob) / al);
                    p[2] = (uint8_t)((cb * a + db * ob) / al);
                }
                p[3] = (uint8_t)(al * 255);
            }
        return WritePng(path, w, h, rgba);
    }

    void ResolveCursorApi()
    {
        g_cur.device_mouse_x = gm::Find("device_mouse_x");
        g_cur.device_mouse_y = gm::Find("device_mouse_y");
        g_cur.layer_create = gm::Find("layer_create");
        g_cur.layer_exists = gm::Find("layer_exists");
        g_cur.layer_sprite_create = gm::Find("layer_sprite_create");
        g_cur.layer_sprite_exists = gm::Find("layer_sprite_exists");
        g_cur.layer_sprite_x = gm::Find("layer_sprite_x");
        g_cur.layer_sprite_y = gm::Find("layer_sprite_y");
        g_cur.layer_sprite_blend = gm::Find("layer_sprite_blend");
        g_cur.layer_sprite_xscale = gm::Find("layer_sprite_xscale");
        g_cur.layer_sprite_yscale = gm::Find("layer_sprite_yscale");
        g_cur.view_get_camera = gm::Find("view_get_camera");
        g_cur.camera_get_view_width = gm::Find("camera_get_view_width");
        g_cur.window_get_width = gm::Find("window_get_width");
        g_cur.ok = g_cur.device_mouse_x && g_cur.device_mouse_y && g_cur.layer_create && g_cur.layer_exists &&
            g_cur.layer_sprite_create && g_cur.layer_sprite_exists && g_cur.layer_sprite_x && g_cur.layer_sprite_y &&
            g_cur.layer_sprite_blend;
        Log("remote cursor api: %s\n", g_cur.ok ? "ok" : "MISSING");
    }

    bool IsTrue(const RValue& r) { return r.isNumber() && r.asNumber() != 0.0; }

    void SendCursor()
    {
        HWND f = GetForegroundWindow();
        DWORD pid = 0;
        if (f) GetWindowThreadProcessId(f, &pid);
        RValue dev = gm::Real(0);
        RValue x = gm::Call(g_cur.device_mouse_x, 1, &dev);
        RValue y = gm::Call(g_cur.device_mouse_y, 1, &dev);
        net::Writer w;
        w.f64(x.isNumber() ? x.asNumber() : 0);
        w.f64(y.isNumber() ? y.asNumber() : 0);
        // Only shown while that player actually has the game in front (option off for two copies on one PC).
        w.u8(!g_cfg.cursorNeedsFocus || pid == GetCurrentProcessId() ? 1 : 0);
        w.u32(MyRgb());              // older versions ignore these trailing fields
        w.str(g_cfg.playerName);
        g_link.Send(net::MSG_CURSOR, w.buf);
    }

    void ApplyCursor(const std::vector<uint8_t>& data)
    {
        net::Reader r(data);
        double x = r.f64(), y = r.f64();
        bool visible = r.u8() != 0;
        if (!r.ok())
            return;
        g_remoteX = x;
        g_remoteY = y;
        g_remoteVisible = visible;
        g_remoteAt = GetTickCount();
        uint32_t rgb = r.u32();
        std::string name = r.str();
        if (r.ok())
        {
            g_remoteRgb = rgb & 0xFFFFFF;
            if (name != g_remoteName || (!name.empty() && rgb != g_remoteRgbForName))
            {
                g_remoteName = name;
                g_remoteRgbForName = rgb;
                g_nameDirty = true;
            }
        }
        static DWORD lastLog = 0;
        if (GetTickCount() - lastLog > 5000)
        {
            lastLog = GetTickCount();
            Log("cursor: remote at %.0f,%.0f visible=%d (elem %g)\n", x, y, (int)visible, g_cursorElem);
        }
    }

    void DrawRemoteCursor()
    {
        RValue a = gm::Real(g_cursorLayer);
        if (g_cursorLayer < 0 || !IsTrue(gm::Call(g_cur.layer_exists, 1, &a)))
        {
            // Layers belong to the room: (re)create ours whenever it's missing.
            RValue d = gm::Real(-15000);
            RValue id = gm::Call(g_cur.layer_create, 1, &d);
            g_cursorLayer = id.isNumber() ? id.asNumber() : -1;
            g_cursorElem = -1;
            static int logged = 0;
            if (logged++ < 5)
                Log("cursor: layer_create -> %g (kind %u)\n", g_cursorLayer, id.kind());
            if (g_cursorLayer < 0)
                return;
            g_nameElem = -1;
        }
        RValue exArgs[2] = { gm::Real(g_cursorLayer), gm::Real(g_cursorElem) };
        if (g_cursorElem < 0 || !IsTrue(gm::Call(g_cur.layer_sprite_exists, 2, exArgs)))
        {
            RValue args[4] = { gm::Real(g_cursorLayer), gm::Real(-100000), gm::Real(-100000), gm::Real(g_cursorSpriteAsset) };
            RValue id = gm::Call(g_cur.layer_sprite_create, 4, args);
            g_cursorElem = id.isNumber() ? id.asNumber() : -1;
            static int logged = 0;
            if (logged++ < 5)
                Log("cursor: layer_sprite_create(layer %g, sprite %d) -> %g (kind %u)\n", g_cursorLayer,
                    g_cursorSpriteAsset, g_cursorElem, id.kind());
            if (g_cursorElem < 0)
                return;
            g_appliedBlend = -1;
        }
        // The cursor wears the colour the other player picked (defaults: guest light blue, host orange).
        double colour = ToGmColour(g_remoteRgb != 0xFFFFFFFF ? g_remoteRgb : DefaultRgb(!g_cfg.isHost));
        if (colour != g_appliedBlend)
        {
            RValue bargs[2] = { gm::Real(g_cursorElem), gm::Real(colour) };
            gm::Call(g_cur.layer_sprite_blend, 2, bargs);
            g_appliedBlend = colour;
        }

        // Name label: a sprite made from text (no draw event of our own to draw text in).
        static gm::TRoutine sprite_add = gm::Find("sprite_add");
        static gm::TRoutine sprite_delete = gm::Find("sprite_delete");
        static gm::TRoutine layer_sprite_destroy = gm::Find("layer_sprite_destroy");
        if (g_nameDirty && sprite_add)
        {
            g_nameDirty = false;
            int old = g_nameSprite;
            g_nameSprite = -1;
            if (!g_remoteName.empty())
            {
                std::string png = g_dir + "peer_name" + std::to_string(g_nameFileNo++ % 2) + ".png";
                if (RenderNamePng(png, g_remoteName, g_remoteRgbForName & 0xFFFFFF))
                {
                    RValue args[6] = { gm::PersistentString(png), gm::Real(1), gm::Real(0), gm::Real(0), gm::Real(0), gm::Real(0) };
                    RValue spr = gm::Call(sprite_add, 6, args);
                    if (spr.isNumber() && spr.asNumber() >= 0)
                        g_nameSprite = (int)spr.asNumber();
                }
            }
            if (g_nameElem >= 0 && layer_sprite_destroy)
            {
                RValue d = gm::Real(g_nameElem);
                gm::Call(layer_sprite_destroy, 1, &d);
            }
            g_nameElem = -1;
            if (old >= 0 && sprite_delete)
            {
                RValue d = gm::Real(old);
                gm::Call(sprite_delete, 1, &d);
            }
            Log("cursor: peer name \"%s\" -> sprite %d\n", g_remoteName.c_str(), g_nameSprite);
        }
        if (g_nameSprite >= 0)
        {
            RValue ex[2] = { gm::Real(g_cursorLayer), gm::Real(g_nameElem) };
            if (g_nameElem < 0 || g_nameElemSprite != g_nameSprite || !IsTrue(gm::Call(g_cur.layer_sprite_exists, 2, ex)))
            {
                RValue args[4] = { gm::Real(g_cursorLayer), gm::Real(-100000), gm::Real(-100000), gm::Real(g_nameSprite) };
                RValue id = gm::Call(g_cur.layer_sprite_create, 4, args);
                g_nameElem = id.isNumber() ? id.asNumber() : -1;
                g_nameElemSprite = g_nameSprite;
            }
        }
        bool hasName = g_nameSprite >= 0 && g_nameElem >= 0;

        bool show = g_remoteVisible && GetTickCount() - g_remoteAt < 1500;
        double off = g_cfg.cursorDrawOffset; // testing two copies on one PC: both read the same physical mouse

        // Same on-screen size as a normal cursor whatever the camera zoom: scale by view width / window width.
        double scale = 1;
        if (show && g_cur.layer_sprite_xscale && g_cur.layer_sprite_yscale && g_cur.view_get_camera &&
            g_cur.camera_get_view_width && g_cur.window_get_width)
        {
            RValue zero = gm::Real(0);
            RValue cam = gm::Call(g_cur.view_get_camera, 1, &zero);
            RValue vw = cam.isNumber() ? gm::Call(g_cur.camera_get_view_width, 1, &cam) : gm::Undefined();
            RValue ww = gm::Call(g_cur.window_get_width, 0, nullptr);
            if (vw.isNumber() && ww.isNumber() && ww.asNumber() > 0 && vw.asNumber() > 0)
            {
                scale = vw.asNumber() / ww.asNumber();
                for (double e : { g_cursorElem, hasName ? g_nameElem : -1.0 })
                {
                    if (e < 0) continue;
                    RValue sx[2] = { gm::Real(e), gm::Real(scale) };
                    gm::Call(g_cur.layer_sprite_xscale, 2, sx);
                    gm::Call(g_cur.layer_sprite_yscale, 2, sx);
                }
            }
        }
        RValue xa[2] = { gm::Real(g_cursorElem), gm::Real(show ? g_remoteX + off : -100000) };
        RValue ya[2] = { gm::Real(g_cursorElem), gm::Real(show ? g_remoteY + off : -100000) };
        gm::Call(g_cur.layer_sprite_x, 2, xa);
        gm::Call(g_cur.layer_sprite_y, 2, ya);
        if (hasName)
        {
            RValue nx[2] = { gm::Real(g_nameElem), gm::Real(show ? g_remoteX + off + 14 * scale : -100000) };
            RValue ny[2] = { gm::Real(g_nameElem), gm::Real(show ? g_remoteY + off + 22 * scale : -100000) };
            gm::Call(g_cur.layer_sprite_x, 2, nx);
            gm::Call(g_cur.layer_sprite_y, 2, ny);
        }
    }

    // ---------------------------------------------------------------- the guest's own look for the shared leader
    //
    // There is one real leader (the game treats it as a singleton: global.leaderId, demands, saves) and both
    // players control it. Visually, each player sees it with their own design: on the guest's game the mod runs
    // the game's own scr_leaderCreate *as the leader instance* with the guest's customisation values, and then
    // keeps the host's copies of those appearance variables from overwriting it.
    //
    // The guest designs the look in the game's own customisation room, trimmed down to the leader part: the mod
    // takes them to rm_cultSettings (automatically the first time, F6 in the menu afterwards) and deactivates
    // everything about the cult. Leaving the room saves the design to %LOCALAPPDATA%\HoneyCoop\leader.txt.

    typedef gm::CInstance* (*PFN_FindInstance)(int id);
    PFN_FindInstance g_findInstance = nullptr;


    // Never available to the guest: starting a game, difficulty, tutorial, saving/loading presets, randomising.
    static const char* kCultSettingsHide[] = { "obj_cultDefaultsLeft", "obj_cultDefaultsRight",
        "obj_difficultySwitch", "obj_difficulty_menu_mover", "obj_loadCultSettings", "obj_menu_difficulty",
        "obj_previousCultSettings", "obj_saveCultSettings", "obj_startGame",
        "obj_techTreeToggle", "obj_testRoom", "obj_testRoom2", "obj_tutorialModeButton", "obj_tutorialSwitch" };
    // The cult's own controls: shown read-only with the host's choices when we have them, hidden otherwise.
    static const char* kCultControls[] = { "obj_cultClothesColourPicker", "obj_cultClothesLeft",
        "obj_cultClothesRight", "obj_cultDivineBeing", "obj_cultHatColourPicker", "obj_cultHatLeft", "obj_cultHatRight",
        "obj_cultHolyRelic", "obj_cultHolyRelicAppearanceColourPicker", "obj_cultHolyRelicAppearanceLeft",
        "obj_cultHolyRelicAppearanceRight", "obj_cultHolyRoom", "obj_cultName", "obj_cultNoun", "obj_cultNounPlural",
        "obj_cultSymbolColourPicker", "obj_cultSymbolLeft", "obj_cultSymbolRight" };
    // Previews other code still draws through: deactivating them leaves a red "missing" box, so hide them instead
    // (only when there is no host guide to show in them).
    static const char* kCultSettingsInvisible[] = { "obj_npcPreview", "obj_relicPreview", "obj_symbolPreview" };

    // The host's cult as stored in its save (block "contMain", one grid row; column -> global). Sprites are
    // stored by name. Columns checked against a real save of this game version; parsing refuses anything
    // that doesn't match (sprite columns must hold "spr_..." names).
    struct CultColumn { int col; const char* global; bool sprite; bool locked; };
    static const CultColumn kCultColumns[] = {
        { 1, "cultName", false, true }, { 2, "cultNoun", false, true }, { 3, "cultNounPlural", false, true },
        { 4, "cultDivineBeing", false, true }, { 5, "cultHolyRoom", false, true }, { 6, "cultHolyRelic", false, true },
        { 7, "idolRelicSprite", true, true }, { 8, "relicSprite", true, true }, { 9, "relicBaseSize", false, true },
        { 10, "relicBase", true, true }, { 11, "relicBaseColour", false, true }, { 13, "currentRelic", false, true },
        { 14, "currentSymbol", false, true }, { 15, "cultSymbolColour", false, true },
        { 16, "cultOutfit", true, true }, { 17, "cultOutfitRear", true, true }, { 18, "cultOutfitColour", false, true },
        { 19, "cultHat", true, true }, { 20, "cultHatRear", true, true }, { 21, "cultHatColour", false, true },
        // the host leader's clothes: only a starting point for the guest's own design
        { 22, "leaderOutfit", true, false }, { 23, "leaderOutfitRear", true, false },
        { 24, "leaderOutfitColour", false, false }, { 25, "leaderHat", true, false },
        { 26, "leaderHatRear", true, false }, { 27, "leaderHatColour", false, false } };

    struct LeaderLookState
    {
        gm::TRoutine script_execute = nullptr, room_goto = nullptr, instance_deactivate_object = nullptr;
        int roomCultSettings = -1, objLeaderPreview = -1, objLeader = -1, scrLeaderCreate = -1, objMainMenu = -1;
        int scrPalette = -1;
        std::vector<int> hideObjs, invisibleObjs, cultObjs;
        std::vector<std::pair<std::string, Value>> hostCult;  // locked cult globals from the host's save
        std::vector<std::pair<std::string, Value>> hostStart; // host leader's clothes: starting point
        DWORD menuSettledAt = 0;
        std::vector<std::pair<std::string, Value>> look; // the guest's design
        std::unordered_set<std::string> lookVars;         // leader instance variables that make up the look
        bool editing = false, sawEditor = false, promptedOnce = false;
        int32_t appliedTo = -1;                            // our leader instance the look was applied to
        bool ready = false;
    } g_lead;

    // FindInstance(id) -> CInstance*: the runner's own lookup, found through the helper that instance_exists uses
    // (if id == -2 return other; if id == -1 return self; else call FindInstance(id)).
    PFN_FindInstance LocateFindInstance()
    {
        auto base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
        auto nt = reinterpret_cast<PIMAGE_NT_HEADERS>(base + reinterpret_cast<PIMAGE_DOS_HEADER>(base)->e_lfanew);
        auto sec = IMAGE_FIRST_SECTION(nt);
        for (WORD i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++)
        {
            if (memcmp(sec->Name, ".text", 6) != 0)
                continue;
            uint8_t* text = base + sec->VirtualAddress;
            size_t size = sec->Misc.VirtualSize;
            static const uint8_t sig[] = { 0x8B, 0x44, 0x24, 0x0C, 0x83, 0xF8, 0xFE, 0x74, 0x15, 0x83, 0xF8, 0xFF,
                0x74, 0x0A, 0x50, 0xE8 };
            for (size_t k = 0; k + sizeof(sig) + 4 <= size; k++)
            {
                if (memcmp(text + k, sig, sizeof(sig)) != 0)
                    continue;
                int32_t rel;
                memcpy(&rel, text + k + sizeof(sig), 4);
                uint8_t* target = text + k + sizeof(sig) + 4 + rel;
                if (target >= text && target < text + size)
                    return reinterpret_cast<PFN_FindInstance>(target);
            }
        }
        return nullptr;
    }

    // Outside the game folder (%LOCALAPPDATA%\HoneyCoop) so reinstalls and game updates never lose the design.
    std::string LeaderFile()
    {
        char buf[MAX_PATH];
        DWORD n = GetEnvironmentVariableA("LOCALAPPDATA", buf, MAX_PATH);
        std::string dir = std::string(buf, n) + "\\HoneyCoop";
        CreateDirectoryA(dir.c_str(), nullptr);
        return dir + "\\leader.txt";
    }

    // Reads the host's cult choices from the save it sent us (slot 5). Empty result = no guide (cult hidden).
    void LoadHostCult()
    {
        g_lead.hostCult.clear();
        g_lead.hostStart.clear();
        std::ifstream f(SaveDir() + g_cfg.receiveSaveAs, std::ios::binary);
        if (!f)
            return;
        std::string json((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        size_t k = json.find("\"contMain\"");
        size_t q1 = k == std::string::npos ? k : json.find('"', json.find(':', k) + 1);
        size_t q2 = q1 == std::string::npos ? q1 : json.find('"', q1 + 1);
        if (q2 == std::string::npos)
            return;
        std::string hex = json.substr(q1 + 1, q2 - q1 - 1);
        std::vector<uint8_t> b(hex.size() / 2);
        for (size_t i = 0; i < b.size(); i++)
        {
            int hi = HexDigit(hex[2 * i]), lo = HexDigit(hex[2 * i + 1]);
            if (hi < 0 || lo < 0)
                return;
            b[i] = (uint8_t)(hi << 4 | lo);
        }
        // grid: int32 version, w, h, then cells (int32 kind + payload)
        std::vector<Value> cells;
        size_t p = 12;
        auto rd32 = [&](int32_t& v) { if (p + 4 > b.size()) return false; memcpy(&v, &b[p], 4); p += 4; return true; };
        while (cells.size() < 32)
        {
            int32_t kind;
            if (!rd32(kind))
                return;
            Value v;
            v.valid = true;
            if (kind == 0) { if (p + 8 > b.size()) return; memcpy(&v.num, &b[p], 8); p += 8; }
            else if (kind == 1)
            {
                int32_t n;
                if (!rd32(n) || n < 0 || p + n > b.size()) return;
                v.isStr = true;
                v.str.assign(reinterpret_cast<const char*>(&b[p]), n);
                p += n;
            }
            else if (kind == 7) { int32_t i; if (!rd32(i)) return; v.num = i; }
            else if (kind == 10 || kind == 13) { int64_t i; if (p + 8 > b.size()) return; memcpy(&i, &b[p], 8); p += 8; v.num = (double)i; }
            else if (kind == 5) v.valid = false;
            else return;
            cells.push_back(v);
        }
        std::vector<std::pair<std::string, Value>> locked, start;
        for (auto& c : kCultColumns)
        {
            Value v = cells[c.col];
            if (c.sprite)
            {
                if (!v.valid || !v.isStr || v.str.compare(0, 4, "spr_") != 0)
                {
                    Log("host cult: column %d isn't a sprite name — layout not recognised, no guide\n", c.col);
                    return;
                }
                int idx = AssetIndex(v.str);
                if (idx < 0)
                    return;
                v = Value{ true, false, (double)idx, {} };
            }
            if (!v.valid)
                continue;
            (c.locked ? locked : start).emplace_back(c.global, v);
        }
        g_lead.hostCult = locked;
        g_lead.hostStart = start;
        Log("host cult: %zu locked values from the host's save (%s)\n", locked.size(),
            locked.empty() ? "" : locked[0].second.str.c_str());
    }

    // leader.txt: "#look2", then one "name<TAB>R|S<TAB>value" line per leader instance variable, as the
    // customisation room's own preview (obj_leaderPreview runs scr_leaderCreate on itself) computed them.
    void LoadLeaderLook()
    {
        g_lead.look.clear();
        std::ifstream f(LeaderFile());
        std::string line;
        if (!std::getline(f, line) || Trim(line) != "#look2")
            return; // missing, or the earlier format: design again once
        while (std::getline(f, line))
        {
            size_t t1 = line.find('\t'), t2 = t1 == std::string::npos ? t1 : line.find('\t', t1 + 1);
            if (t2 == std::string::npos)
                continue;
            Value v;
            v.valid = true;
            v.isStr = line[t1 + 1] == 'S';
            std::string val = line.substr(t2 + 1);
            if (v.isStr)
            {
                for (size_t i = 0; i < val.size(); i++)
                {
                    if (val[i] == '\\' && i + 1 < val.size())
                    {
                        char n = val[++i];
                        v.str += n == 'n' ? '\n' : n == 'r' ? '\r' : n;
                    }
                    else
                        v.str += val[i];
                }
            }
            else
                v.num = atof(val.c_str());
            g_lead.look.emplace_back(line.substr(0, t1), v);
        }
    }

    void CaptureLeaderLook()
    {
        RValue fa[2] = { gm::Real(g_lead.objLeaderPreview), gm::Real(0) };
        RValue pr = gm::Call(g_api.instance_find, 2, fa);
        if (!pr.isNumber() || pr.asNumber() < 0)
            return;
        std::vector<std::pair<std::string, Value>> look;
        for (auto& e : DumpVars((int32_t)pr.asNumber()))
        {
            if (!g_lead.lookVars.count(e.name) || (e.type != VT_REAL && e.type != VT_STRING))
                continue;
            Value v;
            v.valid = true;
            v.isStr = e.type == VT_STRING;
            v.num = e.num;
            v.str = e.str;
            look.emplace_back(e.name, v);
        }
        if (look.empty())
            return;
        g_lead.look = look;
        std::ofstream f(LeaderFile());
        f << "#look2\n";
        char num[64];
        for (auto& [name, v] : look)
        {
            if (v.isStr)
            {
                std::string s; // names/titles can hold line breaks: escape them so each value stays on one line
                for (char c : v.str)
                {
                    if (c == '\n') s += "\\n";
                    else if (c == '\r') s += "\\r";
                    else if (c == '\\') s += "\\\\";
                    else s += c;
                }
                f << name << "\tS\t" << s << "\n";
            }
            else
            {
                snprintf(num, sizeof(num), "%.17g", v.num);
                f << name << "\tR\t" << num << "\n";
            }
        }
    }

    void SetupLeaderLook()
    {
        g_findInstance = LocateFindInstance();
        g_lead.script_execute = gm::Find("script_execute");
        g_lead.room_goto = gm::Find("room_goto");
        g_lead.instance_deactivate_object = gm::Find("instance_deactivate_object");
        g_lead.roomCultSettings = AssetIndex("rm_cultSettings");
        g_lead.objLeaderPreview = AssetIndex("obj_leaderPreview");
        g_lead.objLeader = AssetIndex("obj_leader");
        g_lead.scrLeaderCreate = AssetIndex("scr_leaderCreate");
        g_lead.objMainMenu = AssetIndex("obj_newGameButton");
        g_lead.scrPalette = AssetIndex("scr_reload_colour_palette");
        for (auto name : kCultSettingsHide)
        {
            int idx = AssetIndex(name);
            if (idx >= 0)
                g_lead.hideObjs.push_back(idx);
        }
        for (auto name : kCultSettingsInvisible)
        {
            int idx = AssetIndex(name);
            if (idx >= 0)
                g_lead.invisibleObjs.push_back(idx);
        }
        for (auto name : kCultControls)
        {
            int idx = AssetIndex(name);
            if (idx >= 0)
                g_lead.cultObjs.push_back(idx);
        }
        std::ifstream f(g_dir + "leader_look_vars.txt");
        std::string line;
        while (std::getline(f, line))
            if (!(line = Trim(line)).empty())
                g_lead.lookVars.insert(line);
        LoadLeaderLook();
        g_lead.ready = g_findInstance && g_lead.script_execute && g_lead.room_goto && g_lead.instance_deactivate_object &&
            g_lead.roomCultSettings >= 0 && g_lead.objLeaderPreview >= 0 && g_lead.objLeader >= 0 &&
            g_lead.scrLeaderCreate >= 0 && g_lead.objMainMenu >= 0 && !g_lead.lookVars.empty();
        Log("guest leader look: %s (FindInstance %p, %zu look vars, saved design: %zu values)\n",
            g_lead.ready ? "ready" : "UNAVAILABLE", (void*)g_findInstance, g_lead.lookVars.size(), g_lead.look.size());
    }

    // ---------------------------------------------------------------- designing the cult together
    //
    // While the host is in the cult-creation room (new game), the guest is taken there too and both edit the
    // same cult: every choice either side makes (names, clothes, hats, colours, symbol, relic/statue) is sent to
    // the other, last change wins. The leader part of the room stays each player's own (leader.txt). When the
    // guest enters, the host first sends everything it has. The guest also keeps the latest cult choices in
    // %LOCALAPPDATA%\HoneyCoop\cult.txt; the game itself then stores them in the shared save.

    static const char* kCultSync[] = { "cultName", "cultNoun", "cultNounPlural", "cultDivineBeing", "cultHolyRoom",
        "cultHolyRelic", "currentOutfit", "cultOutfit", "cultOutfitRear", "outfitColourNumber", "cultOutfitColour",
        "currentHat", "cultHat", "cultHatRear", "hatColourNumber", "cultHatColour", "currentSymbol",
        "cultSymbolColour", "currentSymbolColour", "currentRelic", "relicSprite", "idolRelicSprite", "relicBaseSize",
        "relicBase", "relicBaseColour" };
    // text globals -> the input box object that shows them
    static const std::pair<const char*, const char*> kCultTextBoxes[] = { { "cultName", "obj_cultName" },
        { "cultNoun", "obj_cultNoun" }, { "cultNounPlural", "obj_cultNounPlural" },
        { "cultDivineBeing", "obj_cultDivineBeing" }, { "cultHolyRoom", "obj_cultHolyRoom" },
        { "cultHolyRelic", "obj_cultHolyRelic" } };

    struct CultCoop
    {
        bool meInRoom = false, peerInRoom = false;
        bool haveSnapshot = false; // guest: the host's full set has arrived for this visit
        bool needFull = false;     // host: send everything on the next tick
        bool collabEditor = false; // guest: the editor was opened to design the cult together
        bool meInIntro = false, peerInIntro = false; // the opening cutscene (rm_intro)
        bool followIntro = false;  // guest: watching the cutscene because the host started it
        DWORD followSince = 0, peerActiveAt = 0;
        int objIntro = -1, objIntroText = -1, scrRoomLoad = -1, roomIntro = -1, objStartGame = -1, scrIntroCult = -1;
        bool startHeld = false;    // host: the start button is held back while the guest watches the cutscene
        std::unordered_map<std::string, Value> last;
        int objNpcPreview = -1, scrCultistCreate = -1, scrSetText = -1, roomMenu = -1;
        std::vector<std::pair<std::string, int>> boxes;
    } g_cultCo;

    bool SameValue(const Value& a, const Value& b)
    {
        return a.valid == b.valid && a.isStr == b.isStr && (a.isStr ? a.str == b.str : a.num == b.num);
    }

    std::string CultFile()
    {
        std::string f = LeaderFile();
        return f.substr(0, f.find_last_of('\\') + 1) + "cult.txt";
    }

    void SaveCultFile()
    {
        std::ofstream f(CultFile());
        f << "#cult1\n";
        char num[64];
        for (auto name : kCultSync)
        {
            auto it = g_cultCo.last.find(name);
            if (it == g_cultCo.last.end() || !it->second.valid)
                continue;
            const Value& v = it->second;
            if (v.isStr)
            {
                std::string s;
                for (char c : v.str)
                    s += c == '\n' ? std::string("\\n") : c == '\r' ? std::string("\\r") : c == '\\' ? std::string("\\\\") : std::string(1, c);
                f << name << "\tS\t" << s << "\n";
            }
            else
            {
                snprintf(num, sizeof(num), "%.17g", v.num);
                f << name << "\tR\t" << num << "\n";
            }
        }
    }

    void SendCult(bool full, const std::vector<std::pair<std::string, Value>>& entries)
    {
        net::Writer w;
        w.u8(g_cultCo.meInRoom ? 1 : g_cultCo.meInIntro ? 2 : 0);
        w.u8(full ? 1 : 0);
        w.u32((uint32_t)entries.size());
        for (auto& [name, v] : entries)
        {
            w.str(name);
            w.u8(v.isStr ? 1 : 0);
            if (v.isStr) w.str(v.str); else w.f64(v.num);
        }
        g_link.Send(net::MSG_CULT, w.buf);
    }

    void RunScriptAs(int32_t inst, int script, std::vector<RValue> args)
    {
        gm::CInstance* self = g_findInstance ? g_findInstance(inst) : nullptr;
        if (!self || script < 0 || !g_lead.script_execute)
            return;
        args.insert(args.begin(), gm::Real(script));
        RValue res = gm::Undefined();
        g_lead.script_execute(&res, self, self, (int)args.size(), args.data());
    }

    void ForEachInstance(int obj, const std::function<void(int32_t)>& fn)
    {
        for (int i = 0, n = CountOf(obj); i < n; i++)
        {
            RValue fa[2] = { gm::Real(obj), gm::Real(i) };
            RValue id = gm::Call(g_api.instance_find, 2, fa);
            if (id.isNumber() && id.asNumber() >= 0)
                fn((int32_t)id.asNumber());
        }
    }

    void ApplyCult(const std::vector<uint8_t>& data)
    {
        net::Reader r(data);
        uint8_t state = r.u8();
        bool peerIn = state == 1, full = r.u8() != 0;
        uint32_t n = r.u32();
        if (!r.ok())
            return;
        if (state)
            g_cultCo.peerActiveAt = GetTickCount();
        if ((state == 2) != g_cultCo.peerInIntro)
            Log("cult: the other player %s the opening cutscene\n", state == 2 ? "started" : "left");
        g_cultCo.peerInIntro = state == 2;
        if (peerIn && !g_cultCo.peerInRoom && g_cfg.isHost)
            g_cultCo.needFull = true;
        if (peerIn != g_cultCo.peerInRoom)
            Log("cult: the other player %s the cult-creation room\n", peerIn ? "entered" : "left");
        g_cultCo.peerInRoom = peerIn;
        if (!g_cultCo.meInRoom || n == 0)
            return;
        bool looks = false;
        std::vector<std::string> texts;
        for (uint32_t i = 0; i < n && r.ok(); i++)
        {
            std::string name = r.str();
            Value v;
            v.valid = true;
            v.isStr = r.u8() != 0;
            if (v.isStr) v.str = r.str(); else v.num = r.f64();
            if (!r.ok())
                break;
            WriteGlobal(name, v);
            g_cultCo.last[name] = v;
            if (name.find("Outfit") != std::string::npos || name.find("Hat") != std::string::npos ||
                name == "outfitColourNumber" || name == "hatColourNumber")
                looks = true;
            if (v.isStr)
                texts.push_back(name);
        }
        if (full)
            g_cultCo.haveSnapshot = true;
        // The room's own controls keep their state in instances: refresh what they show.
        if (looks && g_cultCo.objNpcPreview >= 0)
            ForEachInstance(g_cultCo.objNpcPreview, [](int32_t id) { RunScriptAs(id, g_cultCo.scrCultistCreate, {}); });
        for (auto& name : texts)
            for (auto& [global, obj] : g_cultCo.boxes)
                if (global == name && obj >= 0)
                    ForEachInstance(obj, [&](int32_t id) {
                        RValue txt = gm::Undefined();
                        gm::RefString rs;
                        RValue ga[2] = { gm::Real(id), gm::TempString(rs, "txt") };
                        txt = gm::Call(g_api.variable_instance_get, 2, ga);
                        if (txt.isNumber())
                            RunScriptAs(id, g_cultCo.scrSetText, { txt, gm::PersistentString(g_cultCo.last[name].str) });
                    });
        if (!g_cfg.isHost)
            SaveCultFile();
    }

    void CultCoopTick()
    {
        if (!g_lead.ready)
            return;
        if (g_cultCo.objNpcPreview < 0)
        {
            g_cultCo.objNpcPreview = AssetIndex("obj_npcPreview");
            g_cultCo.scrCultistCreate = AssetIndex("scr_cultistCreate");
            g_cultCo.scrSetText = AssetIndex("input_text_set_text");
            g_cultCo.roomMenu = AssetIndex("rm_start");
            g_cultCo.objIntro = AssetIndex("cont_intro");
            g_cultCo.objIntroText = AssetIndex("cont_introText");
            g_cultCo.scrRoomLoad = AssetIndex("scr_roomLoad");
            g_cultCo.roomIntro = AssetIndex("rm_intro");
            g_cultCo.scrIntroCult = AssetIndex("scr_cultDefaults_introCult");
            g_cultCo.objStartGame = AssetIndex("obj_startGame");
            for (auto& [global, obj] : kCultTextBoxes)
                g_cultCo.boxes.emplace_back(global, AssetIndex(obj));
        }
        bool inRoom = CountOf(g_lead.objLeaderPreview) > 0;
        static DWORD lastPresence = 0;
        DWORD now = GetTickCount();
        bool inIntro = (g_cultCo.objIntro >= 0 && CountOf(g_cultCo.objIntro) > 0) ||
            (g_cultCo.objIntroText >= 0 && CountOf(g_cultCo.objIntroText) > 0);
        if (inIntro != g_cultCo.meInIntro)
        {
            g_cultCo.meInIntro = inIntro;
            lastPresence = 0; // tell the other player right away
            Log("cult: %s the opening cutscene\n", inIntro ? "in" : "out of");
        }
        if (inRoom != g_cultCo.meInRoom)
        {
            g_cultCo.meInRoom = inRoom;
            g_cultCo.last.clear();
            g_cultCo.haveSnapshot = false;
            if (g_cfg.isHost && inRoom)
                g_cultCo.needFull = true;
            Log("cult: %s the cult-creation room\n", inRoom ? "entered" : "left");
        }
        if (!g_link.Connected() || now - g_cultCo.peerActiveAt > 4000)
            g_cultCo.peerInIntro = false; // gone, or silent: don't wait for it
        // Host: the game can't be started while the guest is still watching the opening cutscene.
        if (g_cfg.isHost && g_cultCo.objStartGame >= 0)
        {
            bool hold = inRoom && g_cultCo.peerInIntro;
            static gm::TRoutine activate = gm::Find("instance_activate_object");
            if (hold || (g_cultCo.startHeld && inRoom))
            {
                RValue a = gm::Real(g_cultCo.objStartGame);
                if (hold)
                    gm::Call(g_lead.instance_deactivate_object, 1, &a);
                else if (activate)
                    gm::Call(activate, 1, &a);
            }
            if (hold != g_cultCo.startHeld)
                Log("cult: start button %s\n", hold ? "held until the guest finishes the cutscene" : "available");
            g_cultCo.startHeld = hold;
        }
        if (!g_link.Connected())
        {
            g_cultCo.peerInRoom = false;
            return;
        }
        if (now - lastPresence > 1000)
        {
            lastPresence = now;
            SendCult(false, {});
        }
        if (!inRoom || !g_cultCo.peerInRoom)
            return;
        // The guest only joins in once it has the host's set (otherwise its room defaults would win).
        if (!g_cfg.isHost && !g_cultCo.haveSnapshot)
            return;
        std::vector<std::pair<std::string, Value>> changed;
        for (auto name : kCultSync)
        {
            Value v = ReadGlobal(name);
            if (!v.valid)
                continue;
            auto it = g_cultCo.last.find(name);
            if (g_cultCo.needFull || it == g_cultCo.last.end() || !SameValue(it->second, v))
            {
                changed.emplace_back(name, v);
                g_cultCo.last[name] = v;
            }
        }
        bool full = g_cultCo.needFull;
        g_cultCo.needFull = false;
        if (!changed.empty())
        {
            SendCult(full, changed);
            if (!g_cfg.isHost)
                SaveCultFile();
        }
    }

    // Client, main menu: open the trimmed-down customisation room the first time (no saved design) or on F6.
    void ClientLeaderEditor(bool inGame, bool f6)
    {
        if (!g_lead.ready || g_cfg.isHost)
            return;
        bool inEditor = CountOf(g_lead.objLeaderPreview) > 0;
        // Only from the main menu once it has settled: earlier (splash/boot) the UI globals the customisation
        // room needs don't exist yet and its Create events fail.
        static DWORD menuSince = 0;
        bool atMenu = !inGame && !inEditor && CountOf(g_lead.objMainMenu) > 0;
        if (!atMenu)
            menuSince = 0;
        else if (!menuSince)
            menuSince = GetTickCount();
        bool menuSettled = atMenu && GetTickCount() - menuSince > 2000;
        // First time: wait for the host's save (it carries the cult to show as a guide), at most 20 s.
        bool firstTimeReady = g_saveReceived || (menuSince && GetTickCount() - menuSince > 20000);
        // The host started a new game and is watching the opening cutscene: watch it too. At its end the game
        // itself takes the guest to the cult-creation room, where both design the cult together.
        if (g_cultCo.followIntro && atMenu && GetTickCount() - g_cultCo.followSince > 8000)
            g_cultCo.followIntro = false; // back at the menu (cutscene aborted or never loaded)
        if (!g_lead.editing && !g_cultCo.followIntro && menuSettled && g_link.Connected() && g_cultCo.peerInIntro &&
            g_cultCo.scrRoomLoad >= 0 && g_cultCo.roomIntro >= 0)
        {
            RValue fa[2] = { gm::Real(g_lead.objMainMenu), gm::Real(0) };
            RValue btn = gm::Call(g_api.instance_find, 2, fa);
            if (btn.isNumber())
            {
                g_cultCo.followIntro = true;
                g_cultCo.followSince = GetTickCount();
                // What the menu's "Nueva partida" button does before the cutscene (obj_newGameButton Step).
                auto num = [](double d) { Value v; v.valid = true; v.num = d; return v; };
                Value tut = ReadGlobal("tutorialMode_active");
                bool tutorial = tut.valid && !tut.isStr && tut.num != 0;
                WriteGlobal("tutorialMode", num(tutorial ? 1 : 0));
                WriteGlobal("tutorialCompleted", num(tutorial ? 0 : 1));
                WriteGlobal("miniTutorial1Completed", num(tutorial ? 0 : 1));
                WriteGlobal("miniTutorial2Completed", num(tutorial ? 0 : 1));
                WriteGlobal("previousRoom", num(g_cultCo.roomMenu));
                Value lang = ReadGlobal("yd_lang_idx");
                if (lang.valid)
                    WriteGlobal("save_file_language", lang);
                Crumb("scr_cultDefaults_introCult for the guest");
                Log("cult: guest preparing the cutscene\n");
                RunScriptAs((int32_t)btn.asNumber(), g_cultCo.scrIntroCult, {});
                Crumb("scr_roomLoad(rm_intro) for the guest");
                RunScriptAs((int32_t)btn.asNumber(), g_cultCo.scrRoomLoad, { gm::Real(g_cultCo.roomIntro) });
                Log("cult: host started the opening cutscene, guest follows\n");
                return;
            }
        }
        if (g_cultCo.followIntro && inEditor && !g_lead.editing)
        {
            // The cutscene ended into the cult-creation room: it becomes the shared editor.
            g_cultCo.followIntro = false;
            g_lead.editing = true;
            g_lead.sawEditor = false;
            g_cultCo.collabEditor = true;
            g_lead.hostCult.clear();
            Log("cult: cutscene over, designing the cult together\n");
        }
        // The host is designing a new cult: join in.
        bool collab = g_link.Connected() && g_cultCo.peerInRoom;
        if (!g_lead.editing && menuSettled && (f6 || collab || (g_lead.look.empty() && !g_lead.promptedOnce && firstTimeReady)))
        {
            g_lead.promptedOnce = true;
            g_lead.editing = true;
            g_lead.sawEditor = false;
            g_cultCo.collabEditor = collab;
            LoadHostCult();
            if (collab)
                g_lead.hostCult.clear(); // nothing locked: the cult is edited live together
            // Host's cult (locked) and the host leader's clothes (a starting point) before the room's Create
            // events read them.
            for (auto& [name, v] : g_lead.hostCult)
                WriteGlobal(name, v);
            if (g_lead.look.empty())
                for (auto& [name, v] : g_lead.hostStart)
                    WriteGlobal(name, v);
            // The customisation room expects the UI colour palette that the game only sets up once a game starts
            // (cont_main → scr_reload_colour_palette). Run it first, in the context of the menu's own button.
            if (g_lead.scrPalette >= 0)
            {
                RValue fa[2] = { gm::Real(g_lead.objMainMenu), gm::Real(0) };
                RValue btn = gm::Call(g_api.instance_find, 2, fa);
                gm::CInstance* self = btn.isNumber() ? g_findInstance((int)btn.asNumber()) : nullptr;
                if (self)
                {
                    RValue sargs[1] = { gm::Real(g_lead.scrPalette) };
                    RValue res = gm::Undefined();
                    Crumb("scr_reload_colour_palette before leader editor");
                    g_lead.script_execute(&res, self, self, 1, sargs);
                }
            }
            // Only "Nueva partida" (or the cutscene) sets this; the room's preset buttons read it in their
            // first Draw, before we get to deactivate them.
            if (!ReadGlobal("defaultCultNumber").valid)
            {
                Value zero;
                zero.valid = true;
                zero.num = 0;
                WriteGlobal("defaultCultNumber", zero);
            }
            RValue r = gm::Real(g_lead.roomCultSettings);
            gm::Call(g_lead.room_goto, 1, &r);
            Log("leader editor: opened\n");
            return;
        }
        if (!g_lead.editing)
            return;
        if (inEditor)
        {
            // Designing together and the host left the room (started the game or went back): back to the menu.
            // (A grace period: the host may still be in the cutscene, or between rooms.)
            if (g_cultCo.collabEditor && g_lead.sawEditor && !g_cultCo.peerInRoom && !g_cultCo.peerInIntro &&
                GetTickCount() - g_cultCo.peerActiveAt > 2500 && g_cultCo.roomMenu >= 0)
            {
                CaptureLeaderLook();
                RValue rm = gm::Real(g_cultCo.roomMenu);
                gm::Call(g_lead.room_goto, 1, &rm);
                Log("cult: host left the cult room, guest back to the menu\n");
                return;
            }
            if (!g_lead.sawEditor && !g_lead.hostCult.empty())
            {
                // The room's Create derived its own indices from the host's values: lock those too.
                for (auto name : { "currentOutfit", "currentHat", "outfitColourNumber", "hatColourNumber" })
                {
                    Value v = ReadGlobal(name);
                    if (v.valid)
                        g_lead.hostCult.emplace_back(name, v);
                }
            }
            g_lead.sawEditor = true;
            for (int obj : g_lead.hideObjs)
            {
                RValue a = gm::Real(obj);
                gm::Call(g_lead.instance_deactivate_object, 1, &a);
            }
            if (!g_lead.hostCult.empty())
            {
                // Read-only guide: whatever the guest clicks in the cult panels snaps back to the host's choice.
                for (auto& [name, v] : g_lead.hostCult)
                    WriteGlobal(name, v);
            }
            else if (!g_cultCo.collabEditor)
            {
                for (int obj : g_lead.cultObjs)
                {
                    RValue a = gm::Real(obj);
                    gm::Call(g_lead.instance_deactivate_object, 1, &a);
                }
            }
            for (int obj : g_lead.hostCult.empty() && !g_cultCo.collabEditor ? g_lead.invisibleObjs : std::vector<int>{})
            {
                for (int i = 0, n = CountOf(obj); i < n; i++)
                {
                    RValue fa[2] = { gm::Real(obj), gm::Real(i) };
                    RValue id = gm::Call(g_api.instance_find, 2, fa);
                    if (id.isNumber())
                        InstSet((int32_t)id.asNumber(), "visible", 0);
                }
            }
            static DWORD lastCapture = 0;
            if (GetTickCount() - lastCapture > 300)
            {
                lastCapture = GetTickCount();
                CaptureLeaderLook(); // keep the latest choice: leaving the room may reset the globals
            }
        }
        else if (g_lead.sawEditor)
        {
            g_lead.editing = false;
            Log("leader editor: closed, design saved (%zu values)\n", g_lead.look.size());
        }
    }

    // Client, in game: give the shared leader the guest's look on this screen only.
    void ClientApplyLeaderLook()
    {
        if (!g_lead.ready || g_cfg.isHost || g_lead.look.empty())
            return;
        RValue args[2] = { gm::Real(g_lead.objLeader), gm::Real(0) };
        RValue r = gm::Call(g_api.instance_find, 2, args);
        if (!r.isNumber())
            return;
        int32_t leader = (int32_t)r.asNumber();
        if (leader < 0 || leader == g_lead.appliedTo || !g_localToHost.count(leader))
            return;
        // Just the variables the game itself computed for the design (no game code is run here), plus the
        // drawn copies the leader derives from them (scr_leaderCreate / scr_setBodyVariables do this in game:
        // body = staffBody, hat = staffHat, face = faceNormal...), which the preview doesn't carry.
        Crumb("applying guest look to leader #%d", leader);
        auto set = [&](const std::string& name, const Value& v) {
            gm::RefString rs;
            RValue args[3] = { gm::Real(leader), gm::TempString(rs, name.c_str()),
                v.isStr ? gm::PersistentString(v.str) : gm::Real(v.num) };
            gm::Call(g_api.variable_instance_set, 3, args);
        };
        static const std::pair<const char*, const char*> derived[] = { { "staffBody", "body" },
            { "staffBodyRear", "bodyRear" }, { "staffHat", "hat" }, { "staffHatRear", "hatRear" },
            { "faceNormal", "face" } };
        std::unordered_set<std::string> present;
        for (auto& [name, v] : g_lead.look)
        {
            set(name, v);
            present.insert(name);
        }
        for (auto& [from, to] : derived)
        {
            if (present.count(to))
                continue; // the game computed it itself (e.g. hair swapped under a hat): keep that
            for (auto& [name, v] : g_lead.look)
                if (name == from)
                    set(to, v);
        }
        g_lead.appliedTo = leader;
        Log("leader look: applied the guest's design to leader #%d\n", leader);
    }

    // Client: host updates must not undo the guest's look on the leader, nor may it be reported back.
    bool IsProtectedLookVar(int32_t local, const std::string& name)
    {
        return local == g_lead.appliedTo && g_lead.lookVars.count(name) > 0;
    }

    void StripProtectedLook(int32_t local, std::vector<VarEntry>& es)
    {
        if (local != g_lead.appliedTo)
            return;
        es.erase(std::remove_if(es.begin(), es.end(), [&](const VarEntry& e) { return g_lead.lookVars.count(e.name) > 0; }),
            es.end());
    }

    // ---------------------------------------------------------------- save transfer

    // "auto": the most recently written game save — what the main menu's "Continuar" loads.
    FILETIME g_sentSaveTime{};

    FILETIME SaveTime(const std::string& name)
    {
        WIN32_FILE_ATTRIBUTE_DATA a{};
        if (name.empty() || !GetFileAttributesExA((SaveDir() + name).c_str(), GetFileExInfoStandard, &a))
            return FILETIME{};
        return a.ftLastWriteTime;
    }

    std::string PickSaveToShare()
    {
        if (Lower(g_cfg.shareSave) != "auto")
            return g_cfg.shareSave;
        static const char* candidates[] = { "AutoSave.sav", "QuickSave.sav", "SaveGame1.sav", "SaveGame2.sav",
            "SaveGame3.sav", "SaveGame4.sav", "SaveGame5.sav" };
        std::string best;
        FILETIME bestTime{};
        for (auto c : candidates)
        {
            WIN32_FILE_ATTRIBUTE_DATA a;
            if (!GetFileAttributesExA((SaveDir() + c).c_str(), GetFileExInfoStandard, &a))
                continue;
            if (best.empty() || CompareFileTime(&a.ftLastWriteTime, &bestTime) > 0)
            {
                best = c;
                bestTime = a.ftLastWriteTime;
            }
        }
        return best;
    }

    void SendSave()
    {
        std::string name = PickSaveToShare();
        std::string path = SaveDir() + name;
        std::ifstream f(path, std::ios::binary);
        if (name.empty() || !f)
        {
            Log("save: nothing to share (%s)\n", path.c_str());
            return;
        }
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        net::Writer w;
        w.str(name);
        w.u32((uint32_t)bytes.size());
        w.raw(bytes.data(), bytes.size());
        g_link.Send(net::MSG_SAVE_FILE, w.buf);
        g_sentSaveTime = SaveTime(name);
        Log("save: sent %s (%zu bytes)\n", path.c_str(), bytes.size());
    }

    void ReceiveSave(const std::vector<uint8_t>& data)
    {
        net::Reader r(data);
        std::string from = r.str();
        uint32_t n = r.u32();
        if (!r.ok() || data.size() < n)
            return;
        std::string dir = SaveDir();
        std::string target = dir + g_cfg.receiveSaveAs;
        // One backup only: the guest's own slot as it was before the first transfer. Later transfers just
        // overwrite the host's previous copy (a timestamped backup per connection piled up ~9 MB each).
        std::string bak = target + ".backup";
        if (GetFileAttributesA(target.c_str()) != INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesA(bak.c_str()) == INVALID_FILE_ATTRIBUTES)
        {
            MoveFileA(target.c_str(), bak.c_str());
            Log("save: existing %s backed up as %s\n", target.c_str(), bak.c_str());
        }
        std::ofstream f(target, std::ios::binary);
        f.write(reinterpret_cast<const char*>(data.data() + data.size() - n), n);
        g_saveReceived = true;
        Log("save: received host's %s (%u bytes) -> %s. Load it from the menu.\n", from.c_str(), n, target.c_str());
    }

    // ---------------------------------------------------------------- sync control

    void SetSync(bool on, bool notifyPeer)
    {
        if (on == g_syncOn)
            return;
        g_syncOn = on;
        g_syncStartedAt = GetTickCount();
        g_globalCursor = 0;
        if (on)
        {
            for (auto& gd : g_globalDs)
            {
                gd.lastHash = 0;
                gd.lastLen = 0;
                gd.seeded = false;
                gd.engine = g_presetEngine.count(gd.name) > 0;
                gd.sentBase.clear();
                gd.recvBase.clear();
            }
            if (g_cfg.isHost)
            {
                std::fill(g_globalLast.begin(), g_globalLast.end(), Value{}); // full resend
                g_varCache.clear();
                g_instSent.clear();
                g_lastIdsSent = 0;
            }
            else
            {
                g_hostToLocal.clear();
                g_localToHost.clear();
                g_clientVarKnown.clear();
                g_lead.appliedTo = -1;
                g_engineVarNames.clear();
                g_npcLocals.clear();
                g_clientCreatePending.clear();
                g_pendingFull.clear();
                g_mirrorCreated.clear();
                g_preexisting.clear();
                g_firstSnapshotApplied = false;
                for (auto& s : CollectInstances())
                    g_preexisting.insert(s.id);
                std::fill(g_globalSeeded.begin(), g_globalSeeded.end(), false);
                for (size_t i = 0; i < g_globalNames.size(); i++)
                    g_globalEngine[i] = g_presetEngine.count(g_globalNames[i]) > 0;
            }
        }
        Log("sync %s\n", on ? "ON" : "OFF");
        if (notifyPeer)
        {
            net::Writer w;
            w.u8(on ? 1 : 0);
            g_link.Send(net::MSG_SYNC_STATE, w.buf);
        }
    }

    void HandleMessages()
    {
        net::Message m;
        while (g_link.Poll(m))
        {
            switch (m.type)
            {
            case net::MSG_HELLO:
            {
                net::Reader r(m.data);
                Log("peer hello: %s\n", r.str().c_str());
                break;
            }
            case net::MSG_IN_GAME:
                g_peerInGame = !m.data.empty() && m.data[0] != 0;
                Log("peer is %s\n", g_peerInGame ? "in a loaded game" : "in the menu");
                break;
            case net::MSG_SYNC_STATE:
                SetSync(!m.data.empty() && m.data[0] != 0, false);
                break;
            case net::MSG_GLOBALS:
                if (!g_cfg.isHost && g_syncOn) ApplyGlobals(m.data);
                break;
            case net::MSG_CLIENT_GLOBALS:
                if (g_cfg.isHost && g_syncOn) ApplyGlobals(m.data);
                break;
            case net::MSG_INSTANCES:
                if (!g_cfg.isHost && g_syncOn) ApplyInstances(m.data);
                break;
            case net::MSG_SAVE_FILE:
                if (!g_cfg.isHost) ReceiveSave(m.data);
                break;
            case net::MSG_INST_REQUEST:
                if (g_cfg.isHost && g_syncOn && g_deepCopyOk)
                {
                    net::Reader r(m.data);
                    uint32_t n = r.u32();
                    for (uint32_t k = 0; k < n && r.ok(); k++)
                        SendInstanceFull(r.i32());
                }
                break;
            case net::MSG_CULT:
                ApplyCult(m.data);
                break;
            case net::MSG_CURSOR:
                ApplyCursor(m.data);
                break;
            case net::MSG_INST_IDS:
                if (!g_cfg.isHost && g_syncOn) ApplyInstanceIds(m.data);
                break;
            case net::MSG_CLIENT_INST_VARS:
                if (g_cfg.isHost && g_syncOn && g_deepCopyOk) ApplyClientInstanceVars(m.data);
                break;
            case net::MSG_INST_FULL:
                if (!g_cfg.isHost && g_syncOn) ApplyInstanceFull(m.data);
                break;
            case net::MSG_INST_VARS:
                if (!g_cfg.isHost && g_syncOn) ApplyVarDiffs(m.data);
                break;
            case net::MSG_CLIENT_CREATE:
                if (g_cfg.isHost && g_syncOn && g_deepCopyOk) ApplyClientCreate(m.data);
                break;
            case net::MSG_CREATE_ACK:
                if (!g_cfg.isHost && g_syncOn) ApplyCreateAck(m.data);
                break;
            case net::MSG_DS_GLOBALS:
                if (g_syncOn && g_deepCopyOk) ApplyGlobalDs(m.data, false);
                break;
            case net::MSG_DS_DELTA:
                if (g_syncOn && g_deepCopyOk) ApplyGlobalDs(m.data, true);
                break;
            case net::MSG_DS_RESYNC:
                if (g_syncOn && g_deepCopyOk) ResendGlobalDs(m.data);
                break;
            }
        }
    }

    bool KeyPressed(int vk)
    {
        static bool down[256];
        SHORT state = GetAsyncKeyState(vk);
        bool now = (state & 0x8000) != 0 || (state & 1) != 0; // bit 0: pressed since last poll (short taps)
        bool fg = false;
        HWND f = GetForegroundWindow();
        DWORD pid = 0;
        if (f) GetWindowThreadProcessId(f, &pid);
        fg = pid == GetCurrentProcessId();
        bool pressed = now && !down[vk] && fg;
        down[vk] = now;
        return pressed;
    }

    // The game's own visible top-level window (not Aurie's console), focused or not.
    BOOL CALLBACK FindGameWindow(HWND h, LPARAM)
    {
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        char cls[64] = {};
        GetClassNameA(h, cls, sizeof(cls));
        if (pid == GetCurrentProcessId() && IsWindowVisible(h) && strcmp(cls, "ConsoleWindowClass") != 0 &&
            GetWindow(h, GW_OWNER) == nullptr)
        {
            g_gameWnd = h;
            return FALSE;
        }
        return TRUE;
    }

    void UpdateTitle()
    {
        if (!g_gameWnd)
        {
            EnumWindows(FindGameWindow, 0);
            if (!g_gameWnd)
                return;
        }
        // Tells each player what to do next.
        const wchar_t* state;
        bool connected = g_link.Connected();
        if (g_cfg.isHost)
        {
            if (!connected) state = L"esperando a tu compañero/a…";
            else if (g_syncOn) state = L"jugando juntos";
            else if (!g_peerInGame && InGame()) state = L"¿partida nueva? guárdala y se le envía sola a tu compañero/a";
            else if (!g_peerInGame) state = L"conectado · partida enviada · «Continuar», o «Nueva partida» y guárdala";
            else state = L"tu compañero/a está listo · carga con «Continuar»";
        }
        else
        {
            if (g_lead.editing) state = L"diseña tu líder y pulsa «Atrás» para guardarlo";
            else if (!connected) state = L"conectando con el anfitrión…";
            else if (g_syncOn) state = L"jugando juntos";
            else if (g_reportedInGame == 1) state = L"esperando a que el anfitrión cargue su partida…";
            else if (g_saveReceived) state = L"partida recibida · «Cargar partida» → ranura 5";
            else state = L"conectado · esperando la partida del anfitrión…";
        }
        bool menuHint = !g_cfg.isHost && g_lead.ready && !g_lead.editing && !g_syncOn && g_reportedInGame != 1;
        wchar_t t[256];
        _snwprintf(t, 256, L"Honey, I Joined a Cult  [HoneyCoop %ls: %ls]%ls", g_cfg.isHost ? L"anfitrión" : L"invitado", state,
            menuHint ? L"  (F6 = cambiar tu líder)" : L"");
        t[255] = 0;
        std::string key(reinterpret_cast<const char*>(t), wcslen(t) * sizeof(wchar_t));
        if (g_lastTitle != key)
        {
            g_lastTitle = key;
            SetWindowTextW(g_gameWnd, t);
        }
    }

    void Tick()
    {
        if (!g_apiReady)
        {
            if (gm::FunctionCount() < 2000)
                return;
            g_apiReady = g_api.Resolve();
            Log("api resolve with %d functions: %s\n", gm::FunctionCount(), g_apiReady ? "ok" : "MISSING FUNCTIONS");
            if (!g_apiReady)
                return;
            g_deepCopyOk = g_api.ResolveDeepCopy();
            Log("deep-copy api (variable_instance_get_names, array_get, ds_*_read/write): %s\n", g_deepCopyOk ? "ok" : "MISSING");
        }

        DWORD now = GetTickCount();

        // Assets are only usable once the game has started running its own code; its globals appearing
        // is the signal (asset_get_index crashes if called right after the functions get registered).
        static bool gameStarted = false;
        static DWORD apiReadyAt = now;
        static DWORD lastStartCheck = 0;
        if (!gameStarted)
        {
            if (now - apiReadyAt < 3000 || now - lastStartCheck < 1000)
                return;
            lastStartCheck = now;
            if (!GuardedGameReady())
                return;
            gameStarted = true;
            Log("game started (global.day exists), resolving instance parents\n");
            for (auto& name : g_cfg.instanceParents)
            {
                Log("asset_get_index(%s)...\n", name.c_str());
                int idx = AssetIndex(name);
                Log("instance parent %s -> %d\n", name.c_str(), idx);
                if (idx >= 0)
                {
                    g_parentObjs.push_back(idx);
                    g_parentBuildable.push_back(name.find("npc") == std::string::npos && name.find("Npc") == std::string::npos);
                }
            }
            g_timerObj = AssetIndex("obj_timer");
            g_loadObj = AssetIndex("cont_load");
            g_loaderParentObj = AssetIndex("cont_loader_parent");
            ResolveCursorApi();
            // Our own light, outlined arrow (honeycoop\cursor.png) so the tint gives the true colour; the game's
            // cursor is yellow and any tint on it turns dark or green. Falls back to the game's sprite.
            if (gm::TRoutine sprite_add = gm::Find("sprite_add"))
            {
                std::string png = g_dir + "cursor.png";
                if (GetFileAttributesA(png.c_str()) != INVALID_FILE_ATTRIBUTES)
                {
                    RValue args[6] = { gm::PersistentString(png), gm::Real(1), gm::Real(0), gm::Real(0), gm::Real(2), gm::Real(2) };
                    RValue spr = gm::Call(sprite_add, 6, args);
                    if (spr.isNumber() && spr.asNumber() >= 0)
                        g_cursorSpriteAsset = (int)spr.asNumber();
                }
            }
            if (g_cursorSpriteAsset < 0)
                g_cursorSpriteAsset = AssetIndex("spr_mouseCursor_standard");
            Log("cursor sprite: %d\n", g_cursorSpriteAsset);
            SetupLeaderLook();
            if (g_cursorSpriteAsset < 0)
                g_cur.ok = false;
            Log("in-game markers: obj_timer -> %d, cont_load -> %d, cont_loader_parent -> %d\n",
                g_timerObj, g_loadObj, g_loaderParentObj);
            // Aurie's debug console would sit on top of the game for the players: hide it.
            if (HWND console = GetConsoleWindow())
                ShowWindow(console, SW_HIDE);
        }
        static bool wasConnected = false;
        bool connectedNow = g_link.Connected();
        if (connectedNow && !wasConnected)
        {
            net::Writer w;
            w.str(g_cfg.isHost ? "host" : "client");
            g_link.Send(net::MSG_HELLO, w.buf);
            g_peerInGame = false;
            g_reportedInGame = -1;
            // Host still in the menu: hand the save over right away so both load the same file.
            if (g_cfg.isHost && !InGame())
                SendSave();
        }
        wasConnected = connectedNow;

        // Auto sync: on while both sides have a save loaded, off when either goes back to the menu.
        // (Starting in the menu would make the client treat its whole loaded save as new builds.)
        static DWORD lastInGameCheck = 0;
        if (connectedNow && now - lastInGameCheck > 500)
        {
            lastInGameCheck = now;
            bool inGame = InGame();
            if (!g_cfg.isHost && (int)inGame != g_reportedInGame)
            {
                g_reportedInGame = inGame;
                net::Writer w;
                w.u8(inGame ? 1 : 0);
                g_link.Send(net::MSG_IN_GAME, w.buf);
                Log("client: %s\n", inGame ? "save loaded, ready to sync" : "in the menu");
            }
            if (g_cfg.isHost && g_cfg.autoSync)
            {
                bool want = inGame && g_peerInGame;
                if (want != g_syncOn)
                    SetSync(want, true);
            }
        }

        // The guest's leader editor works in the menu, connected or not.
        bool f6 = KeyPressed(VK_F6);
        static DWORD lastEditorCheck = 0;
        if (f6 || now - lastEditorCheck > 200)
        {
            lastEditorCheck = now;
            ClientLeaderEditor(CountOf(g_timerObj) > 0, f6);
        }
        static DWORD lastCultTick = 0;
        if (now - lastCultTick > 150)
        {
            lastCultTick = now;
            CultCoopTick();
        }

        if (KeyPressed(VK_F8))
            SetSync(!g_syncOn, true);
        if (g_cfg.isHost && KeyPressed(VK_F7) && g_link.Connected())
            SendSave();
        // The host saved again (e.g. a brand-new game) while the guest is still in the menu: resend it.
        static DWORD lastSaveCheck = 0;
        if (g_cfg.isHost && connectedNow && !g_peerInGame && now - lastSaveCheck > 1000)
        {
            lastSaveCheck = now;
            FILETIME t = SaveTime(PickSaveToShare());
            if ((t.dwLowDateTime || t.dwHighDateTime) && CompareFileTime(&t, &g_sentSaveTime) != 0)
            {
                Log("save: the host saved again, resending\n");
                SendSave();
            }
        }

        HandleMessages();

        if (now - g_lastStatusTick > 500)
        {
            g_lastStatusTick = now;
            UpdateTitle();
        }

        if (!g_syncOn || !g_link.Connected())
            return;

        if (!g_cfg.isHost && g_cfg.clientFreeze)
            WriteGlobal("gameSpeed", Value{ true, false, 0.0, {} });

        if (g_cfg.isHost && g_cfg.syncGlobals && now - g_lastGlobalsTick >= (DWORD)g_cfg.globalsIntervalMs)
        {
            g_lastGlobalsTick = now;
            ScanGlobals();
            if (g_deepCopyOk)
                ScanGlobalDs();
        }
        if (!g_cfg.isHost && g_cfg.syncGlobals)
            ClientTrackInput();
        if (!g_cfg.isHost)
        {
            static DWORD lastLook = 0;
            if (now - lastLook > 500)
            {
                lastLook = now;
                ClientApplyLeaderLook();
            }
        }
        if (g_cur.ok)
        {
            static DWORD lastCursor = 0;
            if (now - lastCursor >= 50)
            {
                lastCursor = now;
                SendCursor();
            }
            DrawRemoteCursor();
        }
        if (g_cfg.isHost && g_cfg.syncInstances && now - g_lastInstancesTick >= (DWORD)g_cfg.instancesIntervalMs)
        {
            g_lastInstancesTick = now;
            SendInstances();
        }

        static DWORD lastStats = 0;
        if (now - lastStats > 10000)
        {
            lastStats = now;
            Log("stats: globals sent %d applied %d | ds sent %d applied %d | instance moves %d | var changes sent %d applied %d\n",
                g_globalsSent, g_globalsApplied, g_dsSent, g_dsApplied, g_instancesApplied, g_varUpdatesSent, g_varUpdatesApplied);
        }
    }

    // ---------------------------------------------------------------- hooking

    typedef BOOL(WINAPI* PFN_PeekMessageW)(LPMSG, HWND, UINT, UINT, UINT);
    PFN_PeekMessageW g_origPeek = nullptr;

    BOOL WINAPI HookPeekMessageW(LPMSG msg, HWND hwnd, UINT fmin, UINT fmax, UINT remove)
    {
        static bool inTick = false;
        if (GetCurrentThreadId() == g_mainTid && !inTick)
        {
            inTick = true;
            Tick();
            Crumb("game code (outside the mod)");
            inTick = false;
        }
        return g_origPeek(msg, hwnd, fmin, fmax, remove);
    }

    bool HookIat(HMODULE mod, const char* dll, const char* func, void* hook, void** orig)
    {
        auto base = reinterpret_cast<char*>(mod);
        auto nt = reinterpret_cast<PIMAGE_NT_HEADERS>(base + reinterpret_cast<PIMAGE_DOS_HEADER>(base)->e_lfanew);
        auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        for (auto imp = reinterpret_cast<PIMAGE_IMPORT_DESCRIPTOR>(base + dir.VirtualAddress); imp->Name; imp++)
        {
            if (_stricmp(base + imp->Name, dll) != 0)
                continue;
            auto names = reinterpret_cast<PIMAGE_THUNK_DATA>(base + imp->OriginalFirstThunk);
            auto iat = reinterpret_cast<PIMAGE_THUNK_DATA>(base + imp->FirstThunk);
            for (; names->u1.AddressOfData; names++, iat++)
            {
                if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal))
                    continue;
                auto ibn = reinterpret_cast<PIMAGE_IMPORT_BY_NAME>(base + names->u1.AddressOfData);
                if (strcmp(reinterpret_cast<const char*>(ibn->Name), func) != 0)
                    continue;
                DWORD old;
                VirtualProtect(&iat->u1.Function, sizeof(void*), PAGE_READWRITE, &old);
                *orig = reinterpret_cast<void*>(iat->u1.Function);
                iat->u1.Function = reinterpret_cast<DWORD>(hook);
                VirtualProtect(&iat->u1.Function, sizeof(void*), old, &old);
                return true;
            }
        }
        return false;
    }

    DWORD FindMainThreadId()
    {
        DWORD pid = GetCurrentProcessId(), best = 0;
        ULONGLONG bestTime = ~0ULL;
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        THREADENTRY32 te{ sizeof(te) };
        for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te))
        {
            if (te.th32OwnerProcessID != pid)
                continue;
            HANDLE th = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, te.th32ThreadID);
            if (!th)
                continue;
            FILETIME c, e, k, u;
            if (GetThreadTimes(th, &c, &e, &k, &u))
            {
                ULONGLONG t = (ULONGLONG(c.dwHighDateTime) << 32) | c.dwLowDateTime;
                if (t < bestTime) { bestTime = t; best = te.th32ThreadID; }
            }
            CloseHandle(th);
        }
        CloseHandle(snap);
        return best;
    }

    void Init(HINSTANCE self)
    {
        InitializeCriticalSection(&g_logLock);
        char path[MAX_PATH];
        GetModuleFileNameA(self, path, MAX_PATH);
        g_dir = path;
        g_dir = g_dir.substr(0, g_dir.find_last_of("\\/") + 1) + "honeycoop\\";
        CreateDirectoryA(g_dir.c_str(), nullptr);
        // Keep the previous run's log (e.g. the one that ends in a crash) as honeycoop-anterior.log.
        MoveFileExA((g_dir + "honeycoop.log").c_str(), (g_dir + "honeycoop-anterior.log").c_str(), MOVEFILE_REPLACE_EXISTING);
        g_logFile = CreateFileA((g_dir + "honeycoop.log").c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);

        LoadConfig();
        Log("HoneyCoop starting: role=%s host_ip=%s port=%u client_freeze=%d\n",
            g_cfg.isHost ? "host" : "client", g_cfg.hostIp.c_str(), g_cfg.port, (int)g_cfg.clientFreeze);
        LoadHandleTypes();
        LoadEngineGlobals();
        LoadGlobalNames();

        AddVectoredExceptionHandler(0, CrashLogger);
        // Aurie opens a debug console before loading us; hide it at once so players never see a black window.
        if (HWND console = GetConsoleWindow())
            ShowWindow(console, SW_HIDE);
        char why[160];
        bool located = gm::LocateFunctionTable(why, sizeof(why));
        Log("function table: %s (%s)\n", located ? "located by pattern" : "NOT located, using built-in addresses", why);
        g_mainTid = FindMainThreadId();
        bool hooked = HookIat(GetModuleHandleW(nullptr), "USER32.dll", "PeekMessageW",
            reinterpret_cast<void*>(HookPeekMessageW), reinterpret_cast<void**>(&g_origPeek));
        Log("main thread %lu, PeekMessageW hook %s\n", g_mainTid, hooked ? "ok" : "FAILED");

        if (!g_link.Start(g_cfg.isHost, g_cfg.hostIp, g_cfg.port, &Log))
            Log("network start FAILED\n");
    }
}

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        Init(self);
    }
    return TRUE;
}
