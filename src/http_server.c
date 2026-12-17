#ifdef _WIN32
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
typedef SOCKET sock_t;
#define SOCK_INVALID INVALID_SOCKET
#define sock_close(s) closesocket(s)
#else
#define _POSIX_C_SOURCE 200809L
#include <unistd.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <errno.h>
typedef int sock_t;
#define SOCK_INVALID (-1)
#define sock_close(s) close(s)
#endif

#include "http_server.h"
#include "config.h"
#include "telemetry.h"
#include "watchdog.h"
#include "dashboard.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static volatile int server_running = 0;
static volatile sock_t listen_fd = SOCK_INVALID;

static const char *status_text(int status) {
    switch (status) {
        case 200: return "OK";
        case 400: return "Bad Request";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 500: return "Internal Server Error";
        default:  return "OK";
    }
}

static int send_all(sock_t client, const char *data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        size_t chunk = len - sent;
#ifdef _WIN32
        int n = send(client, data + sent, (int)(chunk > 65536 ? 65536 : chunk), 0);
#else
        ssize_t n = send(client, data + sent, chunk, 0);
#endif
        if (n <= 0) return -1;
        sent += (size_t)n;
    }
    return 0;
}

static void send_response(sock_t client, int status, const char *content_type,
                          const char *body) {
    size_t body_len = body ? strlen(body) : 0;
    char header[1024];
    int hlen = snprintf(header, sizeof(header),
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %zu\r\n"
        "Access-Control-Allow-Origin: *\r\n"
        "Connection: close\r\n"
        "\r\n",
        status, status_text(status), content_type, body_len);
    if (hlen > 0 && (size_t)hlen < sizeof(header)) {
        if (send_all(client, header, (size_t)hlen) == 0 && body && body_len > 0) {
            send_all(client, body, body_len);
        }
    }
}

static void escape_json(const char *s, char *out, size_t out_sz) {
    size_t j = 0;
    if (!out || out_sz == 0) return;
    if (!s) {
        out[0] = '\0';
        return;
    }
    for (size_t i = 0; s[i] && j + 2 < out_sz; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"') { out[j++] = '\\'; out[j++] = '"'; }
        else if (c == '\\') { out[j++] = '\\'; out[j++] = '\\'; }
        else if (c == '\n') { out[j++] = '\\'; out[j++] = 'n'; }
        else if (c == '\r') { out[j++] = '\\'; out[j++] = 'r'; }
        else if (c == '\t') { out[j++] = '\\'; out[j++] = 't'; }
        else if (c >= 0x20) { out[j++] = (char)c; }
    }
    out[j] = '\0';
}

static const char *find_header_ci(const char *buf, const char *name) {
    size_t nlen = strlen(name);
    for (const char *p = buf; *p; p++) {
        if (p == buf || p[-1] == '\n') {
            size_t i = 0;
            while (i < nlen && p[i] &&
                   tolower((unsigned char)p[i]) == tolower((unsigned char)name[i])) {
                i++;
            }
            if (i == nlen) return p + nlen;
        }
    }
    return NULL;
}

static void handle_metrics(sock_t client) {
    telemetry_t m;
    if (telemetry_read(&m) != 0) {
        send_response(client, 500, "application/json", "{\"error\":\"telemetry read failed\"}");
        return;
    }
    char json[1024];
    int n = snprintf(json, sizeof(json),
        "{"
        "\"cpu_percent\":%.2f,"
        "\"mem_total_mb\":%.2f,"
        "\"mem_available_mb\":%.2f,"
        "\"mem_used_mb\":%.2f,"
        "\"mem_percent\":%.2f,"
        "\"uptime_seconds\":%.2f,"
        "\"temp_celsius\":%.2f,"
        "\"load1\":%.2f,"
        "\"load5\":%.2f,"
        "\"load15\":%.2f"
        "}",
        m.cpu_percent, m.mem_total_mb, m.mem_available_mb, m.mem_used_mb,
        m.mem_percent, m.uptime_seconds, m.temp_celsius,
        m.load1, m.load5, m.load15);
    if (n < 0 || (size_t)n >= sizeof(json)) {
        send_response(client, 500, "application/json", "{\"error\":\"json buffer overflow\"}");
        return;
    }
    send_response(client, 200, "application/json", json);
}

