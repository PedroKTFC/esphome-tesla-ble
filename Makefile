.DEFAULT_GOAL := help
PROJECT := tesla-ble
# Your configuration (copy tesla-ble.example.yml). Override with: make compile TARGET=other.yml
TARGET := $(PROJECT).yml
HOST_SUFFIX := ""

compile: .venv/touchfile $(TARGET)  ## Read the configuration and compile the binary.
	. .venv/bin/activate; esphome compile $(TARGET)

upload: compile ## Validate the configuration, create a binary, upload it, and start logs.
	if [ "$(HOST_SUFFIX)" = "" ]; then \
		. .venv/bin/activate; esphome run $(TARGET); \
	else \
		. .venv/bin/activate; esphome run $(TARGET) --device $(PROJECT)$(HOST_SUFFIX); \
	fi

logs: .venv/touchfile
	if [ "$(HOST_SUFFIX)" = "" ]; then \
		. .venv/bin/activate; esphome logs $(TARGET); \
	else \
		. .venv/bin/activate; esphome logs $(TARGET) --device $(PROJECT)$(HOST_SUFFIX); \
	fi

deps: .venv/touchfile ## Create the virtual environment and install the requirements.

.venv/touchfile: requirements.txt
	test -d .venv || python -m venv .venv
	. .venv/bin/activate && pip install -Ur requirements.txt
	touch .venv/touchfile

.PHONY: clean
clean: ## Remove the virtual environment and the esphome build directory
	rm -rf .venv
	rm -rf .esphome

.PHONY: help
help: ## Show help messages for make targets
	@grep -E '^[a-zA-\/Z_-]+:.*?## .*$$' $(firstword $(MAKEFILE_LIST)) \
		| sort \
		| awk 'BEGIN {FS = ":.*?## "}; {printf "\033[32m%-30s\033[0m %s\n", $$1, $$2}'


compile_docker: ## Compile the binary using docker
	docker run --rm -v $(PWD):/config ghcr.io/esphome/esphome compile /config/$(TARGET)
