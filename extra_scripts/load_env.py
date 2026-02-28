from pathlib import Path

Import("env")


def _parse_env_file(path: Path):
    values = {}
    if not path.exists():
        return values

    for raw_line in path.read_text(encoding="utf-8").splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#"):
            continue

        if "=" not in line:
            continue

        key, value = line.split("=", 1)
        key = key.strip()
        value = value.strip()

        if not key:
            continue

        if value and ((value[0] == '"' and value[-1] == '"') or (value[0] == "'" and value[-1] == "'")):
            value = value[1:-1]

        values[key] = value

    return values


def _to_header_value(value: str):
    if value.isdigit():
        return value

    escaped = value.replace("\\", "\\\\").replace('"', '\\"')
    return f'"{escaped}"'


project_dir = Path(env["PROJECT_DIR"])
env_file = project_dir / ".env"
env_values = _parse_env_file(env_file)

required_keys = [
    "ENV_WIFI_SSID",
    "ENV_WIFI_PASSWORD",
    "ENV_MQTT_SERVER",
    "ENV_MQTT_PORT",
    "ENV_MQTT_USER",
    "ENV_MQTT_PASS",
    "ENV_MQTT_CLIENT_ID",
    "ENV_MQTT_TOPIC_CONTROL",
]

missing = [item for item in required_keys if item not in env_values or env_values[item] == ""]
if missing:
    raise RuntimeError(
        ".env is missing required keys: " + ", ".join(missing)
    )

header_path = project_dir / "include" / "env_config.h"

header_lines = [
    "#pragma once",
    "",
    "// Auto-generated from .env by extra_scripts/load_env.py",
    "// Do not commit this file.",
    "",
]

for key in required_keys:
    header_lines.append(f"#define {key} {_to_header_value(env_values[key])}")

header_lines.append("")
header_content = "\n".join(header_lines)

header_path.write_text(header_content, encoding="utf-8")