static void handle_alerts(sock_t client) {
    alert_t list[MAX_ALERTS];
    int n = watchdog_get_alerts(list, MAX_ALERTS);
    size_t cap = 32768;
    char *json = (char *)malloc(cap);
    if (!json) {
        send_response(client, 500, "application/json", "{\"error\":\"out of memory\"}");
        return;
    }

    size_t pos = 0;
    int written = snprintf(json + pos, cap - pos, "[");
    if (written > 0 && (size_t)written < cap - pos) pos += (size_t)written;

    for (int i = 0; i < n; i++) {
        const char *lvl = list[i].level == 2 ? "crit" : (list[i].level == 1 ? "warn" : "info");
        char esc[512];
        escape_json(list[i].message, esc, sizeof(esc));
        written = snprintf(json + pos, cap - pos,
            "%s{\"message\":\"%s\",\"value\":%.2f,\"threshold\":%.2f,\"level\":\"%s\"}",
            i > 0 ? "," : "", esc, list[i].value, list[i].threshold, lvl);
        if (written < 0 || (size_t)written >= cap - pos) {
            break;
        }
        pos += (size_t)written;
    }

    if (pos + 2 <= cap) {
        json[pos++] = ']';
        json[pos] = '\0';
    } else {
        json[cap - 2] = ']';
        json[cap - 1] = '\0';
    }
    send_response(client, 200, "application/json", json);
    free(json);
}

static void handle_get_config(sock_t client) {
    watchdog_config_t wc;
    watchdog_get_config(&wc);
    char json[256];
    int n = snprintf(json, sizeof(json),
        "{\"cpu_threshold\":%.2f,\"mem_threshold\":%.2f,\"temp_threshold\":%.2f,\"enabled\":%s}",
        wc.cpu_threshold, wc.mem_threshold, wc.temp_threshold,
        wc.enabled ? "true" : "false");
    if (n < 0 || (size_t)n >= sizeof(json)) {
        send_response(client, 500, "application/json", "{\"error\":\"json buffer overflow\"}");
        return;
    }
    send_response(client, 200, "application/json", json);
}

