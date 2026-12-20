# HomeSpan firmware (Apple HomeKit)

Not in use at the moment: all units run [`../esphome`](../esphome/README.md). Run the commands below from this
`homespan/` folder.

HomeKit bridge for Mitsubishi mini-splits. ESP32 + [HomeSpan](https://github.com/HomeSpan/HomeSpan) talking to the
indoor unit over CN105 with [SwiCago/HeatPump](https://github.com/SwiCago/HeatPump) (`Serial2`).

Build: `pio run` (env `esp32doit-devkit-v1`, platform pinned to espressif32 6.12.0, HomeSpan ~1.9.1).

## HomeKit model

| Service (IID) | Notes |
|---|---|
| HeaterCooler (10) | Active + target Heat / Cool / Auto; setpoint 16-31 °C on the Heating/Cooling threshold (Heat uses heating, Cool uses cooling, Auto uses both and maps them to the unit's single setpoint as the midpoint); RotationSpeed 0-3; SwingMode. The service Home Assistant turns into the `climate` entity with fan modes and swing. |
| Fan (18) | Active + RotationSpeed 0-5 (0 = QUIET, 1 = AUTO, 2-5 = speed 1-4). Drives fan-only. |
| Slat (21) | swing / tilt |
| Switch "Dehumidify" (27) | DRY mode (optional, see below) |

| Unit state | HeaterCooler Active | Fan Active | Dehumidify |
|---|---|---|---|
| Heat / Cool / Auto | 1 (target Heat / Cool / Auto) | 1 | 0 |
| **Fan-only (FAN)** | 0 | 1 | 0 |
| Dry | 0 | 0 | 1 |
| Off | 0 | 0 | 0 |

Writes: HeaterCooler Active=0 = unit off (cancels fan-only/dry); fan Active=1 while the HeaterCooler is inactive = fan-only; fan Active=0 = unit off.
The HeaterCooler target is only changed while the unit is heating/cooling/auto, so it remembers the last mode.

HeaterCooler fan speed (what Home Assistant's `off / low / medium / high` fan modes write):

| HA fan mode | RotationSpeed | Unit fan |
|---|---|---|
| off | 0 | AUTO (never powers the unit off) |
| low | 1 | speed 1 (QUIET also shows as low) |
| medium | 2 | speed 2 (3 also shows as medium) |
| high | 3 | speed 4 |

Swing on = vane SWING; swing off puts the vane back where it was before swinging.

IIDs: the HeaterCooler keeps the old Thermostat's IID 10 and its TemperatureDisplayUnits/CurrentTemperature IIDs (11/12),
and the Fan, Slat and Switch keep their IIDs (18, 21, 27), so Home Assistant keeps its entities across the 0.11 -> 0.12 update.
The new RotationSpeed and SwingMode live at 30 and 31 (`homeSpan.resetIID`). Do not reorder services.

## Per-device setup (serial monitor, 115200 baud)

| Command | Effect |
|---|---|
| `N <name>` | accessory name (restarts) |
| `n <serial>` | serial number, default `HP-<MAC>` (restarts) |
| `D <0\|1>` | hide/show the Dehumidify switch (restarts) |
| `c` | show config |
| `S <8 digits>` | HomeSpan built-in: set a unique pairing code (default is HomeSpan's `466-37-726`) |
| `W` / `?` | HomeSpan built-ins: WiFi setup / full command list |

Note: `build_type`/partition changes need one USB flash; after that, stored WiFi/pairing data is kept.

## OTA updates

Firmware 0.11+ has HomeSpan OTA enabled (password protected, with safe-load rollback).

1. Flash once over USB to get OTA in the board.
2. In the serial monitor run `O` and set an OTA password (stored in NVS, per board).
3. Upload wirelessly (board and computer on the same network):

```bash
HP_OTA_PASSWORD=<password> pio run -e ota -t upload --upload-port <hostname-or-ip>
```

The default hostname is `HomeSpan-<12 hex>.local` (printed at boot). Changing the partition table still needs a USB flash.
