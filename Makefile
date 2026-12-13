.PHONY: help build test devices guard fmt stand e2e bench fullstand demo demo-check docker-demo docker-accept-direct image qemu check docker-check

# Targets people actually run; the long form is README.md section 15.1.
help:
	@echo "make check          build + test + guard (Linux), what ci.yml runs"
	@echo "make docker-check   the same + e2e scenarios in ubuntu:24.04 (Mac)"
	@echo "make e2e            scenarios with edge on this machine (Linux); SCENARIO=<file>"
	@echo "make bench          README 15.2 checks (Linux, or inside make docker-check; needs ci/requirements-bench.txt)"
	@echo "make docker-demo    the demo with edge inside ubuntu:24.04 (Mac or Linux with Docker, no app)"
	@echo "make docker-accept-direct  R-10 by hand: edge on port 9100 with no broker; PROVISION=<provision.properties>"
	@echo "make fullstand      whole stand from CI artifacts; RUN=<id> ANDROID=skip"
	@echo "make demo           the stand kept up, send frames and watch (docs/DEMO.md); ANDROID=skip DEMO_EDGE=qemu|host|broker"
	@echo "make stand          MQTT broker TLS + ACL smoke test (Docker)"
	@echo "make image / qemu   Yocto image build / boot it (hours cold; Linux)"
	@echo "docs: README.md 15.1, docs/CI.md, docs/TESTING.md"

BUILD_DIR := build

build:
	cmake -S . -B $(BUILD_DIR)
	cmake --build $(BUILD_DIR) -j

test: build
	ctest --test-dir $(BUILD_DIR) --output-on-failure -LE devices
	python3 -m unittest discover -s emulator/tests -p 'test_cli.py'
	python3 -m unittest discover -s ci -p 'test_demo.py'
	python3 -m unittest discover -s emulator/tests -p 'test_*spec.py'
	python3 -m unittest discover -s ci -p 'test_*spec.py'

# Runs only the scenarios that need vcan/i2c-stub/gpio-sim kernel modules
# (ctest label "devices"). Requires root; see emulator/README.md.
devices: build
	ctest --test-dir $(BUILD_DIR) --output-on-failure -L devices

guard:
	python3 ci/guard.py

fmt:
	find emulator rpi-app -name '*.cpp' -o -name '*.hpp' | xargs clang-format -i

# MQTT stand smoke test (TLS + ACL); see emulator/stand/smoke.sh.
stand:
	bash emulator/stand/smoke.sh

# Integration scenarios (tests/e2e/*.json): edge on this machine against a throwaway TLS broker.
# SCENARIO=<file> runs one. Needs mosquitto + mosquitto-clients (Linux; use `make docker-check` on
# a Mac). Results: build/stand/junit.xml and build/stand/<scenario>/. See docs/TESTING.md.
e2e: build
	EDGE_BIN=$(BUILD_DIR)/rpi-app/edge python3 ci/stand.py run $(or $(SCENARIO),$(wildcard tests/e2e/*.json))

ifeq ($(strip $(SCENARIO)$(filter qemu,$(EDGE))),)
	EDGE_BIN=$(BUILD_DIR)/rpi-app/edge python3 ci/stand_acl.py
endif

# README 15.2 checks: the scripts the README 15.2 section lists, run in order.
# Needs paho-mqtt 2.x (ci/requirements-bench.txt).
bench: build
	python3 ci/stand_position.py $(BUILD_DIR)/rpi-app/edge
	python3 emulator/stand/mesh_temperature.py --processes
	python3 ci/stand_direct_temperature.py $(BUILD_DIR)/rpi-app/edge
	python3 ci/stand_temperature.py --edge $(BUILD_DIR)/rpi-app/edge
	python3 ci/stand_temperature.py
	python3 ci/stand_order.py $(BUILD_DIR)/rpi-app/edge
	python3 ci/stand_config.py $(BUILD_DIR)/rpi-app/edge
	python3 ci/stand_restart.py $(BUILD_DIR)/rpi-app/edge
	python3 ci/stand_paths.py $(BUILD_DIR)/rpi-app/edge
	python3 ci/stand_direct.py $(BUILD_DIR)/rpi-app/edge

# The whole stand from CI artifacts (image in QEMU, broker, emulator CLI, and the app if an Android
# emulator is running); builds nothing. RUN=<stand.yml run id> picks a bundle. See docs/CI.md.
fullstand:
	bash ci/fullstand.sh

# Interactive demo of the whole chain; picks what this machine can run (docs/DEMO.md). Host-mode edge
# needs `make build` first (Linux); without it, or on a Mac, the image from `make fullstand` is used.
demo:
	EDGE_BIN=$(BUILD_DIR)/rpi-app/edge python3 ci/demo.py

# The same chain scripted (valid, invalid, valid frame), exit code 0/1; docker-check runs it.
demo-check:
	EDGE_BIN=$(BUILD_DIR)/rpi-app/edge python3 ci/demo.py --auto

# Yocto image build; heavy, not part of the fast local loop. See docs/CI.md.
image:
	bash yocto/build.sh

# Boots the image from `make image`; Linux only, see yocto/run-qemu.sh.
qemu:
	bash yocto/run-qemu.sh

# What CI runs on every PR. Run this before pushing.
check: build test guard

# `make check` and `make e2e` inside ubuntu:24.04, for a Mac (periph needs Linux). Own build dir so the
# container's CMake cache never mixes with a host one; it stays under build/ because
# ci/guard.py skips only paths with a part named exactly "build". Does not cover `devices`
# (kernel modules).
docker-check:
	docker build -q -f ci/dev.Dockerfile -t mes-dev .
	docker run --rm -e CI=1 -v "$(CURDIR)":/repo mes-dev make check e2e demo-check bench BUILD_DIR=build/docker

# Demo with edge inside the container: no QEMU, no app.
docker-demo:
	docker build -q -f ci/dev.Dockerfile -t mes-dev .
	docker run --rm -it -v "$(CURDIR)":/repo mes-dev make build demo ANDROID=skip DEMO_EDGE=host BUILD_DIR=build/docker

# R-10 by hand (docs/acceptance/COMMANDS.md, «Р-10»): edge in mes-dev with the direct port published, no broker;
# the app enters 10.0.2.2:9100. PROVISION is provision.properties of the enrolment, a path inside the repo
# (the container sees only the repo): copy it to build/accept-direct/provision.properties first.
docker-accept-direct:
	@test -n "$(PROVISION)" || { echo "задайте PROVISION=<provision.properties внутри репозитория>" >&2; exit 1; }
	@case "$(PROVISION)" in /*|*..*|*[!A-Za-z0-9._/-]*) echo "PROVISION: путь относительно корня репозитория, без .. и без пробелов и кавычек" >&2; exit 1;; esac
	@test -f "$(PROVISION)" || { echo "нет файла $(PROVISION) (docs/acceptance/COMMANDS.md, «Р-10»)" >&2; exit 1; }
	docker build -q -f ci/dev.Dockerfile -t mes-dev .
	docker run --rm -p 127.0.0.1:9100:9100 -v "$(CURDIR)":/repo mes-dev sh -c "make build BUILD_DIR=build/docker && exec python3 ci/accept_direct.py build/docker/rpi-app/edge --provision $(PROVISION) --port 9100"
