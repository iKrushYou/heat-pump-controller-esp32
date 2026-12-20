// HomeKit bridge for Mitsubishi mini-splits (CN105 via SwiCago HeatPump) on ESP32 + HomeSpan.
//
// HomeKit model (one accessory; service order and IIDs are kept stable, see setup()):
//   HeaterCooler  Active + Heat / Cool / Auto target, thresholds, RotationSpeed 0..3, SwingMode  (the "air conditioner")
//   Fan           Active + RotationSpeed 0..5                (0=QUIET 1=AUTO 2..5 = speed 1..4)
//   Slat          swing + tilt
//   Switch        "Dehumidify" (DRY mode)                    (optional, see DeviceConfig)
//
// How unit modes map to HomeKit:
//   HEAT / COOL / AUTO -> HeaterCooler Active=1 with target Heat / Cool / Auto, fan Active=1
//   FAN                -> HeaterCooler Active=0, fan Active=1      (fan-only; used by the HA coil-dry automation)
//   DRY                -> HeaterCooler Active=0, fan Active=0, Dehumidify=1
//   power OFF          -> HeaterCooler Active=0, fan Active=0, Dehumidify=0
//   (the HeaterCooler target is only updated while the unit is heating/cooling/auto, so it remembers the last one)
//
// Write rules (HomeKit -> unit):
//   HeaterCooler Active=1     -> unit on in the target mode
//   HeaterCooler Active=0     -> unit off (cancels fan-only and dehumidify) unless fan Active=1 is in the same write -> FAN
//   HeaterCooler target       -> mode change while the unit is heating/cooling/auto; remembered only while it is off
//   fan Active=1              -> if HeaterCooler is inactive: unit on in FAN mode; if heating/cooling: no mode change
//   fan Active=0              -> unit off
//   Dehumidify on / off       -> DRY mode / unit off (only if it was in DRY)
//   HeaterCooler speed        -> 0 AUTO (never powers off), 1 low = speed 1, 2 medium = speed 2, 3 high = speed 4
//   HeaterCooler / Slat swing -> vane SWING; swing off restores the vane position from before swinging
//   Setpoint                  -> Heat: heating threshold, Cool: cooling threshold, Auto: midpoint of the two
#include <Arduino.h>
#include <HomeSpan.h>
#include <HeatPump.h>
#include <math.h>
#include "config.h"
#include "DeviceConfig.h"
#include "HpSync.h"

#define FIRMWARE_VERSION "0.12"

HeatPump heatPump;
HpSync hpSync;

// HeaterCooler
SpanCharacteristic *temperatureDisplayUnits;
SpanCharacteristic *currentTemperature;
SpanCharacteristic *hcActive;                     // 0 inactive, 1 active
SpanCharacteristic *hcCurrentState;               // 0 inactive, 1 idle, 2 heating, 3 cooling
SpanCharacteristic *hcTargetState;                // 0 auto, 1 heat, 2 cool
SpanCharacteristic *coolingThresholdTemperature;
SpanCharacteristic *heatingThresholdTemperature;
SpanCharacteristic *hcRotationSpeed;              // 0 auto, 1 low, 2 medium, 3 high (what HA's fan modes map onto)
SpanCharacteristic *hcSwingMode;

// Fan
SpanCharacteristic *fanActive;
SpanCharacteristic *fanRotationSpeed;

// Slat
SpanCharacteristic *currentSlatState;   // 0 fixed, 2 swinging
SpanCharacteristic *slatType;
SpanCharacteristic *slatSwingMode;
SpanCharacteristic *currentTiltAngle;
SpanCharacteristic *targetTiltAngle;

// Dehumidify switch (null when disabled)
SpanCharacteristic *dehumidifyOn = nullptr;

// ---------------------------------------------------------------- helpers

template<class T>
static void setIfChanged(SpanCharacteristic *c, T v) {
    if (c && c->getVal<T>() != v) c->setVal(v);
}

static void setIfChangedF(SpanCharacteristic *c, float v) {
    if (c && fabsf(c->getVal<float>() - v) > 0.01f) c->setVal(v);
}

// Same, but never touches a characteristic that is part of the HomeKit write being processed.
static void setUnlessWritten(SpanCharacteristic *c, int v) {
    if (c && !c->updated()) setIfChanged<int>(c, v);
}

