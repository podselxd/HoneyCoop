// version.dll proxy: the game loads it from its own folder (VERSION.dll is not a KnownDLL), every export is
// forwarded to version_orig.dll (a copy of the system one), and HoneyCoop is loaded from mods\native\.
// This replaces Aurie, whose injection crashes the game on some Windows boots.
#include <windows.h>
#include <string>

static DWORD WINAPI LoadMod(LPVOID self)
{
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(static_cast<HMODULE>(self), path, MAX_PATH);
    std::wstring dir(path);
    dir.resize(dir.find_last_of(L"\\/") + 1);
    LoadLibraryW((dir + L"mods\\native\\honeycoop.dll").c_str());
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(self);
        // Not under the loader lock: the mod starts threads and hooks.
        if (HANDLE t = CreateThread(nullptr, 0, LoadMod, self, 0, nullptr))
            CloseHandle(t);
    }
    return TRUE;
}
