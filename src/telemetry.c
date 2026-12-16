#ifdef _WIN32
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#else
#define _POSIX_C_SOURCE 200809L
#include <pthread.h>
#endif

#include "telemetry.h"
#include "config.h"
#include <stdio.h>
#include <string.h>

static char last_error[256] = {0};

#ifdef _WIN32
static CRITICAL_SECTION telemetry_lock;
static INIT_ONCE telemetry_lock_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK init_telemetry_lock_cb(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once;
    (void)param;
    (void)ctx;
    InitializeCriticalSection(&telemetry_lock);
    return TRUE;
}

static void lock_telemetry(void) {
    InitOnceExecuteOnce(&telemetry_lock_once, init_telemetry_lock_cb, NULL, NULL);
    EnterCriticalSection(&telemetry_lock);
}

static void unlock_telemetry(void) {
    LeaveCriticalSection(&telemetry_lock);
}

static uint64_t prev_idle_ticks = 0;
static uint64_t prev_kernel_ticks = 0;
static uint64_t prev_user_ticks = 0;
static int have_prev = 0;
static double last_cpu_percent = 0.0;

static uint64_t filetime_to_u64(FILETIME ft) {
    ULARGE_INTEGER uli;
    uli.LowPart = ft.dwLowDateTime;
    uli.HighPart = ft.dwHighDateTime;
    return (uint64_t)uli.QuadPart;
}

int telemetry_init(void) {
    telemetry_t dummy;
    return telemetry_read(&dummy);
}

int telemetry_read(telemetry_t *out) {
    if (!out) {
        snprintf(last_error, sizeof(last_error), "null output pointer");
        return -1;
    }
    memset(out, 0, sizeof(*out));
    out->temp_celsius = -1.0;

    /* ---------- Uptime ---------- */
    out->uptime_seconds = (double)GetTickCount64() / 1000.0;

    /* ---------- CPU utilization (delta method via GetSystemTimes) ---------- */
    {
        FILETIME ft_idle, ft_kernel, ft_user;
        if (!GetSystemTimes(&ft_idle, &ft_kernel, &ft_user)) {
            snprintf(last_error, sizeof(last_error), "GetSystemTimes failed (%lu)",
                     (unsigned long)GetLastError());
            return -1;
        }
        uint64_t idle_now = filetime_to_u64(ft_idle);
        uint64_t kernel_now = filetime_to_u64(ft_kernel);
        uint64_t user_now = filetime_to_u64(ft_user);

        lock_telemetry();
        if (have_prev) {
            uint64_t idle_delta = (idle_now >= prev_idle_ticks) ? (idle_now - prev_idle_ticks) : 0;
            uint64_t kernel_delta = (kernel_now >= prev_kernel_ticks) ? (kernel_now - prev_kernel_ticks) : 0;
            uint64_t user_delta = (user_now >= prev_user_ticks) ? (user_now - prev_user_ticks) : 0;
            uint64_t total_delta = kernel_delta + user_delta;

            if (total_delta > 0 && total_delta >= idle_delta) {
                double pct = 100.0 * (double)(total_delta - idle_delta) / (double)total_delta;
                if (pct > 100.0) pct = 100.0;
                if (pct < 0.0) pct = 0.0;
                last_cpu_percent = pct;
            }
            out->cpu_percent = last_cpu_percent;
        }
        prev_idle_ticks = idle_now;
        prev_kernel_ticks = kernel_now;
        prev_user_ticks = user_now;
        have_prev = 1;
        unlock_telemetry();
    }

    /* ---------- Memory ---------- */
    {
        MEMORYSTATUSEX ms;
        ms.dwLength = sizeof(ms);
        if (!GlobalMemoryStatusEx(&ms)) {
            snprintf(last_error, sizeof(last_error), "GlobalMemoryStatusEx failed (%lu)",
                     (unsigned long)GetLastError());
            return -1;
        }
        out->mem_total_mb = (double)ms.ullTotalPhys / (1024.0 * 1024.0);
        out->mem_available_mb = (double)ms.ullAvailPhys / (1024.0 * 1024.0);
        out->mem_used_mb = out->mem_total_mb - out->mem_available_mb;
        if (out->mem_used_mb < 0.0) out->mem_used_mb = 0.0;
        if (ms.ullTotalPhys > 0) {
            out->mem_percent = 100.0 * (double)(ms.ullTotalPhys - ms.ullAvailPhys) /
                               (double)ms.ullTotalPhys;
        }
    }

    return 0;
}

#else /* POSIX / Linux */

static pthread_mutex_t telemetry_lock = PTHREAD_MUTEX_INITIALIZER;

/* Previous CPU sample for delta-based utilization */
static unsigned long prev_idle = 0, prev_total = 0;
static int have_prev = 0;
static double last_cpu_percent = 0.0;

int telemetry_init(void) {
    telemetry_t dummy;
    return telemetry_read(&dummy);
}