static float snapTemp(float t) {
    t = roundf(t * 2.0f) / 2.0f;
    return constrain(t, HP_MIN_TEMP_C, HP_MAX_TEMP_C);
}

// ---------------------------------------------------------------- unit <-> HomeKit mapping

struct HkView {
    int active = 0;         // HeaterCooler Active
    int current = 0;        // CurrentHeaterCoolerState
    int target = -1;        // TargetHeaterCoolerState, -1 = leave as is (unit is not heating/cooling/auto)
    int fanActive = 0;
    int dehumidify = 0;
};

// One mapping, used both to publish what the unit reports and to predict state after a HomeKit write.
static HkView viewFor(const char *power, const char *mode, float setpoint) {
    HkView v;
    if (!power || strcmp(power, "ON") != 0 || !mode) return v;

    if (strcmp(mode, "HEAT") == 0) {
        v.active = 1; v.target = 1; v.current = 2; v.fanActive = 1;
    } else if (strcmp(mode, "COOL") == 0) {
        v.active = 1; v.target = 2; v.current = 3; v.fanActive = 1;
    } else if (strcmp(mode, "AUTO") == 0) {
        // The unit does not say whether it is heating or cooling in AUTO; infer from room vs setpoint.
        const float room = currentTemperature->getVal<float>();
        v.active = 1; v.target = 0; v.current = (room < setpoint) ? 2 : 3; v.fanActive = 1;
    } else if (strcmp(mode, "FAN") == 0) {
        v.fanActive = 1;
    } else if (strcmp(mode, "DRY") == 0) {
        v.dehumidify = 1;
    }
    return v;
}

static const char *modeForTarget(int target) {
    switch (target) {
        case 1: return "HEAT";
        case 2: return "COOL";
        default: return "AUTO";
    }
}

// HomeKit RotationSpeed 0..5 -> unit fan name
static const char *fanNameFor(int speed) {
    switch (speed) {
        case 0: return "QUIET";
        case 1: return "AUTO";
        case 2: return "1";
        case 3: return "2";
        case 4: return "3";
        case 5: return "4";
        default: return "AUTO";
    }
}

static int speedForFanName(const char *fan) {
    if (!fan) return 1;
    if (strcmp(fan, "QUIET") == 0) return 0;
    if (strcmp(fan, "AUTO") == 0) return 1;
    if (strcmp(fan, "1") == 0) return 2;
    if (strcmp(fan, "2") == 0) return 3;
    if (strcmp(fan, "3") == 0) return 4;
    if (strcmp(fan, "4") == 0) return 5;
    return 1;
}

// HeaterCooler RotationSpeed (HA fan modes off/low/medium/high = 0..3) <-> unit fan.
// 0 means "auto", not "off": power is Active's job, so dragging the slider to the bottom can never switch the unit off.
// Several unit speeds share a step on the way back (QUIET/1 -> low, 2/3 -> medium, 4 -> high); writing a step gives
// 1, 2 or 4, so what HA writes always reads back as the same step.
static const char *fanNameForHcSpeed(int speed) {
    switch (speed) {
        case 1: return "1";
        case 2: return "2";
        case 3: return "4";
        default: return "AUTO";
    }
}

static int hcSpeedForFanName(const char *fan) {
    if (!fan || strcmp(fan, "AUTO") == 0) return 0;
    if (strcmp(fan, "QUIET") == 0 || strcmp(fan, "1") == 0) return 1;
    if (strcmp(fan, "2") == 0 || strcmp(fan, "3") == 0) return 2;
    return 3;   // "4"
}

// Last vane position that was not SWING, so turning swing off puts the louver back where it was.
static const char *lastVane = "AUTO";

static const char *canonicalVane(const char *vane) {
    static const char *const names[] = {"AUTO", "1", "2", "3", "4", "5"};
    for (const char *n : names)
        if (vane && strcmp(vane, n) == 0) return n;
    return "AUTO";
}

static const char *vaneFromHomeKit() {
    const bool swingWritten = hcSwingMode->updated() || slatSwingMode->updated();
    const int swing = hcSwingMode->updated() ? hcSwingMode->getNewVal()
                    : slatSwingMode->updated() ? slatSwingMode->getNewVal()
                    : hcSwingMode->getVal();
    if (swing == 1) return "SWING";
    if (targetTiltAngle->updated()) {
        const int tilt = targetTiltAngle->getNewVal();
        if (tilt < 0) return "AUTO";
        if (tilt < 15) return "1";
        if (tilt < 30) return "2";
        if (tilt < 45) return "3";
        if (tilt < 60) return "4";
        return "5";
    }
    return swingWritten ? lastVane : nullptr;
}

