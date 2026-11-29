#include <windows.h>
#include <tlhelp32.h>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

#define MAX_PATH_LEN 32768
#define EXIT_BAD_USAGE 2
#define EXIT_PROC_NOT_FOUND 1

bool equal(const std::wstring& a, const std::wstring& b)
{
    return a.size() == b.size() && CSTR_EQUAL ==
        CompareStringOrdinal(a.c_str(), (int)a.size(), b.c_str(), (int)b.size(), TRUE);
}

std::optional<DWORD> get_pid(const std::wstring& exe_name)
{
    HANDLE snapshot_handle = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot_handle == INVALID_HANDLE_VALUE)
    {
        return std::nullopt;
    }

    struct Proc { DWORD pid; DWORD parent; };
    std::vector<Proc> procs;
    PROCESSENTRY32W entry {};

    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot_handle, &entry))
    {
        do
        {
            if (equal(entry.szExeFile, exe_name))
            {
                procs.push_back({ entry.th32ProcessID, entry.th32ParentProcessID });
            }
        } while (Process32NextW(snapshot_handle, &entry));
    }

    CloseHandle(snapshot_handle);

    for (const Proc& proc : procs)
    {
        bool found = true;
        for (const Proc& other : procs)
        {
            if (proc.parent == other.pid)
            {
                found = false;
                break;
            }
        }

        if (found)
        {
            return proc.pid;
        }
    }

    return std::nullopt;
}

int wmain(int argc, wchar_t* argv[])
{
    if (argc != 2)
    {
        std::wcerr
            << L"Expected 1 argument but got " << (argc - 1) << std::endl
            << L"Usage: proceq <process executable name>" << std::endl;

        return EXIT_BAD_USAGE;
    }

    std::wstring exe_name = argv[1];
    std::optional<DWORD> pid = get_pid(exe_name);
    if (!pid)
    {
        std::wcerr
            << L"Could not find process with executable: " << exe_name << std::endl;

        return EXIT_PROC_NOT_FOUND;
    }

    std::cout << "found PID: " << *pid << '\n';
    return 0;
}
