// New-session.cpp - Kill gms.exe & gss.exe, suspend attached conhost.exe
// Target: Windows 10/11 x64, MSVC C++20
// Build: cl /nologo /std:c++20 /EHsc /O2 /MT New-session.cpp /link ntdll.lib

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#include <winternl.h>
#include <iostream>
#include <string>
#include <vector>
#include <unordered_set>
#include <thread>
#include <chrono>
#include <algorithm>

#pragma comment(lib, "ntdll.lib")

typedef NTSTATUS(NTAPI* NtQueryInformationProcessFn)(
    HANDLE, PROCESSINFOCLASS, PVOID, ULONG, PULONG);
typedef LONG(NTAPI* NtSuspendProcessFn)(HANDLE);

struct PROCESS_BASIC_INFORMATION_EX {
    NTSTATUS ExitStatus;
    PPEB PebBaseAddress;
    ULONG_PTR AffinityMask;
    KPRIORITY BasePriority;
    ULONG_PTR UniqueProcessId;
    ULONG_PTR InheritedFromUniqueProcessId;
};

static DWORD get_parent_pid(DWORD pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return 0;
    PROCESS_BASIC_INFORMATION_EX pbi{};
    ULONG ret = 0;
    auto fn = (NtQueryInformationProcessFn)GetProcAddress(
        GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess");
    if (!fn) { CloseHandle(h); return 0; }
    NTSTATUS st = fn(h, ProcessBasicInformation, &pbi, sizeof(pbi), &ret);
    CloseHandle(h);
    if (st < 0) return 0;
    return (DWORD)pbi.InheritedFromUniqueProcessId;
}

static std::wstring get_process_name(DWORD pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return L"";
    wchar_t buf[MAX_PATH]{};
    DWORD size = MAX_PATH;
    std::wstring name;
    if (QueryFullProcessImageNameW(h, 0, buf, &size)) {
        std::wstring full(buf);
        auto pos = full.find_last_of(L"\\/");
        name = (pos == std::wstring::npos) ? full : full.substr(pos + 1);
    }
    CloseHandle(h);
    return name;
}

struct ProcInfo { DWORD pid; DWORD ppid; std::wstring name; };

static std::vector<ProcInfo> enumerate_processes() {
    std::vector<ProcInfo> out;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return out;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            out.push_back({pe.th32ProcessID, pe.th32ParentProcessID, pe.szExeFile});
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return out;
}

static bool kill_pid(DWORD pid) {
    HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
    if (!h) return false;
    BOOL ok = TerminateProcess(h, 1);
    CloseHandle(h);
    return ok != 0;
}

static bool suspend_pid(DWORD pid) {
    HANDLE h = OpenProcess(PROCESS_SUSPEND_RESUME, FALSE, pid);
    if (!h) return false;
    auto fn = (NtSuspendProcessFn)GetProcAddress(
        GetModuleHandleW(L"ntdll.dll"), "NtSuspendProcess");
    bool ok = fn && fn(h) >= 0;
    CloseHandle(h);
    return ok;
}

int main() {
    SetConsoleOutputCP(CP_UTF8);
    std::cout << "==== NEW SESSION: KILL GMS/GSS + SUSPEND CONHOST ====\n";

    std::unordered_set<DWORD> killed_gms_gss;
    std::unordered_set<DWORD> suspended_conhost;

    while (true) {
        auto procs = enumerate_processes();

        // 1. Kill gms.exe and gss.exe
        std::vector<DWORD> target_gms_gss;
        for (const auto& p : procs) {
            if (_wcsicmp(p.name.c_str(), L"gms.exe") == 0 ||
                _wcsicmp(p.name.c_str(), L"gss.exe") == 0) {
                target_gms_gss.push_back(p.pid);
            }
        }

        for (DWORD pid : target_gms_gss) {
            if (kill_pid(pid)) {
                killed_gms_gss.insert(pid);
                std::wcout << L"[KILL] PID=" << pid << L" name="
                           << get_process_name(pid) << L"\n";
            }
        }

        // 2. Suspend conhost.exe attached to killed gms/gss
        for (const auto& p : procs) {
            if (_wcsicmp(p.name.c_str(), L"conhost.exe") != 0) continue;
            if (suspended_conhost.count(p.pid)) continue;

            bool attached = false;
            if (killed_gms_gss.count(p.ppid)) {
                attached = true;
            } else {
                DWORD ppid = get_parent_pid(p.pid);
                for (const auto& q : procs) {
                    if (q.pid == ppid &&
                        (_wcsicmp(q.name.c_str(), L"gms.exe") == 0 ||
                         _wcsicmp(q.name.c_str(), L"gss.exe") == 0)) {
                        attached = true;
                        break;
                    }
                }
            }

            if (attached) {
                if (suspend_pid(p.pid)) {
                    suspended_conhost.insert(p.pid);
                    std::wcout << L"[SUSPEND] PID=" << p.pid << L" name=conhost.exe\n";
                }
            }
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
    return 0;
}