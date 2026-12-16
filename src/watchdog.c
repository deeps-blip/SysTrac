#ifdef _WIN32
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#define _POSIX_C_SOURCE 200809L
#include <pthread.h>
#endif

#include "watchdog.h"
#include "config.h"
#include <stdio.h>
#include <string.h>

static watchdog_config_t cfg = {
    DEFAULT_CPU_THRESHOLD,
    DEFAULT_MEM_THRESHOLD,
    DEFAULT_TEMP_THRESHOLD,
    1
};
static alert_t alerts[MAX_ALERTS];
static int alert_count = 0;

#ifdef _WIN32
static CRITICAL_SECTION watchdog_lock;
static INIT_ONCE watchdog_lock_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK init_watchdog_lock_cb(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once;
    (void)param;
    (void)ctx;
    InitializeCriticalSection(&watchdog_lock);
    return TRUE;
}

static void lock_watchdog(void) {
    InitOnceExecuteOnce(&watchdog_lock_once, init_watchdog_lock_cb, NULL, NULL);
    EnterCriticalSection(&watchdog_lock);
}

static void unlock_watchdog(void) {
    LeaveCriticalSection(&watchdog_lock);
}
#else
static pthread_mutex_t watchdog_lock = PTHREAD_MUTEX_INITIALIZER;

static void lock_watchdog(void) {
    pthread_mutex_lock(&watchdog_lock);
}

static void unlock_watchdog(void) {
    pthread_mutex_unlock(&watchdog_lock);
}
#endif

static void add_alert_locked(const char *msg, double value, double threshold, int level) {
    if (alert_count >= MAX_ALERTS) {
        memmove(alerts, alerts + 1, sizeof(alert_t) * (size_t)(MAX_ALERTS - 1));
        alert_count = MAX_ALERTS - 1;
    }
    alert_t *a = &alerts[alert_count++];
    snprintf(a->message, sizeof(a->message), "%s", msg);
    a->value = value;
    a->threshold = threshold;
    a->level = level;
}

void watchdog_init(const watchdog_config_t *c) {
    lock_watchdog();
    if (c) cfg = *c;
    alert_count = 0;
    unlock_watchdog();
}

void watchdog_update_config(const watchdog_config_t *c) {
    if (!c) return;
    lock_watchdog();
    cfg = *c;
    unlock_watchdog();
}

void watchdog_get_config(watchdog_config_t *out) {
    if (!out) return;
    lock_watchdog();
    *out = cfg;
    unlock_watchdog();
}

void watchdog_check(const telemetry_t *m) {
    if (!m) return;
    lock_watchdog();
    if (!cfg.enabled) {
        unlock_watchdog();
        return;
    }

    if (m->cpu_percent > cfg.cpu_threshold) {
        char msg[256];
        snprintf(msg, sizeof(msg),
                 "CPU %.1f%% exceeds threshold %.1f%%",
                 m->cpu_percent, cfg.cpu_threshold);
        add_alert_locked(msg, m->cpu_percent, cfg.cpu_threshold,
                         m->cpu_percent > 95.0 ? 2 : 1);
    }

    if (m->mem_percent > cfg.mem_threshold) {
        char msg[256];
        snprintf(msg, sizeof(msg),
                 "Memory %.1f%% exceeds threshold %.1f%%",
                 m->mem_percent, cfg.mem_threshold);
        add_alert_locked(msg, m->mem_percent, cfg.mem_threshold,
                         m->mem_percent > 95.0 ? 2 : 1);
    }

    if (m->temp_celsius > 0.0 && m->temp_celsius > cfg.temp_threshold) {
        char msg[256];
        snprintf(msg, sizeof(msg),
                 "Temperature %.1f\xC2\xB0" "C exceeds threshold %.1f\xC2\xB0" "C",
                 m->temp_celsius, cfg.temp_threshold);
        add_alert_locked(msg, m->temp_celsius, cfg.temp_threshold,
                         m->temp_celsius > 95.0 ? 2 : 1);
    }
    unlock_watchdog();
}

int watchdog_get_alerts(alert_t *out, int max) {
    if (!out || max <= 0) return 0;
    lock_watchdog();
    int n = alert_count < max ? alert_count : max;
    if (n > 0) {
        memcpy(out, alerts, sizeof(alert_t) * (size_t)n);
    }
    unlock_watchdog();
    return n;
}

void watchdog_clear_alerts(void) {
    lock_watchdog();
    alert_count = 0;
    unlock_watchdog();
}