// ---------------------------------------------------------------- unit -> HomeKit

static void printHP(const heatpumpSettings &s) {
    LOG1("unit: power=%s mode=%s temp=%.1f fan=%s vane=%s\n", s.power, s.mode, s.temperature, s.fan, s.vane);
}

// Called by HpSync only when no HomeKit write is pending/unverified, so this cannot clobber a write.
static void publishSettings(const heatpumpSettings &s) {
    if (!s.power || !s.mode || !s.fan || !s.vane) return;   // incomplete packet
    printHP(s);

    const float setpoint = constrain(s.temperature, HP_MIN_TEMP_C, HP_MAX_TEMP_C);
    const HkView v = viewFor(s.power, s.mode, setpoint);

    // The unit has one setpoint. Heat/Cool publish it on both thresholds (HA reads the one that matches the
    // target); Auto spreads it +/- AUTO_THRESHOLD_BAND_C so HomeKit shows a range.
    const int shownTarget = (v.target >= 0) ? v.target : hcTargetState->getVal();
    const float band = (shownTarget == 0) ? AUTO_THRESHOLD_BAND_C : 0.0f;
    setIfChangedF(heatingThresholdTemperature, constrain(setpoint - band, HP_MIN_TEMP_C, HP_MAX_TEMP_C));
    setIfChangedF(coolingThresholdTemperature, constrain(setpoint + band, HP_MIN_TEMP_C, HP_MAX_TEMP_C));

    if (v.target >= 0) setIfChanged<int>(hcTargetState, v.target);
    setIfChanged<int>(hcActive, v.active);
    setIfChanged<int>(hcCurrentState, v.current);
    setIfChanged<int>(fanActive, v.fanActive);
    setIfChanged<int>(dehumidifyOn, v.dehumidify);
    setIfChanged<int>(fanRotationSpeed, speedForFanName(s.fan));
    setIfChanged<int>(hcRotationSpeed, hcSpeedForFanName(s.fan));

    const bool swing = strcmp(s.vane, "SWING") == 0;
    if (!swing) lastVane = canonicalVane(s.vane);
    setIfChanged<int>(currentSlatState, swing ? 2 : 0);
    setIfChanged<int>(slatSwingMode, swing ? 1 : 0);
    setIfChanged<int>(hcSwingMode, swing ? 1 : 0);
}

static void publishRoomTemp(float celsius) {
    LOG1("room temperature=%.1f\n", celsius);
    currentTemperature->setVal(celsius);
}

// ---------------------------------------------------------------- HomeKit -> unit

