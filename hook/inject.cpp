// openrec-inject64.exe / openrec-inject32.exe <pid> <dll path>
// Loads the game-capture hook into a process of the same architecture (CreateRemoteThread +
// LoadLibraryW: kernel32 is at the same address in every process of one architecture). OpenREC runs
// the helper that matches the game, so a 64-bit OpenREC can hook a 32-bit game and the reverse.
// Exit code: 0 loaded, 1 bad arguments, 2 cannot open the process (elevated or protected game),
// 3 cannot write into it, 4 cannot start the thread, 5 LoadLibraryW failed in the game, 6 timeout.
#include <windows.h>
#include <shellapi.h>

#include <cwchar>

int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR, int) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv || argc < 3) return 1;
    const DWORD pid = static_cast<DWORD>(wcstoul(argv[1], nullptr, 10));
    const wchar_t* dll = argv[2];
    const SIZE_T bytes = (wcslen(dll) + 1) * sizeof(wchar_t);

    HANDLE proc = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION | PROCESS_VM_WRITE |
                                  PROCESS_VM_READ | SYNCHRONIZE,
                              FALSE, pid);
    if (!proc) return 2;
    void* mem = VirtualAllocEx(proc, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!mem || !WriteProcessMemory(proc, mem, dll, bytes, nullptr)) {
        CloseHandle(proc);
        return 3;
    }
    auto loadLibrary = reinterpret_cast<LPTHREAD_START_ROUTINE>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW"));
    HANDLE thread = CreateRemoteThread(proc, nullptr, 0, loadLibrary, mem, 0, nullptr);
    if (!thread) {
        VirtualFreeEx(proc, mem, 0, MEM_RELEASE);
        CloseHandle(proc);
        return 4;
    }
    int rc = 0;
    if (WaitForSingleObject(thread, 10000) != WAIT_OBJECT_0) {
        rc = 6;   // memory left allocated: the thread may still read it
    } else {
        DWORD module = 0;   // low 32 bits of the HMODULE
        GetExitCodeThread(thread, &module);
        rc = module ? 0 : 5;
        VirtualFreeEx(proc, mem, 0, MEM_RELEASE);
    }
    CloseHandle(thread);
    CloseHandle(proc);
    return rc;
}
