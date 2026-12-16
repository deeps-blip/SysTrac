CC      = gcc
CFLAGS  = -Wall -Wextra -std=c11 -O2 -D_POSIX_C_SOURCE=200809L
LDFLAGS = -pthread
SRC     = src/main.c src/telemetry.c src/watchdog.c src/http_server.c src/dashboard.c
OBJ     = $(SRC:.c=.o)
TARGET  = syswatch

all: $(TARGET)

$(TARGET): $(OBJ)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

src/%.o: src/%.c
	$(CC) $(CFLAGS) $(LDFLAGS) -c $< -o $@

run: $(TARGET)
	./$(TARGET)

test: $(TARGET)
	./$(TARGET) --port 19876 & \
	SYSPID=$$!; sleep 1; \
	curl -sf http://localhost:19876/api/metrics | grep -q '"cpu_percent"' && echo "PASS: metrics endpoint" || { echo "FAIL: metrics endpoint"; kill $$SYSPID; exit 1; }; \
	curl -sf http://localhost:19876/api/alerts | grep -q '^\[' && echo "PASS: alerts endpoint" || { echo "FAIL: alerts endpoint"; kill $$SYSPID; exit 1; }; \
	curl -sf http://localhost:19876/ | grep -q '<html' && echo "PASS: dashboard endpoint" || { echo "FAIL: dashboard endpoint"; kill $$SYSPID; exit 1; }; \
	kill $$SYSPID; wait $$SYSPID 2>/dev/null || true

clean:
	rm -f $(OBJ) $(TARGET)

.PHONY: all clean run test