// Turns the characteristics written in the current HomeKit transaction into one partial change set for the
// unit. Safe to call from every service's update() in the same transaction: queueing is idempotent.
static void onHomeKitWrite() {
    HpWrite w;

    const bool activeWritten = hcActive->updated();
    const int active = hcActive->getNewVal();
    const bool targetWritten = hcTargetState->updated();
    const int target = hcTargetState->getNewVal();
    const bool hcWasActive = hcActive->getVal() == 1;
    const bool fanActiveWritten = fanActive->updated();
    const int fanActiveNew = fanActive->getNewVal();
    const bool dehumWritten = dehumidifyOn && dehumidifyOn->updated();

    // --- power / mode
    if (activeWritten && active == 0) {
        if (fanActiveWritten && fanActiveNew == 1) {
            w.power = "ON";          // "off" and "fan on" in one write = fan-only
            w.mode = "FAN";
        } else {
            w.power = "OFF";         // HeaterCooler inactive = unit fully off, cancels fan-only/dry
        }
    } else if (activeWritten) {
        w.power = "ON";
        w.mode = modeForTarget(target);
    } else if (targetWritten) {
        if (hcWasActive) {           // mode change; while the unit is off/fan/dry the target is only remembered
            w.power = "ON";
            w.mode = modeForTarget(target);
        }
    } else if (dehumWritten) {
        if (dehumidifyOn->getNewVal() == 1) {
            w.power = "ON";
            w.mode = "DRY";
        } else if (dehumidifyOn->getVal() == 1) {
            w.power = "OFF";         // switching dehumidify off ends DRY
        }
    } else if (fanActiveWritten) {
        if (fanActiveNew == 0) {
            w.power = "OFF";         // fan off = unit off
        } else if (!hcWasActive && fanActive->getVal() == 0) {
            w.power = "ON";          // was off or drying; heating/cooling/fan-only are left alone
            w.mode = "FAN";
        }
    }

    // --- setpoint. Heat uses the heating threshold, Cool the cooling threshold, and in Auto the HomeKit range is
    // mapped to the unit's single setpoint (midpoint).
    const bool heatingWritten = heatingThresholdTemperature->updated();
    const bool coolingWritten = coolingThresholdTemperature->updated();
    if (heatingWritten || coolingWritten) {
        const int mode = targetWritten ? target : hcTargetState->getVal();
        if (mode == 1 && heatingWritten) {
            w.hasTemp = true;
            w.temperature = snapTemp(heatingThresholdTemperature->getNewVal<float>());
        } else if (mode == 2 && coolingWritten) {
            w.hasTemp = true;
            w.temperature = snapTemp(coolingThresholdTemperature->getNewVal<float>());
        } else if (mode == 0) {
            w.hasTemp = true;
            w.temperature = snapTemp((heatingThresholdTemperature->getNewVal<float>() +
                                      coolingThresholdTemperature->getNewVal<float>()) / 2.0f);
        }
    }

    // --- fan speed. Fan service: 0 means QUIET, but Apple Home also sends a lone 0 when you tap or drag the slider
    // to the bottom, so only honour 0 as QUIET while the fan is (or is being turned) on. HeaterCooler speed: 0 is AUTO.
    if (hcRotationSpeed->updated()) {
        w.fan = fanNameForHcSpeed(hcRotationSpeed->getNewVal());
    } else if (fanRotationSpeed->updated()) {
        const int speed = fanRotationSpeed->getNewVal();
        if (!(speed == 0 && fanActiveNew == 0)) w.fan = fanNameFor(speed);
    }

    // --- vane
    if (hcSwingMode->updated() || slatSwingMode->updated() || targetTiltAngle->updated()) w.vane = vaneFromHomeKit();

    if (w.empty()) return;

    // Show the predicted result right away (only on characteristics this write didn't set itself).
    if (w.power) {
        const char *mode = w.mode ? w.mode : "";
        const float sp = w.hasTemp ? w.temperature : heatingThresholdTemperature->getVal<float>();
        const HkView v = viewFor(w.power, mode, sp);
        if (v.target >= 0) setUnlessWritten(hcTargetState, v.target);
        setUnlessWritten(hcActive, v.active);
        setUnlessWritten(hcCurrentState, v.current);
        setUnlessWritten(fanActive, v.fanActive);
        setUnlessWritten(dehumidifyOn, v.dehumidify);
    }
    // Keep the two fan speed characteristics and the two swing characteristics in step right away.
    if (w.fan) {
        setUnlessWritten(hcRotationSpeed, hcSpeedForFanName(w.fan));
        setUnlessWritten(fanRotationSpeed, speedForFanName(w.fan));
    }
    if (w.vane) {
        const int swing = strcmp(w.vane, "SWING") == 0 ? 1 : 0;
        setUnlessWritten(hcSwingMode, swing);
        setUnlessWritten(slatSwingMode, swing);
        setUnlessWritten(currentSlatState, swing ? 2 : 0);
    }
    hpSync.queue(w);
}

// ---------------------------------------------------------------- HomeKit services

struct HeaterCoolerController final : Service::HeaterCooler {
    HeaterCoolerController() {
        // Characteristic order fixes the IIDs: TemperatureDisplayUnits=11 and CurrentTemperature=12 are the same
        // IIDs the old Thermostat service used, so HA keeps the sensor and unit-select entities.
        temperatureDisplayUnits = new Characteristic::TemperatureDisplayUnits(1); // 1 = Fahrenheit
        currentTemperature = new Characteristic::CurrentTemperature(21);
        hcActive = new Characteristic::Active();
        hcCurrentState = new Characteristic::CurrentHeaterCoolerState();
        hcTargetState = new Characteristic::TargetHeaterCoolerState();   // 0 auto, 1 heat, 2 cool (HAP default range)
        coolingThresholdTemperature = new Characteristic::CoolingThresholdTemperature(22);
        coolingThresholdTemperature->setRange(HP_MIN_TEMP_C, HP_MAX_TEMP_C, 0.5);
        heatingThresholdTemperature = new Characteristic::HeatingThresholdTemperature(20);
        heatingThresholdTemperature->setRange(HP_MIN_TEMP_C, HP_MAX_TEMP_C, 0.5);
        // The Fan service starts at IID 18, so the characteristics added in 0.12 live past the end of the old
        // layout (Switch ends at 29). HA only needs the service and these characteristic types, not contiguous IIDs.
        homeSpan.resetIID(30);
        hcRotationSpeed = new Characteristic::RotationSpeed(0);
        hcRotationSpeed->setRange(0, 3, 1);   // HA computes low/medium/high from (min+1 .. max) = 1..3
        hcSwingMode = new Characteristic::SwingMode();
    }