int telemetry_read(telemetry_t *out) {
    if (!out) {
        snprintf(last_error, sizeof(last_error), "null output pointer");
        return -1;
    }
    memset(out, 0, sizeof(*out));

    /* ---------- Uptime ---------- */
    {
        FILE *f = fopen("/proc/uptime", "r");
        if (!f) {
            snprintf(last_error, sizeof(last_error), "cannot open /proc/uptime");
            return -1;
        }
        double idle_sec = 0.0;
        if (fscanf(f, "%lf %lf", &out->uptime_seconds, &idle_sec) != 2) {
            snprintf(last_error, sizeof(last_error), "cannot parse /proc/uptime");
            fclose(f);
            return -1;
        }
        fclose(f);
    }

    /* ---------- Load average ---------- */
    {
        FILE *f = fopen("/proc/loadavg", "r");
        if (f) {
            if (fscanf(f, "%lf %lf %lf", &out->load1, &out->load5, &out->load15) != 3) {
                snprintf(last_error, sizeof(last_error), "cannot parse /proc/loadavg");
                fclose(f);
                return -1;
            }
            fclose(f);
        }
    }

    /* ---------- CPU utilization (delta method) ---------- */
    {
        FILE *f = fopen("/proc/stat", "r");
        if (!f) {
            snprintf(last_error, sizeof(last_error), "cannot open /proc/stat");
            return -1;
        }
        char line[512];
        if (!fgets(line, sizeof(line), f)) {
            snprintf(last_error, sizeof(last_error), "cannot read /proc/stat");
            fclose(f);
            return -1;
        }
        fclose(f);

        unsigned long user = 0, nice = 0, system = 0, idle = 0;
        unsigned long iowait = 0, irq = 0, softirq = 0, steal = 0;
        int n = sscanf(line, "cpu %lu %lu %lu %lu %lu %lu %lu %lu",
                       &user, &nice, &system, &idle, &iowait, &irq, &softirq, &steal);
        if (n < 4) {
            snprintf(last_error, sizeof(last_error), "cannot parse /proc/stat");
            return -1;
        }

        unsigned long total = user + nice + system + idle + iowait + irq + softirq + steal;
        unsigned long idle_total = idle + iowait;

        pthread_mutex_lock(&telemetry_lock);
        if (have_prev) {
            unsigned long total_delta = (total >= prev_total) ? (total - prev_total) : 0;
            unsigned long idle_delta = (idle_total >= prev_idle) ? (idle_total - prev_idle) : 0;
            if (total_delta > 0 && total_delta >= idle_delta) {
                double pct = 100.0 * (double)(total_delta - idle_delta) / (double)total_delta;
                if (pct > 100.0) pct = 100.0;
                if (pct < 0.0) pct = 0.0;
                last_cpu_percent = pct;
            }
            out->cpu_percent = last_cpu_percent;
        }

        prev_idle = idle_total;
        prev_total = total;
        have_prev = 1;
        pthread_mutex_unlock(&telemetry_lock);
    }

    /* ---------- Memory ---------- */
    {
        FILE *f = fopen("/proc/meminfo", "r");
        if (!f) {
            snprintf(last_error, sizeof(last_error), "cannot open /proc/meminfo");
            return -1;
        }
        char line[512];
        unsigned long mem_total = 0, mem_free = 0, mem_avail = 0;
        unsigned long buffers = 0, cached = 0;
        while (fgets(line, sizeof(line), f)) {
            unsigned long val = 0;
            if (sscanf(line, "MemTotal: %lu kB", &val) == 1) mem_total = val;
            else if (sscanf(line, "MemFree: %lu kB", &val) == 1) mem_free = val;
            else if (sscanf(line, "MemAvailable: %lu kB", &val) == 1) mem_avail = val;
            else if (sscanf(line, "Buffers: %lu kB", &val) == 1) buffers = val;
            else if (sscanf(line, "Cached: %lu kB", &val) == 1) cached = val;
        }
        fclose(f);

        out->mem_total_mb = (double)mem_total / 1024.0;
        out->mem_available_mb = (double)mem_avail / 1024.0;
        unsigned long reclaim = mem_free + buffers + cached;
        unsigned long used_kb = (mem_total > reclaim) ? (mem_total - reclaim) : 0;
        out->mem_used_mb = (double)used_kb / 1024.0;
        if (mem_total > 0 && mem_total >= mem_avail) {
            out->mem_percent = 100.0 * (double)(mem_total - mem_avail) / (double)mem_total;
        }
    }

    /* ---------- Thermal (first sane zone) ---------- */
    out->temp_celsius = -1.0;
    for (int i = 0; i < 10; i++) {
        char path[128];
        snprintf(path, sizeof(path), "/sys/class/thermal/thermal_zone%d/temp", i);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        long millideg = 0;
        if (fscanf(f, "%ld", &millideg) == 1) {
            double c = (double)millideg / 1000.0;
            if (c > 0.0 && c < 200.0) {
                out->temp_celsius = c;
                fclose(f);
                break;
            }
        }
        fclose(f);
    }

    return 0;
}

#endif

const char *telemetry_error(void) {
    return last_error;
}
