FROM esphome/esphome

COPY . /app
WORKDIR /app
# Needs your tesla-ble.yml and secrets.yaml in the build context
ARG TARGET=tesla-ble.yml
# Compile
RUN esphome compile "${TARGET}"
