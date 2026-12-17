# SysWatch — Cross-Platform System Telemetry & Watchdog Daemon

A zero-dependency C daemon that reads real OS/hardware metrics (CPU, memory,
thermal, uptime, load average), runs a watchdog with configurable thresholds,
and streams everything over HTTP/JSON to a live browser dashboard.

Designed to bridge embedded/system programming with desktop CI/CD.

## Features

- **Linux**: Reads `/proc/stat`, `/proc/meminfo`, `/proc/uptime`, `/proc/loadavg`, and thermal sensors from `/sys/class/thermal/`
- **Windows**: Uses Win32 `GetSystemTimes`, `GlobalMemoryStatusEx`, `GetTickCount64`, and Winsock2
- HTTP server: `GET /api/metrics`, `GET /api/alerts`, `GET /`, `POST /api/alerts/clear`, `POST /api/config`
- Live HTML/JS dashboard (no external libraries)
- Watchdog alerts when CPU / memory / temperature cross thresholds
- Configurable polling interval and HTTP port
- Free CI/CD via GitHub Actions (build + integration test)

## Build

### Linux / GCC
```bash
make
```

### Windows (MSVC)
```bat
cl /nologo /W4 /std:c11 /O2 /Fe:syswatch.exe src\main.c src\telemetry.c src\watchdog.c src\http_server.c src\dashboard.c ws2_32.lib
```

## Run

```bash
./syswatch --port 8080 --interval 2000
```
Then open http://localhost:8080 in your browser.

## CLI Options

| Option | Default | Description |
|---|---|---|
| `--port` | `8080` | HTTP server port |
| `--interval` | `2000` | Telemetry polling interval in ms |

## API

- `GET /` — Live dashboard HTML
- `GET /api/metrics` — Current system metrics (JSON)
- `GET /api/alerts` — Active watchdog alerts (JSON)
- `GET /api/config` — Current watchdog thresholds (JSON)
- `POST /api/alerts/clear` — Clear all alerts
- `POST /api/config` — Update thresholds (form body: `cpu_threshold=80&mem_threshold=90&temp_threshold=80`)

## CI/CD

Push to `main` or open a pull request. GitHub Actions will:
- Compile with `gcc -Wall -Wextra -std=c11`
- Start the daemon
- `curl` `/api/metrics`, `/api/alerts`, and `/` to verify JSON and HTML endpoints
- Shut it down
