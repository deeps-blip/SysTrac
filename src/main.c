#ifdef _WIN32
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#define _POSIX_C_SOURCE 200809L
#include <pthread.h>
#include <time.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>

#include "telemetry.h"
#include "watchdog.h"
#include "http_server.h"
#include "config.h"

static volatile sig_atomic_t running = 1;

static void handle_signal(int sig) {
    (void)sig;
    running = 0;
}

static void sleep_ms(int ms) {
    if (ms <= 0) return;
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
#endif
}

typedef struct {
    unsigned short port;
} server_args_t;

#ifdef _WIN32
static DWORD WINAPI http_thread_fn(LPVOID arg) {
    server_args_t *sa = (server_args_t *)arg;
    http_server_start(sa->port);
    return 0;
}
#else
static void *http_thread_fn(void *arg) {
    server_args_t *sa = (server_args_t *)arg;
    http_server_start(sa->port);
    return NULL;
}
#endif

int main(int argc, char **argv) {
    unsigned short port = DEFAULT_PORT;
    int interval_ms = DEFAULT_INTERVAL_MS;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            int p = atoi(argv[++i]);
            if (p > 0 && p <= 65535) port = (unsigned short)p;
        } else if (strcmp(argv[i], "--interval") == 0 && i + 1 < argc) {
            int iv = atoi(argv[++i]);
            if (iv >= 100) interval_ms = iv;
        }
    }

    setvbuf(stdout, NULL, _IONBF, 0);
    signal(SIGINT, handle_signal);
    signal(SIGTERM, handle_signal);

    if (telemetry_init() != 0) {
        fprintf(stderr, "Telemetry init failed: %s\n", telemetry_error());
        return 1;
    }

    watchdog_config_t wc = {
        DEFAULT_CPU_THRESHOLD,
        DEFAULT_MEM_THRESHOLD,
        DEFAULT_TEMP_THRESHOLD,
        1
    };
    watchdog_init(&wc);

    printf("SysWatch v1.0\n");
    printf("HTTP port : %u\n", port);
    printf("Interval  : %d ms\n", interval_ms);
    printf("Thresholds: CPU=%.1f%% MEM=%.1f%% TEMP=%.1f C\n",
           wc.cpu_threshold, wc.mem_threshold, wc.temp_threshold);

    server_args_t sargs = { port };
#ifdef _WIN32
    HANDLE http_thread = CreateThread(NULL, 0, http_thread_fn, &sargs, 0, NULL);
    if (!http_thread) {
        fprintf(stderr, "Failed to start HTTP server thread (%lu)\n",
                (unsigned long)GetLastError());
        return 1;
    }
#else
    pthread_t http_thread;
    if (pthread_create(&http_thread, NULL, http_thread_fn, &sargs) != 0) {
        perror("pthread_create");
        return 1;
    }
#endif

    while (running) {
        sleep_ms(interval_ms);
        if (!running) break;

        telemetry_t m;
        if (telemetry_read(&m) == 0) {
            watchdog_check(&m);
            if (m.temp_celsius >= 0.0) {
                printf("[uptime %.0fs] CPU: %5.1f%% | MEM: %5.1f%% | TEMP: %5.1f C | Load: %.2f %.2f %.2f\n",
                       m.uptime_seconds, m.cpu_percent, m.mem_percent,
                       m.temp_celsius, m.load1, m.load5, m.load15);
            } else {
                printf("[uptime %.0fs] CPU: %5.1f%% | MEM: %5.1f%% | TEMP: N/A | Load: %.2f %.2f %.2f\n",
                       m.uptime_seconds, m.cpu_percent, m.mem_percent,
                       m.load1, m.load5, m.load15);
            }
        } else {
            fprintf(stderr, "Telemetry read error: %s\n", telemetry_error());
        }
    }

    printf("\nShutting down SysWatch...\n");
    http_server_stop();
#ifdef _WIN32
    WaitForSingleObject(http_thread, INFINITE);
    CloseHandle(http_thread);
#else
    pthread_join(http_thread, NULL);
#endif
    return 0;
}
