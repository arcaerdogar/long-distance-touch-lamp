# Long Distance Touch Lamp

ESP32-based touch lamp project with Wi-Fi + MQTT control over TLS.

## Features

- Touch-driven lamp behavior (fade, heartbeat animation)
- MQTT remote control (`ON` / `OFF`)
- Two firmware variants in one repo:
  - `esp32doit-devkit-v1` (builds `src/main.cpp`)
  - `esp32doit-devkit-v1-temp` (builds `src/temp.cpp`)
- Build-time environment configuration via `.env`

## Tech Stack

- PlatformIO
- ESP32 Arduino framework
- PubSubClient (`knolleary/PubSubClient`)

## Project Structure

- `src/main.cpp` — primary firmware variant
- `src/temp.cpp` — alternative/test firmware variant
- `platformio.ini` — PlatformIO environments and build config
- `extra_scripts/load_env.py` — generates `include/env_config.h` from `.env`
- `.env.example` — template for local secrets

## Environment Configuration

Create a `.env` file in project root (copy from `.env.example`):

```env
ENV_WIFI_SSID=YourWiFiName
ENV_WIFI_PASSWORD=YourWiFiPassword

ENV_MQTT_SERVER=example.s1.eu.hivemq.cloud
ENV_MQTT_PORT=8883
ENV_MQTT_USER=your_mqtt_user
ENV_MQTT_PASS=your_mqtt_password
ENV_MQTT_CLIENT_ID=ESP32_Client_01
ENV_MQTT_TOPIC_CONTROL=ev/lamba/kontrol
```

The pre-build script generates `include/env_config.h` from these values.

## Build

### Main variant

```bash
pio run -e esp32doit-devkit-v1
```

### Temp variant

```bash
pio run -e esp32doit-devkit-v1-temp
```

## Upload

```bash
pio run -e esp32doit-devkit-v1 -t upload
# or
pio run -e esp32doit-devkit-v1-temp -t upload
```

## Serial Monitor

```bash
pio device monitor -b 115200
```

## MQTT Usage

- Control topic: `ev/lamba/kontrol` (or your `ENV_MQTT_TOPIC_CONTROL`)
- Payloads:
  - `ON`

## Security Notes

- Do **not** commit `.env`
- Do **not** commit generated `include/env_config.h`
- Rotate credentials if they were ever pushed publicly

## License

No license file is currently defined in this repository.
