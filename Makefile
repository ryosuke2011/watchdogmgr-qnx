CC = qcc -Vgcc_ntox86_64
CFLAGS = -Wall -O2 -Isrc
all: build/wdog build/wdog-client build/wdog-swarm build/wdog-chaos
build/wdog: src/wdog.c src/wdog.h
	@mkdir -p build
	$(CC) $(CFLAGS) -o $@ src/wdog.c
build/wdog-client: src/wdog_client.c src/wdog.h
	@mkdir -p build
	$(CC) $(CFLAGS) -o $@ src/wdog_client.c
build/wdog-swarm: src/wdog_swarm.c src/wdog.h
	@mkdir -p build
	$(CC) $(CFLAGS) -o $@ src/wdog_swarm.c
build/wdog-chaos: src/wdog_chaos.c src/wdog.h
	@mkdir -p build
	$(CC) $(CFLAGS) -o $@ src/wdog_chaos.c
build/wdog-example: examples/telemetry_service.c src/wdog.h
	@mkdir -p build
	$(CC) $(CFLAGS) -o $@ examples/telemetry_service.c
clean:
	rm -rf build
