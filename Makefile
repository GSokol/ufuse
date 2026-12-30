# All targets run inside the dev container.
PRESET ?= debug
export UID := $(shell id -u)
export GID := $(shell id -g)
RUN = docker compose run --rm dev

.PHONY: image configure build test mount-test shell

image:
	docker compose build

configure: image
	$(RUN) cmake --preset $(PRESET)

build: configure
	$(RUN) cmake --build --preset $(PRESET)

test: build
	$(RUN) ctest --preset $(PRESET)

mount-test: build
	$(RUN) env UFUSE_PRESET=$(PRESET) PYTHONDONTWRITEBYTECODE=1 python3 -m pytest -p no:cacheprovider tests/mount

shell: image
	$(RUN) bash
