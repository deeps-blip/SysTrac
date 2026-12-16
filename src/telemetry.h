#ifndef TELEMETRY_H
#define TELEMETRY_H

typedef struct {
    double cpu_percent;
    double mem_total_mb;
    double mem_available_mb;
    double mem_used_mb;
    double mem_percent;
    double uptime_seconds;
    double temp_celsius;
    double load1;
    double load5;
    double load15;
} telemetry_t;

/* Prime internal counters. Call once before telemetry_read(). */
int telemetry_init(void);

/* Fill out with current readings. Returns 0 on success. */
int telemetry_read(telemetry_t *out);

/* Human-readable error from the last failed call. */
const char *telemetry_error(void);

#endif
