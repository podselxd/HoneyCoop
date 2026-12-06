// HoneyCoop.exe: a self-contained launcher. The release zip (PowerShell launcher + mod files) is appended to
// this exe, followed by a trailer. On start the payload is unpacked to %LOCALAPPDATA%\HoneyCoop\app when its
// version differs from what is installed there, then the PowerShell launcher window is started.
#include <windows.h>
#include <shlobj.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace
{
    const char kMagic[8] = { 'H', 'C', 'O', 'O', 'P', 'P', 'K', '1' };

#pragma pack(push, 1)
    struct Trailer
    {
        char version[32];
        uint64_t payloadSize;
        char magic[8];
    };
#pragma pack(pop)

    void Fail(const wchar_t* msg)
    {
        MessageBoxW(nullptr, msg, L"HoneyCoop", MB_ICONERROR | MB_OK);
    }

    std::wstring Widen(const std::string& s)
    {
        int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
        std::wstring w(n ? n - 1 : 0, L'\0');
        if (n > 1)
            MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n);
        return w;
    }

    bool RunAndWait(std::wstring cmd)
    {
        STARTUPINFOW si{ sizeof(si) };
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
            return false;
        WaitForSingleObject(pi.hProcess, INFINITE);
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return code == 0;
    }

    std::string ReadSmallFile(const std::wstring& path)
    {
        FILE* f = _wfopen(path.c_str(), L"rb");
        if (!f)
            return {};
        char buf[64] = {};
        size_t n = fread(buf, 1, sizeof(buf) - 1, f);
        fclose(f);
        std::string s(buf, n);
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' '))
            s.pop_back();
        return s;
    }
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    // The self-update leaves the previous exe as HoneyCoop.exe.old (a running exe can't be replaced, only
    // renamed). Remove it; it may take a moment to be released by the old process.
    {
        std::wstring old = std::wstring(self) + L".old";
        for (int i = 0; i < 20 && GetFileAttributesW(old.c_str()) != INVALID_FILE_ATTRIBUTES && !DeleteFileW(old.c_str()); i++)
            Sleep(250);
    }

    FILE* f = _wfopen(self, L"rb");
    if (!f)
    {
        Fail(L"No pude leer HoneyCoop.exe.");
        return 1;
    }
    Trailer t{};
    _fseeki64(f, -(long long)sizeof(Trailer), SEEK_END);
    long long trailerPos = _ftelli64(f);
    if (fread(&t, sizeof(t), 1, f) != 1 || memcmp(t.magic, kMagic, 8) != 0 || t.payloadSize == 0 ||
        (long long)t.payloadSize > trailerPos)
    {
        fclose(f);
        Fail(L"Este HoneyCoop.exe está incompleto. Descárgalo de nuevo.");
        return 1;
    }
    t.version[sizeof(t.version) - 1] = 0;
    std::string version = t.version;

    wchar_t localAppData[MAX_PATH];
    SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, localAppData);
    std::wstring home = std::wstring(localAppData) + L"\\HoneyCoop";
    std::wstring app = home + L"\\app";
    CreateDirectoryW(home.c_str(), nullptr);

    if (ReadSmallFile(app + L"\\version.txt") != version)
    {
        std::wstring zip = home + L"\\payload.zip";
        FILE* out = _wfopen(zip.c_str(), L"wb");
        if (!out)
        {
            fclose(f);
            Fail(L"No pude escribir en tu carpeta de datos (LOCALAPPDATA).");
            return 1;
        }
        _fseeki64(f, trailerPos - (long long)t.payloadSize, SEEK_SET);
        std::vector<char> buf(1 << 20);
        uint64_t left = t.payloadSize;
        while (left)
        {
            size_t n = fread(buf.data(), 1, (size_t)std::min<uint64_t>(left, buf.size()), f);
            if (!n)
                break;
            fwrite(buf.data(), 1, n, out);
            left -= n;
        }
        fclose(out);
        if (left)
        {
            fclose(f);
            Fail(L"HoneyCoop.exe está dañado. Descárgalo de nuevo.");
            return 1;
        }
        std::wstring cmd = L"powershell.exe -NoProfile -ExecutionPolicy Bypass -Command \"Remove-Item -Recurse -Force -ErrorAction SilentlyContinue '" +
            app + L"'; Expand-Archive -Force -LiteralPath '" + zip + L"' -DestinationPath '" + app + L"'\"";
        if (!RunAndWait(cmd))
        {
            fclose(f);
            Fail(L"No pude descomprimir los archivos de HoneyCoop.");
            return 1;
        }
        DeleteFileW(zip.c_str());
        FILE* v = _wfopen((app + L"\\version.txt").c_str(), L"wb");
        if (v)
        {
            fwrite(version.data(), 1, version.size(), v);
            fclose(v);
        }
    }
    fclose(f);

    // CREATE_NO_WINDOW keeps the console away. No SW_HIDE here: Windows would apply it to the first window
    // the process shows, i.e. the launcher form itself.
    std::wstring cmd = L"powershell.exe -NoProfile -ExecutionPolicy Bypass -File \"" + app +
        L"\\HoneyCoop-Launcher.ps1\" -Version " + Widen(version) + L" -ExePath \"" + self + L"\"";
    // This exe has no console, so PowerShell would start without valid std handles and quit silently:
    // hand it NUL for all three.
    SECURITY_ATTRIBUTES sa{ sizeof(sa), nullptr, TRUE };
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
        OPEN_EXISTING, 0, nullptr);
    STARTUPINFOW si{ sizeof(si) };
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = si.hStdOutput = si.hStdError = nul;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
    {
        Fail(L"No pude abrir el launcher (PowerShell).");
        return 1;
    }
    CloseHandle(nul);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 0;
}