    boolean update() override {
        onHomeKitWrite();
        return true;
    }

    // HomeSpan calls this every poll cycle. It drives the whole unit link (see HpSync.h).
    void loop() override {
        hpSync.loop();
    }
};

struct FanController final : Service::Fan {
    FanController() {
        fanActive = new Characteristic::Active();
        fanRotationSpeed = new Characteristic::RotationSpeed();
        fanRotationSpeed->setRange(0, 5, 1);
    }

    boolean update() override {
        onHomeKitWrite();
        return true;
    }
};

struct SlatController final : Service::Slat {
    SlatController() {
        currentSlatState = new Characteristic::CurrentSlatState();
        slatType = new Characteristic::SlatType(1);
        slatSwingMode = new Characteristic::SwingMode();
        currentTiltAngle = new Characteristic::CurrentTiltAngle();
        targetTiltAngle = new Characteristic::TargetTiltAngle();
    }

    boolean update() override {
        onHomeKitWrite();
        return true;
    }
};

struct DehumidifySwitch final : Service::Switch {
    DehumidifySwitch() {
        dehumidifyOn = new Characteristic::On();
        new Characteristic::ConfiguredName("Dehumidify");
    }

    boolean update() override {
        onHomeKitWrite();
        return true;
    }
};

// ---------------------------------------------------------------- setup

TaskHandle_t h_HK_poll;

[[noreturn]] void HK_poll(void *) {
    for (;;) {
        homeSpan.poll();
    }
}

void setup() {
    Serial.begin(115200);
    deviceConfig.load();

    homeSpan.setLogLevel(1);
    if (STATUS_PIN > 0) homeSpan.setStatusPin(STATUS_PIN);
    if (CONTROL_PIN > 0) homeSpan.setControlPin(CONTROL_PIN);
    homeSpan.setSketchVersion(FIRMWARE_VERSION);
    // OTA: password-protected (set it once with the "O" serial command); safe-load rolls
    // back to the previous firmware if the new one fails to boot and reconnect.
    homeSpan.enableOTA(true, true);
    homeSpan.begin(Category::Thermostats, deviceConfig.name.c_str());
    registerDeviceCommands();

    new SpanAccessory();

    new Service::AccessoryInformation();
    new Characteristic::Name(deviceConfig.name.c_str());
    new Characteristic::Manufacturer("HomeSpan");
    new Characteristic::SerialNumber(deviceConfig.serial.c_str());
    new Characteristic::Model("Thermostat");
    new Characteristic::FirmwareRevision(FIRMWARE_VERSION);
    new Characteristic::Identify();

    new Service::HAPProtocolInformation();
    new Characteristic::Version("1.1.0");

    if (!heatPump.connect(&Serial2)) {
        LOG0("failed to connect to the heat pump\n");
    }
    // Deliberately NOT enableAutoUpdate()/enableExternalUpdate(): HpSync does all writing and verifying.

    // Service order and IIDs are part of the HomeKit/HA identity of each entity: do not reorder, only append.
    // The HeaterCooler takes the Thermostat's old IID 10 and uses 11..17 like it did; the Fan is pinned back to 18.
    new HeaterCoolerController();
    homeSpan.resetIID(18);
    new FanController();
    new SlatController();
    if (deviceConfig.dehumidify) new DehumidifySwitch();

    hpSync.begin(&heatPump, publishSettings, publishRoomTemp);

    xTaskCreatePinnedToCore(HK_poll, "HK_poll", 16384, nullptr, 1, &h_HK_poll, 0);
    delay(1000);
}

void loop() {
}
