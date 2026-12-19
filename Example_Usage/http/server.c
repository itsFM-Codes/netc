#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#else
#define _POSIX_C_SOURCE 200809L
#endif

#include "netc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>

static SRWLOCK stop_lock;
static HANDLE stop_event;

static BOOL WINAPI request_stop(DWORD reason)
{
    if (reason != CTRL_C_EVENT && reason != CTRL_BREAK_EVENT)
        return FALSE;

    AcquireSRWLockShared(&stop_lock);
    BOOL handled = stop_event && SetEvent(stop_event);
    ReleaseSRWLockShared(&stop_lock);
    return handled;
}

static int prepare_shutdown(void)
{
    InitializeSRWLock(&stop_lock);
    stop_event = CreateEvent(NULL, TRUE, FALSE, NULL);
    if (!stop_event)
        return 0;

    if (SetConsoleCtrlHandler(request_stop, TRUE))
        return 1;

    CloseHandle(stop_event);
    stop_event = NULL;
    return 0;
}

static int wait_for_shutdown(void)
{
    return WaitForSingleObject(stop_event, INFINITE) == WAIT_OBJECT_0;
}

static void release_shutdown(void)
{
    SetConsoleCtrlHandler(request_stop, FALSE);
    AcquireSRWLockExclusive(&stop_lock);
    CloseHandle(stop_event);
    stop_event = NULL;
    ReleaseSRWLockExclusive(&stop_lock);
}
#else
#include <pthread.h>
#include <signal.h>

static sigset_t stop_signals;

static int prepare_shutdown(void)
{
    sigemptyset(&stop_signals);
    sigaddset(&stop_signals, SIGINT);
    sigaddset(&stop_signals, SIGTERM);
    return pthread_sigmask(SIG_BLOCK, &stop_signals, NULL) == 0;
}

static int wait_for_shutdown(void)
{
    int received;
    return sigwait(&stop_signals, &received) == 0;
}
#endif

static unsigned int parse_option(const char *text, unsigned int min, unsigned int max)
{
    if (*text < '0' || *text > '9')
        return 0;

    char *end;
    unsigned long value = strtoul(text, &end, 10);
    if (*end || value < min || value > max)
        return 0;

    return (unsigned int)value;
}

int main(int argc, char **argv)
{
    const char *gzip_path = NULL;
    if (argc >= 3 && strcmp(argv[argc - 2], "--gzip") == 0) {
        gzip_path = argv[argc - 1];
        argc -= 2;
    }

    unsigned int workers = argc > 1 ? parse_option(argv[1], 1, 64) : 1;
    unsigned int pool_kib = argc > 2 ? parse_option(argv[2], 4, 64) : 8;
    unsigned int max_age = argc > 5 ? parse_option(argv[5], 1, 2147483647u) : 0;
    if (argc > 6 || !workers || !pool_kib || (argc > 5 && !max_age) ||
        (gzip_path && (argc < 4 || !*gzip_path))) {
        fprintf(stderr, "Usage: %s [workers (1-64)] [pool KiB (4-64)] "
                        "[file [revision [max-age]]] [--gzip file.gz]\n",
                argv[0]);
        return 1;
    }
    const struct netc_http_options options = {
        .workers = workers,
        .connection_pool_bytes = pool_kib * 1024u,
#ifdef __linux__
        .worker_stack_bytes = 512u * 1024u,
#endif
        .borrow_body = 1,
        .cache_revision = argc > 4 ? argv[4] : NULL,
        .cache_max_age_seconds = max_age,
        .gzip_path = gzip_path
    };

    if (!prepare_shutdown()) {
        fputs("Could not prepare shutdown\n", stderr);
        return 1;
    }

    static const char body[] = "Hello, HTTP!\n";
    struct netc_http_server *server = argc >= 4
        ? netc_http_start_file(8000, argv[3], &options)
        : netc_http_start_with_options(8000, body, sizeof body - 1, &options);
    int success = 0;
    if (server) {
        puts("Listening on http://127.0.0.1:8000/");
        fflush(stdout);
        success = wait_for_shutdown();
        netc_http_stop(server);
    } else if (gzip_path) {
        fprintf(stderr, "Failed to serve %s with gzip file %s on 127.0.0.1:8000\n",
                argv[3], gzip_path);
    } else if (argc >= 4) {
        fprintf(stderr, "Failed to serve %s on 127.0.0.1:8000\n", argv[3]);
    } else {
        fputs("Failed to listen on 127.0.0.1:8000\n", stderr);
    }

#ifdef _WIN32
    release_shutdown();
#endif
    return success ? 0 : 1;
}
