#ifndef WATCHDOG_H
#define WATCHDOG_H

#include "telemetry.h"

typedef struct {
    char message[256];
    double value;
    double threshold;
    int level; /* 0=info, 1=warn, 2=crit */
} alert_t;

typedef struct {
    double cpu_threshold;
    double mem_threshold;
    double temp_threshold;
    int enabled;
} watchdog_config_t;

void watchdog_init(const watchdog_config_t *cfg);
void watchdog_update_config(const watchdog_config_t *cfg);
void watchdog_get_config(watchdog_config_t *out);
void watchdog_check(const telemetry_t *m);
int watchdog_get_alerts(alert_t *out, int max);
void watchdog_clear_alerts(void);

#endif
