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
# Cross-project integration (2026-12-14): the PulseGuard patient
# monitor supervising itself through /dev/wdog. vitals_mon_wdog.c is
# PulseGuard's vitals_mon.c plus the marked WDOG SHIM block; ecg-gen
# and the stock vitals-mon are built from the sibling PulseGuard
# project (../qnx-pulseguard) so the guest run uses the real
# generator and an unmodified-monitor control.
PGDIR = ../qnx-pulseguard
build/wdog-pgmon: examples/vitals_mon_wdog.c examples/pulseguard.h src/wdog.h
	@mkdir -p build
	$(CC) -Wall -O2 -Iexamples -Isrc -o $@ examples/vitals_mon_wdog.c -lm
build/ecg-gen: $(PGDIR)/src/ecg_gen.c examples/pulseguard.h
	@mkdir -p build
	$(CC) -Wall -O2 -Iexamples -o $@ $(PGDIR)/src/ecg_gen.c -lm
build/vitals-mon: $(PGDIR)/src/vitals_mon.c examples/pulseguard.h
	@mkdir -p build
	$(CC) -Wall -O2 -Iexamples -o $@ $(PGDIR)/src/vitals_mon.c -lm
clean:
	rm -rf build
