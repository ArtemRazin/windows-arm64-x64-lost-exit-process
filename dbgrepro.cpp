// Minimal repro -- NO deleaker code.
//
// On an arm64 host, an emulated-x64 debuggee's final EXIT_PROCESS debug event is
// sometimes never delivered under CPU oversubscription: the child process
// terminates (its handle goes signaled) but WaitForDebugEvent then only times
// out forever. Native arm64 debuggees never hit this; the debugger's own arch is
// irrelevant -- it's the emulated debuggee that drops the event.
//
// Build as x64, run on an arm64 host. One binary: with "child" it just exits;
// with no arg it runs many concurrent debugger threads (to oversubscribe the
// box) and prints how many sessions lost EXIT_PROCESS.
//
// Raw WinAPI on purpose: throwaway repro, not part of deleaker.

#include <windows.h>
#include <stdio.h>
#include <string.h>

static wchar_t g_self[MAX_PATH];
static volatile long g_lost = 0;

// Returns true if EXIT_PROCESS was delivered, false if the child terminated
// without it (the dropped-event bug).
static bool DebugChildOnce()
{
    wchar_t cmd[1024];
    swprintf(cmd, 1024, L"\"%s\" child", g_self);

    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(g_self, cmd, nullptr, nullptr, FALSE,
                        DEBUG_ONLY_THIS_PROCESS, nullptr, nullptr, &si, &pi))
        return true;

    bool gotExit = false;
    DWORD exitedTick = 0;
    for (;;)
    {
        DEBUG_EVENT ev{};
        if (WaitForDebugEvent(&ev, 250))
        {
            gotExit = ev.dwDebugEventCode == EXIT_PROCESS_DEBUG_EVENT
                      && ev.dwProcessId == pi.dwProcessId;
            ContinueDebugEvent(ev.dwProcessId, ev.dwThreadId, DBG_CONTINUE);
            if (gotExit)
                break;
        }
        else if (WaitForSingleObject(pi.hProcess, 0) == WAIT_OBJECT_0)
        {
            // Child is gone. Give EXIT_PROCESS a grace window; if it never
            // arrives, the event was dropped.
            if (exitedTick == 0)
                exitedTick = GetTickCount();
            else if (GetTickCount() - exitedTick > 30000)
                break;
        }
    }

    TerminateProcess(pi.hProcess, 0);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return gotExit;
}

static DWORD WINAPI Worker(void* rounds)
{
    for (int r = 0; r < (int)(intptr_t)rounds; ++r)
        if (!DebugChildOnce())
            InterlockedIncrement(&g_lost);
    return 0;
}

int wmain(int argc, wchar_t** argv)
{
    if (argc >= 2 && wcscmp(argv[1], L"child") == 0)
        return 0;

    GetModuleFileNameW(nullptr, g_self, MAX_PATH);

    const int workers = 16;
    const int rounds = 50;
    HANDLE t[16];
    for (int i = 0; i < workers; ++i)
        t[i] = CreateThread(nullptr, 0, Worker, (void*)(intptr_t)rounds, 0, nullptr);
    WaitForMultipleObjects(workers, t, TRUE, INFINITE);
    for (int i = 0; i < workers; ++i)
        CloseHandle(t[i]);

    printf("sessions=%d lost_exit_process=%ld\n", workers * rounds, g_lost);
    return g_lost > 0 ? 1 : 0;
}