static void handle_client(sock_t client_sock) {
    char buf[4096];
    memset(buf, 0, sizeof(buf));
#ifdef _WIN32
    int r = recv(client_sock, buf, (int)(sizeof(buf) - 1), 0);
#else
    ssize_t r = recv(client_sock, buf, sizeof(buf) - 1, 0);
#endif
    if (r <= 0) {
        sock_close(client_sock);
        return;
    }
    size_t total_read = (size_t)r;

    char method[16] = {0}, path[256] = {0};
    if (sscanf(buf, "%15s %255s", method, path) != 2) {
        send_response(client_sock, 400, "text/plain", "Bad request\n");
        sock_close(client_sock);
        return;
    }

    if (strcmp(method, "GET") == 0) {
        if (strcmp(path, "/") == 0 || strcmp(path, "/index.html") == 0) {
            send_response(client_sock, 200, "text/html; charset=utf-8", dashboard_html);
        } else if (strcmp(path, "/api/metrics") == 0) {
            handle_metrics(client_sock);
        } else if (strcmp(path, "/api/alerts") == 0) {
            handle_alerts(client_sock);
        } else if (strcmp(path, "/api/config") == 0) {
            handle_get_config(client_sock);
        } else {
            send_response(client_sock, 404, "text/plain", "Not found\n");
        }
    } else if (strcmp(method, "POST") == 0) {
        if (strcmp(path, "/api/alerts/clear") == 0) {
            watchdog_clear_alerts();
            send_response(client_sock, 200, "application/json", "{\"status\":\"cleared\"}");
        } else if (strcmp(path, "/api/config") == 0) {
            const char *cl = find_header_ci(buf, "Content-Length:");
            int content_len = cl ? atoi(cl) : 0;
            if (content_len < 0) content_len = 0;

            char *body = strstr(buf, "\r\n\r\n");
            if (body) {
                body += 4;
                size_t hdr_len = (size_t)(body - buf);
                size_t have_body = total_read > hdr_len ? total_read - hdr_len : 0;
                while (have_body < (size_t)content_len && total_read < sizeof(buf) - 1) {
#ifdef _WIN32
                    int more = recv(client_sock, buf + total_read,
                                    (int)(sizeof(buf) - 1 - total_read), 0);
#else
                    ssize_t more = recv(client_sock, buf + total_read,
                                        sizeof(buf) - 1 - total_read, 0);
#endif
                    if (more <= 0) break;
                    total_read += (size_t)more;
                    buf[total_read] = '\0';
                    have_body = total_read - hdr_len;
                }
            }

            watchdog_config_t wc;
            watchdog_get_config(&wc);
            double cpu = wc.cpu_threshold;
            double mem = wc.mem_threshold;
            double temp = wc.temp_threshold;

            if (body) {
                char local[1024];
                size_t avail = strlen(body);
                size_t copy = avail;
                if (content_len > 0 && (size_t)content_len < copy) {
                    copy = (size_t)content_len;
                }
                if (copy >= sizeof(local)) copy = sizeof(local) - 1;
                memcpy(local, body, copy);
                local[copy] = '\0';

                char *p = local;
                while (*p) {
                    if (strncmp(p, "cpu_threshold=", 14) == 0) cpu = atof(p + 14);
                    else if (strncmp(p, "mem_threshold=", 14) == 0) mem = atof(p + 14);
                    else if (strncmp(p, "temp_threshold=", 15) == 0) temp = atof(p + 15);
                    while (*p && *p != '&') p++;
                    if (*p == '&') p++;
                }
            }

            wc.cpu_threshold = cpu;
            wc.mem_threshold = mem;
            wc.temp_threshold = temp;
            wc.enabled = 1;
            watchdog_update_config(&wc);
            send_response(client_sock, 200, "application/json", "{\"status\":\"config updated\"}");
        } else {
            send_response(client_sock, 404, "text/plain", "Not found\n");
        }
    } else {
        send_response(client_sock, 405, "text/plain", "Method not allowed\n");
    }

    sock_close(client_sock);
}

void http_server_start(unsigned short port) {
#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        fprintf(stderr, "WSAStartup failed\n");
        return;
    }
#endif

    sock_t server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd == SOCK_INVALID) {
        perror("socket");
#ifdef _WIN32
        WSACleanup();
#endif
        return;
    }

    int opt = 1;
#ifdef _WIN32
    setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, (const char *)&opt, sizeof(opt));
#else
    setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
#endif

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);

    if (bind(server_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind");
        sock_close(server_fd);
#ifdef _WIN32
        WSACleanup();
#endif
        return;
    }
    if (listen(server_fd, 16) < 0) {
        perror("listen");
        sock_close(server_fd);
#ifdef _WIN32
        WSACleanup();
#endif
        return;
    }

    listen_fd = server_fd;
    server_running = 1;
    printf("HTTP server listening on http://localhost:%u/\n", port);

    while (server_running) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(server_fd, &rfds);

        struct timeval tv;
        tv.tv_sec = 0;
        tv.tv_usec = 250000; /* 250ms poll for clean shutdown */

#ifdef _WIN32
        int ready = select(0, &rfds, NULL, NULL, &tv);
#else
        int ready = select(server_fd + 1, &rfds, NULL, NULL, &tv);
#endif
        if (ready < 0) {
#ifndef _WIN32
            if (errno == EINTR) continue;
#endif
            break;
        }
        if (ready == 0) continue;

        sock_t client = accept(server_fd, NULL, NULL);
        if (client == SOCK_INVALID) continue;
        handle_client(client);
    }

    listen_fd = SOCK_INVALID;
    sock_close(server_fd);
#ifdef _WIN32
    WSACleanup();
#endif
}

void http_server_stop(void) {
    server_running = 0;
}
