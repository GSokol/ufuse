# All targets run inside the dev container.
PRESET ?= debug
export UID := $(shell id -u)
export GID := $(shell id -g)
RUN = docker compose run --rm dev

# Tracked and new files; the container's clang-format decides, as other versions format differently.
SOURCES = $(shell git ls-files --cached --others --exclude-standard '*.cpp' '*.hpp')

.PHONY: image configure build test mount-test format format-check shell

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

format: image
	$(RUN) clang-format -i $(SOURCES)

format-check: image
	$(RUN) clang-format --dry-run -Werror $(SOURCES)

shell: image
	$(RUN) bash
