// Starts FFmpeg and feeds it pictures. No shell is involved.
#ifndef _WIN32
#define _GNU_SOURCE
#endif
#include "pocketlux.h"
#include <stdlib.h>
#include <string.h>

#define MAX_ARGS 128
static int split(const uint8_t *args, size_t len, char *copy, char **list) {
    memcpy(copy, args, len);
    copy[len] = 0;
    int n = 0;
    for (size_t i = 0; i < len && n < MAX_ARGS - 1; i += strlen(copy + i) + 1) list[n++] = copy + i;
    list[n] = NULL;
    return n;
}

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>

uint64_t plx_peak_memory(void) {
    PROCESS_MEMORY_COUNTERS m = {.cb = sizeof m};
    return GetProcessMemoryInfo(GetCurrentProcess(), &m, sizeof m) ? m.PeakWorkingSetSize : 0;
}

static HANDLE child, pipe_in;

// Quotes one argument the way Windows programs expect to read it back.
static size_t quote(wchar_t *out, const wchar_t *arg) {
    size_t n = 0, slashes = 0;
    out[n++] = L'"';
    for (; *arg; arg++) {
        if (*arg == L'\\') { slashes++; continue; }
        for (size_t i = 0; i < (*arg == L'"' ? slashes * 2 + 1 : slashes); i++) out[n++] = L'\\';
        slashes = 0;
        out[n++] = *arg;
    }
    for (size_t i = 0; i < slashes * 2; i++) out[n++] = L'\\';
    out[n++] = L'"';
    return n;
}

static int start(const uint8_t *args, size_t len, bool feed) {
    char *copy = malloc(len + 1), *list[MAX_ARGS];
    wchar_t *line = malloc((len * 2 + 4 * MAX_ARGS + 1) * sizeof *line), *one = malloc((len + 1) * sizeof *one);
    if (!copy || !line || !one) { free(copy); free(line); free(one); return -1; }
    int n = split(args, len, copy, list);
    size_t at = 0;
    for (int i = 0; i < n; i++) {
        MultiByteToWideChar(CP_UTF8, 0, list[i], -1, one, (int)len + 1);
        if (i) line[at++] = L' ';
        at += quote(line + at, one);
    }
    line[at] = 0;
    SECURITY_ATTRIBUTES inherit = {.nLength = sizeof inherit, .bInheritHandle = TRUE};
    HANDLE read = NULL, nul = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0, NULL);
    pipe_in = NULL;
    if (feed) {
        CreatePipe(&read, &pipe_in, &inherit, 8 << 20);
        SetHandleInformation(pipe_in, HANDLE_FLAG_INHERIT, 0);
    }
    STARTUPINFOW si = {.cb = sizeof si, .dwFlags = STARTF_USESTDHANDLES, .hStdInput = feed ? read : nul, .hStdOutput = nul,
        .hStdError = feed ? GetStdHandle(STD_ERROR_HANDLE) : nul};
    if (feed) SetHandleInformation(si.hStdError, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    PROCESS_INFORMATION pi = {0};
    BOOL ok = CreateProcessW(NULL, line, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    if (read) CloseHandle(read);
    CloseHandle(nul);
    free(copy); free(line); free(one);
    if (!ok) { if (pipe_in) CloseHandle(pipe_in); pipe_in = NULL; return -1; }
    CloseHandle(pi.hThread);
    child = pi.hProcess;
    return 0;
}
static int finish(void) {
    DWORD code = 1;
    if (!child) return -1;
    WaitForSingleObject(child, INFINITE);
    GetExitCodeProcess(child, &code);
    CloseHandle(child);
    child = NULL;
    return (int)code;
}
int plx_encoder_write(const uint8_t *bytes, size_t len) {
    while (len) {
        DWORD wrote = 0;
        if (!WriteFile(pipe_in, bytes, len > (1u << 30) ? 1u << 30 : (DWORD)len, &wrote, NULL) || !wrote) return -1;
        bytes += wrote; len -= wrote;
    }
    return 0;
}
int plx_encoder_close(void) {
    if (pipe_in) CloseHandle(pipe_in);
    pipe_in = NULL;
    return finish();
}
#else
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;

uint64_t plx_peak_memory(void) {
    struct rusage u;
    return getrusage(RUSAGE_SELF, &u) ? 0 : (uint64_t)u.ru_maxrss * 1024;
}

static pid_t child;
static int pipe_in = -1;

static int start(const uint8_t *args, size_t len, bool feed) {
    char *copy = malloc(len + 1), *list[MAX_ARGS];
    if (!copy) return -1;
    split(args, len, copy, list);
    int ends[2] = {-1, -1};
    if (feed && pipe(ends)) { free(copy); return -1; }
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    if (feed) {
        fcntl(ends[1], F_SETFD, FD_CLOEXEC);
        posix_spawn_file_actions_adddup2(&actions, ends[0], 0);
        posix_spawn_file_actions_addclose(&actions, ends[0]);
        signal(SIGPIPE, SIG_IGN);
    } else {
        posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
        posix_spawn_file_actions_addopen(&actions, 2, "/dev/null", O_WRONLY, 0);
    }
    posix_spawn_file_actions_addopen(&actions, 1, "/dev/null", O_WRONLY, 0);
    int bad = posix_spawnp(&child, list[0], &actions, NULL, list, environ);
    posix_spawn_file_actions_destroy(&actions);
    free(copy);
    if (feed) close(ends[0]);
    if (bad) { if (feed) close(ends[1]); child = 0; return -1; }
    pipe_in = ends[1];
    return 0;
}
static int finish(void) {
    int status = 0;
    if (!child) return -1;
    while (waitpid(child, &status, 0) < 0 && errno == EINTR) {}
    child = 0;
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}
int plx_encoder_write(const uint8_t *bytes, size_t len) {
    while (len) {
        ssize_t n = write(pipe_in, bytes, len);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        bytes += n; len -= (size_t)n;
    }
    return 0;
}
int plx_encoder_close(void) {
    if (pipe_in >= 0) close(pipe_in);
    pipe_in = -1;
    return finish();
}
#endif

int plx_run(const uint8_t *args, size_t len) { return start(args, len, false) ? -1 : finish(); }
int plx_encoder_open(const uint8_t *args, size_t len) { return start(args, len, true); }
