/*
 * MagicBox — Firmware v2: Serial + WiFi with an access-point setup portal
 *
 * Sensors : VEML7700 (light) · BME280 (T/H/P) · MPU-6500 (IMU)
 *           SCD41 (CO₂ + T/H), read every 5 s (its hardware cycle); the
 *           last values are repeated in every 1 Hz packet
 *           Adafruit STEMMA Soil Sensor (seesaw, I2C 0x36-0x39), optional:
 *           capacitive moisture + chip temperature at 1 Hz
 *           SGP30 (GY-SGP30 board, I2C 0x58), optional: TVOC + eCO₂ at 1 Hz,
 *           humidity-compensated from the BME280 (or SCD41)
 *           SGP41 (I2C 0x59), optional: Sensirion VOC Index and NOx Index
 *           at 1 Hz, humidity-compensated from the BME280 (or SCD41)
 *           BMV080 (DFRobot SEN0663 board, I2C 0x54-0x57), optional:
 *           PM1 / PM2.5 / PM10 at ~1 Hz, fanless laser particle counter;
 *           also found with its SDA and SCL wires crossed (2.4.3)
 * Wiring  : SDA=GPIO21  SCL=GPIO22  VCC=3.3V  GND=GND
 * Baud    : 115200
 *
 * WiFi setup (first start / no saved network):
 *   1. The box opens an open access point "MagicBox-XXXX".
 *   2. Join it with a phone or laptop. Some phones open the setup page
 *      by themselves; otherwise browse to 192.168.4.1 (Samsung phones
 *      first ask "Internet may not be available": Connect only this time).
 *   3. Pick the classroom network (2.4 GHz only), type the password, save.
 *   4. The box restarts and joins that network by itself from then on.
 *
 *   WiFi reset: hold the BOOT button while powering the box
 *   (erases the saved network and reopens the setup portal).
 *
 * Transport:
 *   - Serial: always on, identical to firmware v1
 *   - WiFi  : auto-discovery of the PC app. The app broadcasts a UDP
 *     beacon "MAGICBOX:EDUGEOLAB:<ip>:<port>" on port 8766 every 3 s
 *     (see core/wifi_manager.py). The ESP listens for the beacon,
 *     then opens a TCP connection and streams the same lines it
 *     prints on Serial. The app deduplicates packets received on
 *     both transports by ts_ms, so dual streaming is safe.
 *
 * Boot output (once, on both transports):
 *   DEVICE: BOX_XXXX
 *   TYPE: MULTI
 *   SENSORS: LUX,WHITE,RAW,T,H,P,ALT,AX,AY,AZ,GX,GY,GZ,CO2,TEMP_SCD,HUM_SCD,SOIL,SOIL_T,TVOC,ECO2,VOC_IDX,NOX_IDX,PM1,PM25,PM10
 *   FW: 2.4.2
 *   IMU_MOUNT: FLIPPED            (or NORMAL, see below)
 *
 * Commands (one line, over USB or the WiFi link; the Arduino Serial
 * Monitor works too, any line ending):
 *   IMU_MOUNT NORMAL    the motion sensor sits the right way up on this
 *                       board (the corrected PCB): readings pass unchanged
 *   IMU_MOUNT FLIPPED   the sensor sits upside down (every box built before
 *                       the corrected PCB): readings are turned over, the
 *                       default
 *   INFO                print the header lines again
 *   SGP_BASELINE CLEAR  forget the SGP30 baseline kept in the box (after
 *                       a week or more unpowered, or a new sensor)
 *   HOTPLUG             print, on USB only, which sensors are running and
 *                       how long the search for the missing ones takes
 * The mounting is kept in the box (NVS namespace "magicbox_hw"), survives
 * power-off and reflashing, and is NOT erased by the BOOT-button WiFi reset.
 *
 * Loop output:
 *    1 Hz  {"id":"BOX_XXXX","ts_ms":N,"data":{"lux":...,"T":...,...}}
 *          Soil sensor, when fitted: "SOIL" = raw capacitance (about 200
 *          in dry air, up to ~2000 in wet soil or water; no unit, each
 *          sensor needs its own dry/wet calibration), "SOIL_T" = °C of the
 *          sensor's chip (±2 °C, not a soil thermometer).
 *          SGP30, when fitted: "TVOC" (ppb) and "ECO2" (ppm, an estimate
 *          from the same gas signal, NOT a CO₂ measurement), left out for
 *          the first 15 s after power-up, while the sensor warms up.
 *          SGP41, when fitted: "VOC_IDX" and "NOX_IDX", Sensirion's gas
 *          indices (1-500, no unit). VOC 100 = the average of the last
 *          ~24 h in that room, higher = more VOCs than usual; NOx 1 =
 *          clean, higher = NO2/NO present (gas stove, traffic). Both are
 *          left out for the first ~55 s (10 s conditioning + the
 *          algorithm's 45 s start-up).
 *          BMV080, when fitted: "PM1", "PM25", "PM10" (µg/m³, 1 µg/m³
 *          steps), left out for the first 15 s, and whenever the sensor
 *          reports something static in front of its laser (a lid, a
 *          wall or a hand within ~35 cm above the lens); then
 *          "PM_OBS": 1 is sent instead (2.4.4), and nothing when clear.
 *   50 Hz  {"id":"BOX_XXXX","ts_ms":N,"imu_hz":50,"imu":[[ax,ay,az,gx,gy,gz]]}
 *
 * Sensors plugged in or pulled out while the box runs (2.5.2):
 *   Once a second the box asks, on the I2C bus, only the addresses of the
 *   sensors it does NOT have (a sensor that works is never touched). One
 *   that answers twice in a row (a connector being pushed in bounces) is
 *   started, and the header lines are sent again with the new SENSORS:
 *   list. A sensor that stops answering (2 readings in a row at 1 Hz,
 *   0.5 s for the motion sensor, 12 s without a result for the SCD41) is
 *   left out of the packets at once, the headers are sent again, and it
 *   is looked for like any missing sensor. A connector pushed in live can
 *   hold SDA or SCL low: the box then clocks the bus free (9 pulses +
 *   STOP) and restarts it; nothing waits on a stuck bus. The BMV080 is
 *   looked for at power-up only (its driver stops the box for 1-2 s).
 *   The data lines and the meaning of every key are those of 2.5.1.
 *
 * TCP connect is non-blocking (the loop keeps streaming while the
 * handshake is pending) and backs off 5 → 10 → 20 → 40 → 60 s after
 * failures, so a PC firewall that silently drops port 8765 costs
 * nothing but a log line.
 *
 * TCP writes never block the loop (2.5.1): lines wait in a small queue
 * that is written every 100 ms without waiting. If the network backs up,
 * only 50 Hz IMU lines are left out; the 1 Hz packet arrives late rather
 * than not at all, and after 10 s with nothing sent the session is
 * closed and reopened.
 *
 * Libraries (Arduino Library Manager):
 *   Adafruit VEML7700 · Adafruit BME280 · Adafruit Unified Sensor · ArduinoJson
 *   SparkFun SCD4x Arduino Library · Adafruit seesaw Library
 *   Adafruit SGP30 Sensor · Sensirion Gas Index Algorithm (SGP41 indices;
 *   the SGP41 itself is driven with plain Wire calls)
 *   DFRobot_BMV080 (not in the Library Manager: ZIP from
 *   github.com/DFRobot/DFRobot_BMV080, Sketch > Include Library > Add .ZIP;
 *   it carries Bosch's precompiled driver for the ESP32)
 *   (WiFi, WebServer, DNSServer, Preferences come with the ESP32 core)
 */

#include <WiFi.h>
#include <esp_wifi.h>     // esp_wifi_set_protocol (802.11b/g only)
#include <WiFiUdp.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <Preferences.h>
#include <Wire.h>
#include <ArduinoJson.h>
#include <Adafruit_VEML7700.h>
#include <Adafruit_Sensor.h>
#include <Adafruit_BME280.h>
#include <SparkFun_SCD4x_Arduino_Library.h>
#include <Adafruit_seesaw.h>
#include <Adafruit_SGP30.h>
#include <DFRobot_BMV080.h>
#undef ERR_OK   // DFRobot's macro breaks lwip's err_enum_t (ERR_OK = 0)
#include <VOCGasIndexAlgorithm.h>
#include <NOxGasIndexAlgorithm.h>
#include <lwip/sockets.h>   // non-blocking TCP connect (socket/fcntl/select)
#include <esp_netif.h>      // DHCP option 114: captive-portal address
#include <driver/gpio.h>    // gpio_get_level: SDA/SCL read while Wire owns them

// ── Firmware version ────────────────────────────────────────────
// 2.0.0  serial + WiFi dual transport (based on serial_only 1.2.0)
// 2.1.0  AP provisioning portal — no hardcoded credentials; saved in NVS
// 2.2.0  SCD41 (CO2 + T/H) support — 5 s read cycle, cached into 1 Hz packet
// 2.2.1  T/H/P sent with 2 decimals (visible trend, no more 0.1° steps);
//        IMU correction switched to flip-about-Y (tilt test showed roll
//        mirrored with the X variant)
// 2.2.2  I2C bus at 100 kHz — the SCD41 tops out at 100 kHz and at
//        400 kHz it corrupted the bus, making the MPU disappear
// 2.2.3  IMU self-healing: boot init retries + automatic bus reset and
//        re-init after ~0.5 s of failed reads (loose wire / brownout /
//        stuck bus no longer kills the accelerometer until reboot)
// 2.2.4  Proper 9-clock I2C bus unstick before recovery — SCD41 clock-
//        stretch can hold SDA low; Wire.end() alone doesn't release it.
//        BME280 / VEML7700 now retry twice at boot for the same reason.
//        Recovery gives up after 30 attempts and disables the IMU so
//        BME/CO2 keep running cleanly without noise in Serial Monitor.
// 2.2.5  VEML7700 non-blocking auto-range (gain/integration ladder,
//        lux no longer saturates at ~3.8 klx; Vishay non-linearity
//        correction; WHITE/RAW rescaled to the old gain-1/100 ms scale).
//        MPU-6500 digital low-pass ~20 Hz (CONFIG/ACCEL_CONFIG2 = 0x04)
//        against aliasing at the 50 Hz output rate.
//        Non-blocking TCP connect + exponential backoff (5 s → 60 s).
//  2.2.6 Config portal in English, named MagicBox; lists the 2.4 GHz
//        networks it sees with signal strength, escapes odd network
//        names, announces itself by DHCP option 114 and, while nobody
//        is on it, retries the saved network every 2 minutes. The serial
//        line says WHY a join failed (not found / 5 GHz, wrong password).
//        The setup network is called MagicBox-XXXX (was CutiaMagica-XXXX).
// 2.3.0  The box keeps which way up its motion sensor is mounted
//        (IMU_MOUNT FLIPPED/NORMAL command, saved in NVS, announced as a
//        header line), so boards with the sensor the right way up need no
//        tick in the app. Default FLIPPED = same readings as 2.2.6.
//        INFO command reprints the header lines.
// 2.4.0  Optional Adafruit STEMMA Soil Sensor (seesaw, first found of
//        0x36-0x39): SOIL (raw capacitance) + SOIL_T (chip °C) at 1 Hz.
//        Optional SGP30 (0x58): TVOC (ppb) + eCO2 (ppm) at 1 Hz, after a
//        15 s warm-up; absolute humidity from BME280/SCD41 every 60 s;
//        baseline saved in NVS after 12 h of running, then hourly, and
//        restored at boot (SGP_BASELINE CLEAR forgets it).
//        Absent = ignored; everything else unchanged.
// 2.4.1  Optional BMV080 particulate sensor (DFRobot SEN0663, first found
//        of 0x57-0x54): PM1, PM25, PM10 in µg/m³ at ~1 Hz, continuous
//        mode, "balanced" algorithm, obstruction detection on (values
//        left out while obstructed), first 15 s left out.
// 2.4.2  Optional SGP41 (0x59): VOC_IDX + NOX_IDX (Sensirion Gas Index
//        Algorithm) at 1 Hz; self-test at boot, 10 s NOx conditioning,
//        T/RH compensation from BME280/SCD41 every second. Plain Wire
//        calls, the command sent one tick and read the next, so the
//        50 ms measurement never waits in the loop.
// 2.4.3  BMV080 wired with SDA and SCL crossed: when it does not answer
//        on the normal lines the box looks for it on the crossed ones,
//        says so on Serial and turns the bus round around each driver
//        call (9 clocks + STOP on the way back for the other sensors).
// 2.4.4  While the BMV080 reports something static in front of its
//        laser, the packet carries "PM_OBS":1 in place of the PM values,
//        so the application can tell the teacher instead of showing a
//        sensor that has silently stopped.
// 2.5.0  2.4.4 becomes the classroom firmware: the optional sensors of
//        the EASE summer school (soil probe, SGP30, SGP41, BMV080) are now
//        part of the one MagicBox firmware. Nothing else changed; a box
//        without them sends exactly what 2.3.0 sent.
// 2.5.1  WiFi that stays up all day (2026-11-09). A box that lost the
//        network (router dropped it) never came back: the ESP32 core
//        rejoins only for some disconnect reasons. The box now rejoins by
//        itself when the ESP32 core gives up (15, 30, then every 60 s),
//        without cutting into a join in progress, and says why it dropped
//        (reason + signal) on Serial. A slow network no longer freezes the
//        box for 10-20 s inside a TCP write: lines wait in a queue that
//        is written every 100 ms without waiting (~10 TCP segments a
//        second instead of 51, the lwIP limit is 16 unacknowledged), and
//        after 10 s with nothing sent the session is closed and reopened.
//        When the network backs up only 50 Hz IMU lines are left out;
//        the 1 Hz packet, the headers and command replies always go
//        (first try skipped every kind alike, so over WiFi the 1 Hz
//        values arrived only every 5-10 s). WiFi power saving is off
//        (boxes run on USB).
//        Joins as 802.11b/g only: the INCDFP access point kept dropping
//        boxes on 802.11n (reason 34, frames not ACKed) at -50 dBm.
// 2.5.2  Sensors plugged in while the box runs (2026-12-14). Until now
//        the box looked for its sensors at power-up only: a sensor
//        plugged in later did nothing until the USB lead was pulled and
//        put back. Now the missing sensors are looked for once a second
//        (address-only probes, ~0.2 ms each, one address per pass of
//        the loop and only right after a motion sample); one that answers
//        twice in a row is started without waiting (the BME280 and the
//        SCD41 in steps, where the libraries wait 120 and 500 ms) and
//        the header lines are sent again. A sensor pulled out is left
//        out of the packets (no frozen values), announced the same way
//        and looked for again; before, the soil and gas sensors were
//        switched off until the next reset and the light and T/H/P
//        values could freeze or turn to nonsense. A bus held low by a
//        connector going in is clocked free and restarted; every I2C
//        transaction gives up after 20 ms (50 before). The SCD41 is
//        asked again every second when its 5 s result is not ready
//        (before: 5 s later). A motion sensor that lost power for a
//        moment (it comes back asleep, reading all zeros) is started
//        again. BMV080: at power-up only, as before. Data lines and
//        keys unchanged.
#define FW_VERSION "2.5.2"

// ── Provisioning ────────────────────────────────────────────────
#define AP_PREFIX        "MagicBox-"      // AP SSID = prefix + last 4 of device ID
                                          // (CutiaMagica- before 2.2.6)
#define STA_TIMEOUT_MS   20000            // give up STA, fall back to portal
#define PORTAL_RETRY_MS  120000           // portal idle → try the saved network again
#define RESET_BTN_PIN    0                // BOOT button — hold at power-up to clear WiFi

// ── Discovery — must match core/wifi_manager.py ─────────────────
#define DISCOVERY_TOKEN "EDUGEOLAB"
#define BEACON_PORT     8766
#define TCP_RETRY_MS         5000   // first retry interval after a failed connect
#define TCP_RETRY_MAX_MS    60000   // backoff ceiling (5 → 10 → 20 → 40 → 60 s)
#define TCP_CONNECT_TIMEOUT_MS 3000 // handshake budget — polled, never blocks the loop
#define TCP_WRITE_TIMEOUT_MS   1500 // send timeout on an established session (as before)
#define TCP_STALL_MS          10000 // nothing could be sent for this long: drop the session
#define TCP_BATCH_MS            100 // lines waiting for WiFi go out together, ~10 writes/s
#define TCP_IMU_ROOM           1200 // IMU lines are queued only below this (~10 lines)
#define TCP_OUT_MAX            8192 // hard cap of the WiFi queue (~15 s of 1 Hz packets)
#define STA_REJOIN_QUIET_MS   10000 // core silent this long after a drop = it gave up
#define STA_REJOIN_MIN_MS     15000 // hand-made rejoins back off 15 -> 30 -> 60 s
#define STA_REJOIN_MAX_MS     60000
// Join as 802.11b/g only (no 802.11n). Experiment of 2026-11-09: the
// INCDFP access point dropped boxes with reason 34 (frames not ACKed) at
// -50 dBm; 11n aggregation is a known source of that with ESP32. A box
// needs ~5 kB/s, far below 11g.
#define WIFI_NO_11N 1


// ── Sensor enable flags ──────────────────────────────────────────
#define HAS_VEML7700  1
#define HAS_BME280    1
#define HAS_MPU6500   1
#define HAS_SCD41     1   // detected at boot; absent from I2C = ignored
#define HAS_SOIL      1   // Adafruit STEMMA Soil Sensor; absent = ignored
#define HAS_SGP30     1   // SGP30 TVOC/eCO2 (GY-SGP30); absent = ignored
#define HAS_SGP41     1   // SGP41 VOC/NOx index; absent = ignored
#define HAS_BMV080    1   // BMV080 PM1/PM2.5/PM10 (DFRobot SEN0663); absent = ignored

// ── MPU-6500 registers (direct I2C — no library needed) ─────────
#define MPU_ADDR      0x68
#define MPU_WHO_AM_I  0x75
#define MPU_PWR_MGMT  0x6B
#define MPU_CONFIG    0x1A   // 0x04 = gyro DLPF ~20 Hz (DLPF_CFG=4)
#define MPU_GYRO_CFG  0x1B   // 0x08 = ±500°/s
#define MPU_ACCEL_CFG 0x1C   // 0x10 = ±8g
#define MPU_ACCEL_CFG2 0x1D  // 0x04 = accel DLPF ~21 Hz (A_DLPF_CFG=4)
#define MPU_ACCEL_OUT 0x3B   // 14 bytes: accel xyz · temp · gyro xyz

// ── Timing ──────────────────────────────────────────────────────
#define SLOW_MS  1000   // BME280 + VEML7700 at 1 Hz
#define IMU_MS     20   // MPU-6500 at 50 Hz
#define SCD_MS   5000   // SCD41 at 0.2 Hz (5 s hardware measurement cycle)

// ── IMU mounting correction (board mounted upside-down) ─────────
// An upside-down board is a 180° rotation about a horizontal axis, so
// TWO accel axes and the SAME two gyro axes must be negated to keep a
// right-handed frame (never Z alone — that mirrors the frame).
//   Flipped about X: negate AY, AZ, GY, GZ
//   Flipped about Y: negate AX, AZ, GX, GZ  (used)
// Hardware tilt test (2026-06) showed roll mirrored with the X variant,
// so the boards are mounted flipped about Y.
// Every box built so far has the sensor this way (IMU_MOUNT FLIPPED, the
// default). A board with the sensor the right way up is set once to
// IMU_MOUNT NORMAL and its readings then pass unchanged.
static const int8_t IMU_FLIP_SIGN[6] = { -1, 1, -1, -1, 1, -1 };  // AX AY AZ GX GY GZ
#define HW_NAMESPACE  "magicbox_hw"   // separate from WiFi: BOOT reset keeps it
#define HW_KEY_MOUNT  "imu_mount"     // 1 = FLIPPED (default), 0 = NORMAL
static bool imu_flipped = true;

// ── Device ID ───────────────────────────────────────────────────
char DEVICE_ID[12];

// ── Sensor instances ────────────────────────────────────────────
#if HAS_VEML7700
  Adafruit_VEML7700 veml;
  bool veml_ok = false;
#endif

#if HAS_BME280
  // The instance (HotBME280 bme) is declared with the hot-plug code below.
  bool bme_ok = false;
#endif

#if HAS_MPU6500
  bool mpu_ok = false;
#endif

#if HAS_SCD41
  SCD4x scd41;
  bool scd41_ok = false;
  // Last valid measurement, re-sent in every 1 Hz packet between reads.
  static struct { uint16_t co2; float T, H; bool ok; } c_scd = {0, 0, 0, false};
#endif

#if HAS_SOIL
  // Address 0x36 by default; the A0/A1 jumpers move it up to 0x39.
  // (0x36 is also a MAX17048 fuel gauge: the seesaw HW-ID check in
  // begin() tells them apart.)
  static const uint8_t SOIL_ADDRS[] = {0x36, 0x37, 0x38, 0x39};
  Adafruit_seesaw soil;
  bool    soil_ok   = false;
  uint8_t soil_addr = 0;
#endif

#if HAS_SGP30
  // Sensirion: IAQ_measure exactly once a second, or the on-chip baseline
  // algorithm drifts; the first ~15 s read a fixed 400 ppm / 0 ppb.
  // A baseline is valid once the sensor has run 12 h, and for 7 days
  // without power; the box has no clock to tell its age, hence the
  // SGP_BASELINE CLEAR command.
  #define SGP_WARMUP_MS     15000UL
  #define SGP_HUM_MS        60000UL           // humidity compensation refresh
  #define SGP_BASE_FIRST_MS (12UL * 3600000UL)
  #define SGP_BASE_EVERY_MS ( 1UL * 3600000UL)
  #define HW_KEY_SGP_ECO2   "sgp_eco2"        // in HW_NAMESPACE, 0 = none
  #define HW_KEY_SGP_TVOC   "sgp_tvoc"
  Adafruit_SGP30 sgp;
  bool sgp_ok = false;
  static unsigned long t_sgp_start = 0, t_sgp_hum = 0, t_sgp_base = 0;
  static uint8_t sgp_fail = 0;
#endif

#if HAS_SGP41
  // Sensirion SGP41: the gas index algorithm wants one raw sample per
  // second. Each 1 Hz tick reads the result of the command sent on the
  // previous tick (ready after 50 ms) and sends the next one, so nothing
  // waits. The first 10 commands are "conditioning" (NOx pixel, at most
  // 10 s or the sensor ages faster), then "measure raw".
  #define SGP41_ADDR        0x59
  #define SGP41_CMD_COND    0x2612
  #define SGP41_CMD_MEAS    0x2619
  #define SGP41_CMD_TEST    0x280E
  #define SGP41_CMD_SERIAL  0x3682
  #define SGP41_COND_S      10
  VOCGasIndexAlgorithm voc_algo;
  NOxGasIndexAlgorithm nox_algo;
  bool sgp41_ok = false;
  static uint8_t  sgp41_cond    = SGP41_COND_S;   // conditioning ticks left
  static uint8_t  sgp41_pending = 0;              // 0 none, 1 cond, 2 meas
  static uint8_t  sgp41_fail    = 0;
#endif

#if HAS_BMV080
  // Bosch's driver runs inside bmv080_serve_interrupt() on the loop task
  // and needs a large stack (DFRobot examples: 60 KB; the default 8 KB
  // crashes). It must be served often; it delivers a result about once a
  // second. CSB/MISO pick the address: both high (DFRobot default) 0x57.
  // The stack size is set below LineIn: the macro defines a function.
  static const uint8_t BMV_ADDRS[] = {0x57, 0x56, 0x55, 0x54};
  #define BMV_SERVE_MS     200UL
  #define BMV_WARMUP_MS  15000UL   // datasheet: 1.9 s start-up + 10 s settling
  #define BMV_STALE_MS    3000UL   // a value older than this is not sent
  #define BMV_DEAD_MS    30000UL   // no result this long = sensor gone
  DFRobot_BMV080_I2C* bmv = nullptr;
  bool    bmv_ok   = false;
  uint8_t bmv_addr = 0;
  bool    bmv_swapped = false;   // its SDA on GPIO22, SCL on GPIO21
  static unsigned long t_bmv_start = 0, t_bmv_serve = 0, t_bmv_data = 0;
  static struct { float pm1, pm25, pm10; bool obstructed; } c_bmv = {0, 0, 0, false};
#endif

// ── Timers ──────────────────────────────────────────────────────
static unsigned long t_slow = 0;
static unsigned long t_imu  = 0;
static unsigned long t_scd  = 0;

// ── WiFi state machine ──────────────────────────────────────────
enum WifiState {
  W_STA_CONNECTING,   // trying saved credentials (max STA_TIMEOUT_MS)
  W_STA_RUNNING,      // joined — beacon listening / TCP streaming
  W_PORTAL            // AP + captive config page active
};
static WifiState wifi_state = W_PORTAL;
// Declared up here: the Arduino builder puts its prototypes before the
// first function, and failKind() returns this type.
enum FailKind { F_NONE, F_NOT_FOUND, F_PASSWORD, F_OTHER };
// One command line being collected per source (USB serial, TCP); declared
// here for the same reason.
struct LineIn { String buf; unsigned long t_last; };
#if HAS_BMV080
  // Defines getArduinoLoopTaskStackSize(), so it must come after the
  // types above or the builder's prototypes land before them.
  SET_LOOP_TASK_STACK_SIZE(60 * 1024);
#endif

// ── Sensors plugged in or pulled out while the box runs (2.5.2) ──
#define I2C_SDA              21
#define I2C_SCL              22
#define I2C_TIMEOUT_MS       20     // one transaction waits this long at most:
                                    // one motion-sample period (core default 50)
#define I2C_TIMEOUT_BMV_MS   50     // the BMV080 driver reads long blocks
#define HOTPLUG_MS         1000UL   // the missing sensors are asked this often
#define HOTPLUG_ANSWERS       2     // answers in a row before a sensor is started
#define HOTPLUG_RETRY_MS  10000UL   // answered but did not start: ask again after
#define GONE_READS            2     // failed 1 Hz readings in a row = pulled out
#define IMU_GONE_READS       25     // failed 50 Hz readings in a row (0.5 s)
#define SCD_RETRY_MS       1000UL   // SCD41 result not ready: ask again after
#define SCD_STALE_MS       8000UL   // a CO2 value older than this is not sent
#define SCD_GONE_MS       12000UL   // no SCD41 result this long (2 cycles) = gone
#define BUS_STUCK_MS          3UL   // SDA or SCL low this long between transactions
#define BUS_RETRY_MS        100UL   // a stuck bus is clocked free this often
#define BUS_DEAD_MS        2000UL   // stuck this long: every sensor is left out

enum { HP_VEML, HP_BME, HP_MPU, HP_SCD, HP_SOIL, HP_SGP30, HP_SGP41, HP_COUNT };
static const char* const HP_NAME[HP_COUNT] = {
  "VEML7700", "BME280", "MPU6500", "SCD41", "SOIL", "SGP30", "SGP41" };
// The addresses asked, one per pass of the loop (the same ones the
// power-up search uses).
struct HpAddr { uint8_t id, addr; };
static const HpAddr HP_ADDRS[] = {
  { HP_VEML, 0x10 }, { HP_BME, 0x76 }, { HP_BME, 0x77 }, { HP_MPU, 0x68 },
  { HP_SCD, 0x62 },  { HP_SOIL, 0x36 }, { HP_SOIL, 0x37 }, { HP_SOIL, 0x38 },
  { HP_SOIL, 0x39 }, { HP_SGP30, 0x58 }, { HP_SGP41, 0x59 },
};
#define HP_ADDR_COUNT (sizeof(HP_ADDRS) / sizeof(HP_ADDRS[0]))
static uint8_t       hp_seen[HP_ADDR_COUNT];   // answers in a row, per address
// addr: who answered; phase: start-up step (0 = none); t: when the step
// began, or when a start failed (failed = true).
struct HpSlot { uint8_t addr, phase; bool failed; unsigned long t; };
static HpSlot        hp[HP_COUNT];
static int8_t        hp_init = -1;          // sensor being started, -1 = none
static uint8_t       hp_idx  = HP_ADDR_COUNT;   // next address in this round
static unsigned long t_hp    = 0;           // start of the last round
static uint8_t       imu_restarts = 0;      // in-place restarts without a good read
static bool          sensors_dirty = false; // list changed: send the headers again
static unsigned long hp_probe_max_us = 0, hp_step_max_us = 0;   // HOTPLUG command
// I2C bus watch: both lines must be high between two transactions.
static bool          bus_watch = true, bus_low = false, bus_stuck = false,
                     bus_dead = false;
static unsigned long t_bus_low = 0, t_bus_try = 0, bus_stuck_count = 0;
static uint8_t       veml_fail = 0, bme_fail = 0, imu_fail = 0, soil_fail = 0;
static bool          veml_plain = false;    // VEML7700 started by hot-plug:
                                            // its registers are written directly
static unsigned long t_bme_start = 0;       // BME280 started: first sample 150 ms on
static unsigned long t_scd_data  = 0;       // last SCD41 result
static unsigned long scd_wait    = 5000;    // SCD_MS, or SCD_RETRY_MS when not ready

#if HAS_BME280
// The library's begin() waits 120 ms (reset, calibration, first sample).
// A sensor plugged in while the box runs is started in two short steps
// instead, so the 50 Hz motion stream goes on.
class HotBME280 : public Adafruit_BME280 {
 public:
  // Step 1 (~1.5 ms): the chip ID, then a soft reset.
  bool attach(uint8_t addr) {
    if (i2c_dev) delete i2c_dev;
    i2c_dev = new Adafruit_I2CDevice(addr, &Wire);
    if (!i2c_dev->begin()) return false;
    _sensorID = read8(BME280_REGISTER_CHIPID);
    if (_sensorID != 0x60) return false;
    write8(BME280_REGISTER_SOFTRESET, 0xB6);
    return true;
  }
  // Step 2 (10 ms later, ~12 ms): calibration, then the box's sampling.
  // 0 = the chip is still copying its calibration, 1 = measuring.
  int8_t finish() {
    if (isReadingCalibration()) return 0;
    readCoefficients();
    boxSampling();
    return 1;
  }
  void boxSampling() {
    setSampling(MODE_NORMAL, SAMPLING_X1, SAMPLING_X1, SAMPLING_X1,
                FILTER_X2, STANDBY_MS_1000);
  }
  // One register read (~0.5 ms): the sensor answers AND is still in
  // normal mode (after a power dip it answers, but asleep).
  bool alive() {
    uint8_t reg = BME280_REGISTER_CONTROL, v = 0;
    if (!i2c_dev || !i2c_dev->write_then_read(&reg, 1, &v, 1)) return false;
    return (v & 0x03) == 0x03;
  }
};
HotBME280 bme;
#endif

Preferences prefs;
WiFiUDP     udp;
WiFiClient  tcp;
WebServer   web(80);
DNSServer   dns;

static String        sta_ssid, sta_pass;
static String        scan_options;                // <option> list for the form
static unsigned long t_sta_start     = 0;
static unsigned long t_portal_retry  = 0;             // last retry from the portal
static bool          portal_retrying = false;         // STA attempt with the AP still up
static bool          portal_up       = false;         // AP + web server running
static volatile uint8_t sta_reason   = 0;             // last STA disconnect reason
static volatile uint8_t sta_reason_seen = 0;          // same, for the running-state log
static uint8_t       fail_reason     = 0;             // reason behind the last failed join
static bool          udp_started     = false;
static bool          tcp_announced   = false;     // headers sent on this TCP session
static unsigned long t_last_tcp_try  = 0;
static unsigned long tcp_retry_ms    = TCP_RETRY_MS;  // grows after failures
static int           tcp_pending_fd  = -1;            // handshake in progress
static String        tcp_out;                         // whole lines waiting for the socket
static unsigned long t_tcp_flush     = 0;             // last write attempt
static unsigned long t_tcp_sent      = 0;             // last time bytes left the box
static unsigned long tcp_dropped     = 0;             // lines skipped, network backed up
static unsigned long st_sent = 0, st_skip = 0, st_skip_env = 0, t_st = 0;   // DIAG
static unsigned long st_writes = 0, st_eagain = 0;                          // DIAG
static unsigned int  st_qmax = 0;                                           // DIAG
static unsigned long t_sta_lost      = 0;             // when the network went (0 = up)
static unsigned long t_sta_rejoin    = 0;             // last hand-made rejoin
static unsigned long sta_rejoin_ms   = STA_REJOIN_MIN_MS;
static volatile unsigned long t_sta_event = 0;        // last disconnect event (core retry)
static unsigned long t_tcp_pending   = 0;
static IPAddress     server_ip;
static uint16_t      server_port     = 0;
static String        SENSOR_LIST;                 // built in setup()

// ── Output: every protocol line goes to Serial and (if up) TCP ──
// TCP never blocks the loop. Lines are appended whole to one queue
// (tcp_out) and the queue is written with a single non-blocking send
// every TCP_BATCH_MS, so the 50 Hz IMU stream leaves as ~10 segments a
// second instead of 51. lwIP keeps at most TCP_SND_QUEUELEN = 16
// segments unacknowledged (core 3.3.12: TCP_SND_BUF 5744, MSS 1436):
// one segment per line filled that in ~0.3 s of slow ACKs. Bytes leave
// in queue order, so a line the socket half-took is finished before the
// next one and the stream stays line-for-line identical. When the
// network backs up only IMU lines are left out (they stop being queued
// past TCP_IMU_ROOM bytes); the 1 Hz packet, the headers and command
// replies are always queued and arrive late rather than not at all.
static void tcpDrop() {          // session gone: forget what was waiting
  tcp_out = "";
}

static void tcpFlush(unsigned long now) {
  t_tcp_flush = now;
  if (!tcp_out.length()) { t_tcp_sent = now; return; }   // nothing waiting = not stalled
  int fd = tcp.fd();
  if (fd < 0) return;
  st_writes++;                                                       // DIAG
  int r = lwip_send(fd, tcp_out.c_str(), tcp_out.length(), MSG_DONTWAIT);
  if (r > 0) {
    tcp_out.remove(0, r);
    t_tcp_sent = now;
  } else if (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
    Serial.printf("[WiFi] TCP send error %d: closing\n", errno);
    tcp.stop();
    tcpDrop();
  } else {
    st_eagain++;                                                     // DIAG
  }
}

static void tcpService(unsigned long now) {      // called from loop()
  if (now - t_st >= 10000) {                                         // DIAG
    t_st = now;
    if (tcp_announced)
      Serial.printf("[DIAG] 10 s: sent %lu, skipped %lu (env %lu), writes %lu "
                    "(full %lu), queue max %u B, rssi %d\n",
                    st_sent, st_skip, st_skip_env, st_writes, st_eagain,
                    st_qmax, WiFi.RSSI());
    st_sent = st_skip = st_skip_env = st_writes = st_eagain = 0;
    st_qmax = 0;
  }
  if (!tcp_announced) return;
  if (now - t_tcp_flush >= TCP_BATCH_MS) tcpFlush(now);
  if (tcp.connected() && now - t_tcp_sent > TCP_STALL_MS) {
    Serial.printf("[WiFi] Nothing sent for %u s (%lu lines skipped): reopening\n",
                  TCP_STALL_MS / 1000, tcp_dropped);
    tcp.stop();
    tcpDrop();
  }
}

// imu = true: a 50 Hz IMU line, the only kind that may be left out.
static void sendLine(const String& s, bool imu = false) {
  Serial.println(s);
  if (!tcp_announced || !tcp.connected()) return;
  size_t q = tcp_out.length();
  if ((imu && q >= TCP_IMU_ROOM) || q + s.length() + 1 > TCP_OUT_MAX) {
    tcp_dropped++; st_skip++; if (!imu) st_skip_env++;              // DIAG
    return;
  }
  tcp_out += s;
  tcp_out += '\n';
  st_sent++;                                                         // DIAG
  if (tcp_out.length() > st_qmax) st_qmax = tcp_out.length();       // DIAG
}

// Collects printed text into a String (the headers, for the TCP queue).
struct StringPrint : public Print {
  String& out;
  explicit StringPrint(String& o) : out(o) {}
  size_t write(uint8_t c) override { out += (char)c; return 1; }
};

static void sendHeadersTo(Print& out) {
  out.print("DEVICE: ");  out.println(DEVICE_ID);
  out.println("TYPE: MULTI");
  out.print("SENSORS: "); out.println(SENSOR_LIST.length() ? SENSOR_LIST : "NONE");
  out.println("FW: " FW_VERSION);
  out.print("IMU_MOUNT: "); out.println(imu_flipped ? "FLIPPED" : "NORMAL");
}

// ── MPU-6500: write one register ────────────────────────────────
static void mpuWrite(uint8_t reg, uint8_t val) {
  Wire.beginTransmission(MPU_ADDR);
  Wire.write(reg);
  Wire.write(val);
  Wire.endTransmission();
}

// ── MPU-6500: probe and configure ───────────────────────────────
// In two parts with 10 ms between them, so that a sensor plugged in
// while the box runs can be started without a delay() (2.5.2).
static bool mpuWake() {
  Wire.beginTransmission(MPU_ADDR);
  Wire.write(MPU_WHO_AM_I);
  Wire.endTransmission(false);
  Wire.requestFrom((uint8_t)MPU_ADDR, (uint8_t)1, true);
  uint8_t who = Wire.available() ? Wire.read() : 0;
  Serial.printf("[MPU6500] WHO_AM_I=0x%02X\n", who);
  // 0x68 = MPU-6050/6500, 0x70 = MPU-6500 variant, 0x19 = some clones
  if (who != 0x68 && who != 0x70 && who != 0x19) return false;
  mpuWrite(MPU_PWR_MGMT, 0x01);   // wake; use PLL with X-gyro
  return true;
}

static void mpuConfigure() {
  mpuWrite(MPU_GYRO_CFG,  0x08);  // ±500°/s  → 65.5 LSB/°/s (FCHOICE_B=00: DLPF on)
  mpuWrite(MPU_ACCEL_CFG, 0x10);  // ±8g      → 4096 LSB/g
  // Anti-alias: we sample at 50 Hz (Nyquist 25 Hz), but out of reset the
  // gyro bandwidth is 250 Hz and the accel 460 Hz, so fan/motor vibration
  // folds down into fake slow wobble. ~20 Hz low-pass on both.
  // Re-applied on every (re)init, so a recovered IMU keeps the filter.
  mpuWrite(MPU_CONFIG,     0x04); // gyro  DLPF_CFG=4   → 20 Hz BW, ~10 ms delay
  mpuWrite(MPU_ACCEL_CFG2, 0x04); // accel A_DLPF_CFG=4 → 21 Hz BW, ~12 ms delay
}

static bool mpuInit() {           // power-up: the same, with the wait in between
  if (!mpuWake()) return false;
  delay(10);
  mpuConfigure();
  return true;
}

// ── VEML7700: non-blocking auto-range ───────────────────────────
// The library's readLux(VEML_LUX_AUTO) walks the same kind of ladder but
// calls delay() for every step (2 × integration time per read, plus the
// old integration time on every change) — 200 ms in daylight, several
// seconds in the dark — which would starve the 50 Hz IMU stream. This
// state machine does the same job from loop(): it only ever issues short
// register reads/writes and waits by comparing millis().
//
// Ladder, least → most sensitive. Resolution in lux/count is
// 0.0036 · (800 ms / IT) · (2 / gain)  (Vishay app note 84323).
struct VemlRung { uint8_t gain; uint8_t it; uint16_t it_ms; float res; };
static const VemlRung VEML_LADDER[] = {
  { VEML7700_GAIN_1_8, VEML7700_IT_25MS,   25, 1.8432f },  // direct sun
  { VEML7700_GAIN_1_8, VEML7700_IT_50MS,   50, 0.9216f },
  { VEML7700_GAIN_1_8, VEML7700_IT_100MS, 100, 0.4608f },
  { VEML7700_GAIN_1_4, VEML7700_IT_100MS, 100, 0.2304f },
  { VEML7700_GAIN_1,   VEML7700_IT_100MS, 100, 0.0576f },  // = fixed setting ≤ 2.2.4
  { VEML7700_GAIN_2,   VEML7700_IT_100MS, 100, 0.0288f },
  { VEML7700_GAIN_2,   VEML7700_IT_200MS, 200, 0.0144f },
  { VEML7700_GAIN_2,   VEML7700_IT_400MS, 400, 0.0072f },
  { VEML7700_GAIN_2,   VEML7700_IT_800MS, 800, 0.0036f },  // near darkness
};
#define VEML_RUNGS    (sizeof(VEML_LADDER) / sizeof(VEML_LADDER[0]))
#define VEML_START    4          // gain 1 / 100 ms — typical classroom
#define VEML_REF_RES  0.0576f    // WHITE/RAW are reported on this (old) scale
#define VEML_HIGH     50000      // counts: above → one rung less sensitive
#define VEML_SAT      65000      // counts: saturated → two rungs at once
#define VEML_LOW      1000       // counts: below → more sensitive
#define VEML_AIM      20000      // counts to aim for when stepping up
#define VEML_LUX_MAX  150000.0f  // above the brightest sunlight; clamps nonsense

#if HAS_VEML7700
static uint8_t       veml_rung    = VEML_START;
static unsigned long veml_t_ready = 0;   // first millis() with a valid result
// Last valid reading, re-sent in every 1 Hz packet (as for the SCD41).
static struct { float lux; long white, raw; bool ok; } c_veml = {0, 0, 0, false};

// Plain register access (16 bit, low byte first). Reads go this way
// since 2.5.2: the library's readALS() cannot say "no answer", and a
// sensor pulled out then read as 65535 counts = full sunlight.
#define VEML_ADDR      0x10
#define VEML_REG_CONF  0x00   // bit 0 = shut down, 6-9 = integration, 11-12 = gain
#define VEML_REG_PSM   0x03   // power saving
#define VEML_REG_ALS   0x04
#define VEML_REG_WHITE 0x05
static bool vemlRead16(uint8_t reg, uint16_t* v) {
  Wire.beginTransmission(VEML_ADDR);
  Wire.write(reg);
  Wire.endTransmission(false);
  if (Wire.requestFrom((uint8_t)VEML_ADDR, (uint8_t)2, (uint8_t)true) != 2) return false;
  uint8_t lo = Wire.read(), hi = Wire.read();
  *v = (uint16_t)(hi << 8 | lo);
  return true;
}
static bool vemlWrite16(uint8_t reg, uint16_t v) {
  Wire.beginTransmission(VEML_ADDR);
  Wire.write(reg);
  Wire.write((uint8_t)v);
  Wire.write((uint8_t)(v >> 8));
  return Wire.endTransmission() == 0;
}
static uint16_t vemlConf(uint8_t rung) {      // switched on, no interrupt
  return (uint16_t)((VEML_LADDER[rung].gain & 0x03) << 11 |
                    (VEML_LADDER[rung].it   & 0x0F) << 6);
}
// The sensor answers AND is switched on (after a power dip it answers,
// but shut down).
static bool vemlAlive() {
  uint16_t conf;
  return vemlRead16(VEML_REG_CONF, &conf) && !(conf & 0x0001);
}

static void vemlSetRung(uint8_t rung, unsigned long now) {
  uint16_t old_ms = VEML_LADDER[veml_rung].it_ms;
  veml_rung = rung;
  if (veml_plain) {               // started by hot-plug: no library objects
    vemlWrite16(VEML_REG_CONF, vemlConf(rung));
  } else {
    veml.setGain(VEML_LADDER[rung].gain);
    veml.setIntegrationTime(VEML_LADDER[rung].it, false);   // false: no delay()
  }
  // Let the cycle started with the old setting finish, then allow two
  // new integration times (the library's own "wait 2 × IT" margin).
  veml_t_ready = now + old_ms + 2UL * VEML_LADDER[rung].it_ms;
}

// Vishay non-linearity correction (the one readLux(VEML_LUX_AUTO) and
// VEML_LUX_CORRECTED apply). Applied at every rung so the value is a
// continuous function of the light, with no jump when the rung changes;
// below ~100 lx it changes the reading by < 1 %.
// The quartic is only trusted up to 10 000 lx: beyond that it explodes
// (poly(25 000) = 164 000, poly(100 000) = 6e7). Above the knee we carry on
// along its tangent at 10 000 lx — same value and slope, so the curve stays
// smooth and monotonic. Absolute lux above ~10 klx still needs one check
// against a reference lux meter (bench test pending).
#define VEML_POLY_KNEE   10000.0f
static float vemlPoly(float lux) {
  return (((6.0135e-13f * lux - 9.3924e-9f) * lux + 8.1488e-5f) * lux + 1.0023f) * lux;
}
static float vemlCorrect(float lux) {
  if (lux <= VEML_POLY_KNEE) return vemlPoly(lux);
  const float k = VEML_POLY_KNEE;   // derivative of the quartic at the knee
  const float slope = ((4 * 6.0135e-13f * k - 3 * 9.3924e-9f) * k + 2 * 8.1488e-5f) * k + 1.0023f;
  return vemlPoly(k) + slope * (lux - k);
}

// Call from loop(): cheap unless a fresh result is due.
static void vemlService(unsigned long now) {
  if (!veml_ok || (long)(now - veml_t_ready) < 0) return;
  const VemlRung& r = VEML_LADDER[veml_rung];
  uint16_t als = 0, white = 0;
  if (!vemlRead16(VEML_REG_ALS, &als) || !vemlRead16(VEML_REG_WHITE, &white)) {
    // No answer: nothing is kept; the 1 Hz check decides if it is gone.
    veml_t_ready = now + r.it_ms;
    return;
  }

  if (als > VEML_HIGH && veml_rung > 0) {                 // too bright
    uint8_t down = (als >= VEML_SAT && veml_rung >= 2) ? 2 : 1;
    vemlSetRung(veml_rung - down, now);
    return;
  }
  if (als < VEML_LOW && veml_rung < VEML_RUNGS - 1) {     // too dim
    // Unsaturated, so the linear estimate is good: jump straight to the
    // most sensitive rung that still lands at or below VEML_AIM counts.
    float lin = als * r.res;
    uint8_t up = veml_rung + 1;
    while (up + 1 < VEML_RUNGS && lin / VEML_LADDER[up + 1].res <= VEML_AIM) up++;
    vemlSetRung(up, now);
    return;
  }

  // In range (or at an end of the ladder): a valid reading.
  float lux = vemlCorrect(als * r.res);
  c_veml.lux   = lux > VEML_LUX_MAX ? VEML_LUX_MAX : lux;
  c_veml.white = lroundf(white * r.res / VEML_REF_RES);
  c_veml.raw   = lroundf(als   * r.res / VEML_REF_RES);
  c_veml.ok    = true;
  veml_t_ready = now + r.it_ms;             // a new result every integration
}
#endif

// ── I2C bus stuck recovery (9-clock method) ─────────────────────
// Wire.end() alone doesn't release a bus where a device (SCD41 mid-
// measurement, brownout) is clock-stretching indefinitely. Clock SCL
// manually until SDA goes high, then generate a STOP condition.
static void i2cBusUnstickPins(uint8_t sda, uint8_t scl) {
  pinMode(sda, INPUT_PULLUP);   // SDA: listen with pull-up
  pinMode(scl, OUTPUT);          // SCL: we drive it
  for (int i = 0; i < 9; i++) {
    digitalWrite(scl, HIGH); delayMicroseconds(5);
    digitalWrite(scl, LOW);  delayMicroseconds(5);
    if (digitalRead(sda)) break;   // SDA released — bus is free
  }
  // STOP condition: SDA low→high while SCL is high
  pinMode(sda, OUTPUT);
  digitalWrite(sda, LOW);  delayMicroseconds(5);
  digitalWrite(scl, HIGH); delayMicroseconds(5);
  digitalWrite(sda, HIGH); delayMicroseconds(5);
}
static void i2cBusUnstick() { i2cBusUnstickPins(21, 22); }

#if HAS_BMV080
// ── BMV080 wired with SDA and SCL crossed ───────────────────────
// The bus is turned round for the BMV080 (SDA on GPIO22) and back. The
// other sensors see that traffic on crossed lines; the STOP sent on the
// way back clears anything they may have taken for a start.
static void bmvBus(bool crossed) {
  Wire.end();
  if (crossed) { i2cBusUnstickPins(22, 21); Wire.begin(22, 21); }
  else         { i2cBusUnstickPins(21, 22); Wire.begin(21, 22); }
  Wire.setClock(100000);
}

static uint8_t bmvProbe() {
  for (uint8_t a : BMV_ADDRS) {
    Wire.beginTransmission(a);
    if (Wire.endTransmission() == 0) return a;
  }
  return 0;
}
#endif

// ── I2C: start the bus the way the box uses it ──────────────────
// 100 kHz, NOT 400: the SCD41 supports max 100 kHz I2C (Sensirion
// datasheet) — at 400 kHz it corrupts the shared bus and the MPU
// "disappears". 100 kHz still leaves plenty for 50 Hz IMU reads
// (14 bytes ≈ 2 ms per read). A transaction that cannot finish (bus
// held low) gives up after I2C_TIMEOUT_MS.
static void i2cStart() {
  Wire.begin(I2C_SDA, I2C_SCL);
  Wire.setClock(100000);
  Wire.setTimeOut(I2C_TIMEOUT_MS);
}

// Address-only write: does anything answer there? ~0.2 ms either way.
static bool i2cPing(uint8_t addr) {
  Wire.beginTransmission(addr);
  return Wire.endTransmission() == 0;
}

// Free the bus and start it again (~1 ms, no waiting): Wire off, 9
// clocks + STOP by hand, Wire on. The same sequence the crossed BMV080
// has used on every driver call since 2.4.3.
static void i2cBusReset() {
  Wire.end();
  i2cBusUnstick();
  i2cStart();
}

// ── MPU-6500: bus + sensor recovery (power-up retries) ──────────
// Unstick the bus first (9-clock), then hard-reset Wire and re-init.
static bool mpuRecover() {
  i2cBusUnstick();
  Wire.end();
  delay(5);
  i2cStart();
  return mpuInit();
}

// ── MPU-6500: read one sample ───────────────────────────────────
// out[0..2] = ax, ay, az  (g)
// out[3..5] = gx, gy, gz  (°/s)
static bool mpuRead(float out[6]) {
  Wire.beginTransmission(MPU_ADDR);
  Wire.write(MPU_ACCEL_OUT);
  Wire.endTransmission(false);
  Wire.requestFrom((uint8_t)MPU_ADDR, (uint8_t)14, true);
  if (Wire.available() < 14) return false;
  uint8_t b[14], any = 0;
  for (int i = 0; i < 14; i++) { b[i] = Wire.read(); any |= b[i]; }
  // All 14 bytes zero: the chip is asleep (it lost power for a moment, as
  // when another sensor is plugged in). Gravity alone rules this out for
  // a running sensor. Counted as a failed read, so it is started again.
  if (!any) return false;
  out[0] = (float)((int16_t)(b[0]  << 8 | b[1]))  / 4096.0f;
  out[1] = (float)((int16_t)(b[2]  << 8 | b[3]))  / 4096.0f;
  out[2] = (float)((int16_t)(b[4]  << 8 | b[5]))  / 4096.0f;
  // b[6], b[7] = raw temperature (not used)
  out[3] = (float)((int16_t)(b[8]  << 8 | b[9]))  / 65.5f;
  out[4] = (float)((int16_t)(b[10] << 8 | b[11])) / 65.5f;
  out[5] = (float)((int16_t)(b[12] << 8 | b[13])) / 65.5f;
  if (imu_flipped)
    for (int i = 0; i < 6; i++) out[i] *= IMU_FLIP_SIGN[i];
  return true;
}

#if HAS_SGP41
// ── SGP41: plain Wire, Sensirion framing (word + CRC-8) ─────────
static uint8_t sgp41Crc(uint16_t w) {
  uint8_t crc = 0xFF;                       // poly 0x31, init 0xFF
  uint8_t b[2] = { (uint8_t)(w >> 8), (uint8_t)w };
  for (uint8_t i = 0; i < 2; i++) {
    crc ^= b[i];
    for (uint8_t k = 0; k < 8; k++)
      crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x31) : (uint8_t)(crc << 1);
  }
  return crc;
}

// Command with optional argument words (each sent with its CRC).
static bool sgp41Send(uint16_t cmd, const uint16_t* args, uint8_t n) {
  Wire.beginTransmission(SGP41_ADDR);
  Wire.write((uint8_t)(cmd >> 8)); Wire.write((uint8_t)cmd);
  for (uint8_t i = 0; i < n; i++) {
    Wire.write((uint8_t)(args[i] >> 8)); Wire.write((uint8_t)args[i]);
    Wire.write(sgp41Crc(args[i]));
  }
  return Wire.endTransmission() == 0;
}

// Read n words; false on a short read or a CRC mismatch.
static bool sgp41Read(uint16_t* out, uint8_t n) {
  uint8_t len = n * 3;
  if (Wire.requestFrom((uint8_t)SGP41_ADDR, len, (uint8_t)true) != len) return false;
  for (uint8_t i = 0; i < n; i++) {
    uint8_t hi = Wire.read(), lo = Wire.read(), c = Wire.read();
    out[i] = (uint16_t)(hi << 8 | lo);
    if (sgp41Crc(out[i]) != c) return false;
  }
  return true;
}

// T/RH in the sensor's ticks; 50 %RH / 25 °C (no compensation) when
// neither the BME280 nor the SCD41 gives a reading.
static void sgp41Comp(float t, float h, uint16_t comp[2]) {
  if (isnan(t) || isnan(h)) { comp[0] = 0x8000; comp[1] = 0x6666; return; }
  h = constrain(h, 0.0f, 100.0f);
  t = constrain(t, -45.0f, 130.0f);
  comp[0] = (uint16_t)lroundf(h * 65535.0f / 100.0f);
  comp[1] = (uint16_t)lroundf((t + 45.0f) * 65535.0f / 175.0f);
}
#endif

// ── Hot-plug: sensors found and lost while the box runs (2.5.2) ──
static void listAdd(String& list, const char* keys) {
  if (list.length()) list += ",";
  list += keys;
}

// The SENSORS: list, in the order used since 2.0.
static void buildSensorList() {
  String s;
  #if HAS_VEML7700
  if (veml_ok)  listAdd(s, "LUX,WHITE,RAW");
  #endif
  #if HAS_BME280
  if (bme_ok)   listAdd(s, "T,H,P,ALT");
  #endif
  #if HAS_MPU6500
  if (mpu_ok)   listAdd(s, "AX,AY,AZ,GX,GY,GZ");
  #endif
  #if HAS_SCD41
  if (scd41_ok) listAdd(s, "CO2,TEMP_SCD,HUM_SCD");
  #endif
  #if HAS_SOIL
  if (soil_ok)  listAdd(s, "SOIL,SOIL_T");
  #endif
  #if HAS_SGP30
  if (sgp_ok)   listAdd(s, "TVOC,ECO2");
  #endif
  #if HAS_SGP41
  if (sgp41_ok) listAdd(s, "VOC_IDX,NOX_IDX");
  #endif
  #if HAS_BMV080
  if (bmv_ok)   listAdd(s, "PM1,PM25,PM10");
  #endif
  SENSOR_LIST = s;
}

// true = running (or not compiled in: then it is never looked for).
static bool hpPresent(uint8_t id) {
  switch (id) {
    #if HAS_VEML7700
    case HP_VEML:  return veml_ok;
    #endif
    #if HAS_BME280
    case HP_BME:   return bme_ok;
    #endif
    #if HAS_MPU6500
    case HP_MPU:   return mpu_ok;
    #endif
    #if HAS_SCD41
    case HP_SCD:   return scd41_ok;
    #endif
    #if HAS_SOIL
    case HP_SOIL:  return soil_ok;
    #endif
    #if HAS_SGP30
    case HP_SGP30: return sgp_ok;
    #endif
    #if HAS_SGP41
    case HP_SGP41: return sgp41_ok;
    #endif
  }
  return true;
}

// A sensor stopped answering: nothing of it is sent any more (no frozen
// values), the headers go out again, and it is looked for like any
// missing sensor.
static void sensorGone(uint8_t id) {
  switch (id) {
    #if HAS_VEML7700
    case HP_VEML:  veml_ok = false; c_veml.ok = false; veml_fail = 0; break;
    #endif
    #if HAS_BME280
    case HP_BME:   bme_ok = false; bme_fail = 0; break;
    #endif
    #if HAS_MPU6500
    case HP_MPU:   mpu_ok = false; imu_fail = 0; break;
    #endif
    #if HAS_SCD41
    case HP_SCD:   scd41_ok = false; c_scd.ok = false; break;
    #endif
    #if HAS_SOIL
    case HP_SOIL:  soil_ok = false; soil_fail = 0; break;
    #endif
    #if HAS_SGP30
    case HP_SGP30: sgp_ok = false; sgp_fail = 0; break;
    #endif
    #if HAS_SGP41
    case HP_SGP41: sgp41_ok = false; sgp41_pending = 0; sgp41_fail = 0; break;
    #endif
    default: return;
  }
  hp[id] = HpSlot();
  sensors_dirty = true;
  Serial.printf("[HOTPLUG] %s stopped answering: left out until it answers again\n",
                HP_NAME[id]);
}

// One start-up step of a sensor that answered twice. Never waits: a step
// that needs time comes back later (0). 1 = running, -1 = did not start.
// The longest step is the SGP30's first (~21 ms, the library's two 10 ms
// waits); steps run right after a motion sample, so none is lost.
static int8_t hpStep(uint8_t id, unsigned long now) {
  HpSlot& h = hp[id];
  switch (id) {

    #if HAS_VEML7700
    case HP_VEML:                       // two register writes, ~0.6 ms
      if (!vemlWrite16(VEML_REG_PSM, 0x0000)) return -1;
      veml_plain = true;
      veml_rung  = VEML_START;
      if (!vemlWrite16(VEML_REG_CONF, vemlConf(VEML_START))) return -1;
      veml_t_ready = now + 2UL * VEML_LADDER[VEML_START].it_ms + 5;
      c_veml.ok = false;
      veml_fail = 0;
      veml_ok   = true;
      return 1;
    #endif

    #if HAS_BME280
    case HP_BME:
      if (h.phase == 1) {               // chip ID + soft reset, ~1.5 ms
        if (!bme.attach(h.addr)) return -1;
        h.phase = 2; h.t = now;
        return 0;
      }
      if (now - h.t < 10) return 0;     // the chip wakes up
      {
        int8_t r = bme.finish();        // calibration + sampling, ~12 ms
        if (r == 0) return (now - h.t > 200) ? -1 : 0;
      }
      t_bme_start = now;                // first sample 150 ms from now
      bme_fail = 0;
      bme_ok   = true;
      return 1;
    #endif

    #if HAS_MPU6500
    case HP_MPU:
      if (h.phase == 1) {               // WHO_AM_I + wake, ~1 ms
        if (!mpuWake()) return -1;
        h.phase = 2; h.t = now;
        return 0;
      }
      if (now - h.t < 10) return 0;
      mpuConfigure();                   // four register writes, ~1.5 ms
      imu_fail = 0;
      imu_restarts = 0;
      t_imu    = now;
      mpu_ok   = true;                  // mpuRead() applies IMU_MOUNT as always
      return 1;
    #endif

    #if HAS_SCD41
    case HP_SCD:
      // The library's begin() waits 500 ms after "stop measuring". Here
      // the stop is sent first (the sensor may still be measuring if it
      // never lost power) and the rest follows 500 ms later, ~10 ms.
      if (h.phase == 1) {
        // Must be acknowledged: it also clears the library's own "is
        // measuring" flag, without which begin() refuses to start.
        if (!scd41.stopPeriodicMeasurement(0)) return (now - h.t > 200) ? -1 : 0;
        h.phase = 2; h.t = now;
        return 0;
      }
      if (now - h.t < 500) return 0;
      if (!scd41.begin(Wire, true, true, true, true)) return -1;
      c_scd.ok   = false;
      t_scd      = now;
      t_scd_data = now;
      scd_wait   = SCD_MS;
      scd41_ok   = true;
      return 1;
    #endif

    #if HAS_SOIL
    case HP_SOIL:                       // no reset: it has just powered up; ~12 ms
      // (A chip that answers there but is not a seesaw costs ~100 ms, the
      // library's ten tries, then is asked again only after 10 s.)
      if (!soil.begin(h.addr, -1, false)) return -1;
      soil_addr = h.addr;
      soil_fail = 0;
      soil_ok   = true;
      return 1;
    #endif

    #if HAS_SGP30
    case HP_SGP30:
      if (h.phase == 1) {               // serial number + feature set, ~21 ms
        if (!sgp.begin(&Wire, false)) return -1;
        h.phase = 2;
        return 0;
      }
      if (h.phase == 2) {               // IAQ_init, ~10 ms
        if (!sgp.IAQinit()) return -1;
        h.phase = 3;
        return 0;
      }
      {                                 // baseline kept in the box, ~12 ms
        Preferences hw;
        hw.begin(HW_NAMESPACE, true);
        uint16_t be = hw.getUShort(HW_KEY_SGP_ECO2, 0);
        uint16_t bt = hw.getUShort(HW_KEY_SGP_TVOC, 0);
        hw.end();
        if (be && bt) sgp.setIAQBaseline(be, bt);
      }
      t_sgp_start = now;
      t_sgp_hum   = 0;
      sgp_fail    = 0;
      sgp_ok      = true;
      return 1;
    #endif

    #if HAS_SGP41
    case HP_SGP41: {
      uint16_t w[3];
      if (h.phase == 1) {               // ask for the serial number
        if (!sgp41Send(SGP41_CMD_SERIAL, nullptr, 0)) return -1;
        h.phase = 2; h.t = now;
        return 0;
      }
      if (h.phase == 2) {               // read it, start the self-test
        if (now - h.t < 2) return 0;
        if (!sgp41Read(w, 3)) return -1;
        if (!sgp41Send(SGP41_CMD_TEST, nullptr, 0)) return -1;
        h.phase = 3; h.t = now;
        return 0;
      }
      if (now - h.t < 330) return 0;    // the self-test takes 320 ms
      if (!sgp41Read(w, 1) || (w[0] & 0x0F) != 0) return -1;
      voc_algo.reset();                 // a sensor just powered: start over
      nox_algo.reset();
      sgp41_cond    = SGP41_COND_S;
      sgp41_pending = 0;
      sgp41_fail    = 0;
      sgp41_ok      = true;
      return 1;
    }
    #endif
  }
  return -1;
}

// Called from loop() when nothing else used the bus in this pass.
static void hotplugService(unsigned long now) {
  if (bus_stuck || bus_low) return;
  #if HAS_MPU6500
  // Only right after a motion sample: the next one is 20 ms away, and no
  // probe or start-up step takes that long.
  if (mpu_ok && now - t_imu > 2) return;
  #endif

  if (hp_init >= 0) {                   // a sensor is being started
    uint8_t id = (uint8_t)hp_init;
    unsigned long u0 = micros();
    int8_t r = hpStep(id, now);
    unsigned long us = micros() - u0;
    if (us > hp_step_max_us) {
      hp_step_max_us = us;
      if (us > 5000)
        Serial.printf("[HOTPLUG] %s start-up step took %lu us\n", HP_NAME[id], us);
    }
    if (r == 0) return;
    hp_init = -1;
    hp[id].phase = 0;
    if (r > 0) {
      sensors_dirty = true;
      Serial.printf("[HOTPLUG] %s plugged in: started\n", HP_NAME[id]);
    } else {
      hp[id].failed = true;
      hp[id].t      = now;
      Serial.printf("[HOTPLUG] %s answers at 0x%02X but did not start: "
                    "next try in %lu s\n", HP_NAME[id], hp[id].addr,
                    HOTPLUG_RETRY_MS / 1000);
    }
    return;
  }

  if (hp_idx >= HP_ADDR_COUNT) {        // a new round once a second
    if (now - t_hp < HOTPLUG_MS) return;
    t_hp   = now;
    hp_idx = 0;
  }
  uint8_t k  = hp_idx++;                // one address per pass of the loop
  uint8_t id = HP_ADDRS[k].id;
  HpSlot& h  = hp[id];
  if (hpPresent(id)) { hp_seen[k] = 0; return; }   // working: never touched
  if (h.failed) {
    if (now - h.t < HOTPLUG_RETRY_MS) return;
    h.failed = false;
  }
  unsigned long u0 = micros();
  bool answered = i2cPing(HP_ADDRS[k].addr);       // address only, ~0.2 ms
  unsigned long us = micros() - u0;
  if (us > hp_probe_max_us + 200) {
    hp_probe_max_us = us;
    if (us > 1500)
      Serial.printf("[HOTPLUG] asking 0x%02X (%s) took %lu us\n",
                    HP_ADDRS[k].addr, HP_NAME[id], us);
  }
  if (!answered) { hp_seen[k] = 0; return; }
  if (++hp_seen[k] < HOTPLUG_ANSWERS) return;      // must answer twice in a row
  hp_seen[k] = 0;
  h.addr  = HP_ADDRS[k].addr;
  h.phase = 1;
  h.t     = now;
  hp_init = (int8_t)id;
}

// ── I2C bus watch ───────────────────────────────────────────────
// Between two transactions SDA and SCL are both high. A connector pushed
// in while the box runs can hold one low; every transaction would then
// wait for its timeout. So the lines are looked at on every pass of the
// loop: low for 3 ms = stuck. The bus is then clocked free and restarted
// (~1 ms, again every 100 ms while it stays low) and no sensor is read
// until both lines are high; USB, WiFi and the 1 Hz packet go on.
static bool busLinesHigh() {
  return gpio_get_level((gpio_num_t)I2C_SDA) && gpio_get_level((gpio_num_t)I2C_SCL);
}

static void busService(unsigned long now) {
  if (!bus_watch) return;
  if (busLinesHigh()) {
    if (bus_stuck) {
      Serial.printf("[I2C] bus free again after %lu ms\n", now - t_bus_low);
      #if HAS_BMV080
      t_bmv_data = now;     // not served meanwhile: its 30 s start afresh
      #endif
    }
    bus_low = bus_stuck = bus_dead = false;
    return;
  }
  if (!bus_low) { bus_low = true; t_bus_low = now; return; }
  if (!bus_stuck) {
    if (now - t_bus_low < BUS_STUCK_MS) return;
    bus_stuck = true;
    bus_stuck_count++;
    t_bus_try = now - BUS_RETRY_MS;
    Serial.println("[I2C] SDA or SCL held low: freeing the bus");
  }
  // Every 100 ms at first; once a second after 2 s (a faulty module left
  // plugged in must not have the bus restarted ten times a second all day).
  if (now - t_bus_try >= (bus_dead ? 1000UL : BUS_RETRY_MS)) {
    t_bus_try = now;
    i2cBusReset();
  }
  if (!bus_dead && now - t_bus_low >= BUS_DEAD_MS) {
    bus_dead = true;
    Serial.println("[I2C] bus held low for 2 s: no sensor can be read");
    for (uint8_t id = 0; id < HP_COUNT; id++)
      if (hpPresent(id)) sensorGone(id);
    if (hp_init >= 0) { hp[hp_init] = HpSlot(); hp_init = -1; }
    memset(hp_seen, 0, sizeof(hp_seen));
  }
}

static void hotplugReport() {           // HOTPLUG command, USB only
  Serial.printf("[HOTPLUG] fw %s, sensors: %s\n", FW_VERSION,
                SENSOR_LIST.length() ? SENSOR_LIST.c_str() : "NONE");
  for (uint8_t id = 0; id < HP_COUNT; id++)
    Serial.printf("[HOTPLUG]   %-8s %s\n", HP_NAME[id],
                  hpPresent(id) ? "running"
                  : hp_init == (int8_t)id ? "starting"
                  : hp[id].failed ? "answers, did not start" : "missing");
  Serial.printf("[HOTPLUG] slowest probe %lu us, slowest start-up step %lu us, "
                "bus stuck %lu times%s\n", hp_probe_max_us, hp_step_max_us,
                bus_stuck_count, bus_watch ? "" : " (bus watch off)");
}

// ── Commands (USB serial and the WiFi link) ─────────────────────
static void queueHeaders() {      // headers on the WiFi link, through the queue
  StringPrint sp(tcp_out);
  sendHeadersTo(sp);
}

static void sendHeadersAll() {
  sendHeadersTo(Serial);
  if (tcp_announced && tcp.connected()) queueHeaders();
}

static void handleCommand(String cmd) {
  cmd.trim();
  cmd.toUpperCase();
  if (!cmd.length()) return;
  if (cmd == "IMU_MOUNT NORMAL" || cmd == "IMU_MOUNT FLIPPED") {
    imu_flipped = cmd.endsWith("FLIPPED");
    Preferences hw;
    hw.begin(HW_NAMESPACE, false);
    hw.putUChar(HW_KEY_MOUNT, imu_flipped ? 1 : 0);
    hw.end();
    Serial.printf("[IMU] Sensor mounting saved: %s\n",
                  imu_flipped ? "FLIPPED (readings turned over)"
                              : "NORMAL (readings unchanged)");
    sendLine(String("IMU_MOUNT: ") + (imu_flipped ? "FLIPPED" : "NORMAL"));
  } else if (cmd == "INFO") {
    sendHeadersAll();
  } else if (cmd == "HOTPLUG") {
    hotplugReport();
  #if HAS_SGP30
  } else if (cmd == "SGP_BASELINE CLEAR") {
    Preferences hw;
    hw.begin(HW_NAMESPACE, false);
    hw.remove(HW_KEY_SGP_ECO2);
    hw.remove(HW_KEY_SGP_TVOC);
    hw.end();
    Serial.println("[SGP30] Baseline forgotten; restart the box to apply");
  #endif
  } else {
    Serial.print("[CMD] Unknown command: ");
    Serial.println(cmd);
  }
}

// A line ends at CR or LF, or after 300 ms of silence, so the Serial
// Monitor works with any line-ending setting.
static LineIn serial_in = { "", 0 };
static LineIn tcp_in    = { "", 0 };

static void pollCommands(Stream& src, LineIn& in, unsigned long now) {
  while (src.available()) {
    char c = (char)src.read();
    in.t_last = now;
    if (c == '\n' || c == '\r') {
      if (in.buf.length()) { handleCommand(in.buf); in.buf = ""; }
    } else if (in.buf.length() < 64) {
      in.buf += c;
    }
  }
  if (in.buf.length() && now - in.t_last > 300) {
    handleCommand(in.buf);
    in.buf = "";
  }
}

// ── TCP: non-blocking connect with exponential backoff ──────────
// WiFiClient::connect(ip, port, timeout) waits in select() for the whole
// timeout when the PC firewall silently drops the SYN — up to 1.5 s with
// no IMU samples, every 5 s. Here the socket is opened non-blocking and
// polled with a zero timeout from loop(); only when the handshake has
// completed is the descriptor handed to a WiFiClient.
static void tcpAbortPending() {
  if (tcp_pending_fd >= 0) {
    lwip_close(tcp_pending_fd);
    tcp_pending_fd = -1;
  }
}

static void tcpFailed(const char* why) {
  tcpAbortPending();
  tcp_retry_ms = min((unsigned long)TCP_RETRY_MAX_MS, tcp_retry_ms * 2);
  Serial.printf("[WiFi] TCP connect failed (%s): next try in %lu s\n",
                why, tcp_retry_ms / 1000);
}

static void tcpStartConnect(unsigned long now) {
  t_last_tcp_try = now;
  Serial.print("[WiFi] Connecting to ");
  Serial.print(server_ip);
  Serial.printf(":%d ...\n", server_port);

  int fd = lwip_socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) { tcpFailed("socket"); return; }
  lwip_fcntl(fd, F_SETFL, lwip_fcntl(fd, F_GETFL, 0) | O_NONBLOCK);

  struct sockaddr_in addr = {};
  addr.sin_family      = AF_INET;
  addr.sin_port        = htons(server_port);
  addr.sin_addr.s_addr = (uint32_t)server_ip;
  int res = lwip_connect(fd, (struct sockaddr*)&addr, sizeof(addr));
  if (res < 0 && errno != EINPROGRESS) {
    lwip_close(fd);
    tcpFailed("refused");
    return;
  }
  tcp_pending_fd = fd;
  t_tcp_pending  = now;
}

// Returns true once, when the pending handshake has just succeeded.
static bool tcpPollConnect(unsigned long now) {
  if (tcp_pending_fd < 0) return false;
  fd_set wset;
  FD_ZERO(&wset);
  FD_SET(tcp_pending_fd, &wset);
  struct timeval tv0 = {0, 0};                       // poll, don't wait
  int res = lwip_select(tcp_pending_fd + 1, nullptr, &wset, nullptr, &tv0);
  if (res < 0) { tcpFailed("select"); return false; }
  if (res == 0) {
    if (now - t_tcp_pending >= TCP_CONNECT_TIMEOUT_MS) tcpFailed("timeout");
    return false;
  }
  int err = 0;
  socklen_t len = sizeof(err);
  if (lwip_getsockopt(tcp_pending_fd, SOL_SOCKET, SO_ERROR, &err, &len) < 0 || err != 0) {
    tcpFailed(err == ECONNREFUSED ? "refused" : "error");
    return false;
  }
  // Connected: back to blocking mode (as WiFiClient::connect leaves it)
  // and hand the descriptor over; WiFiClient closes it from now on.
  int fd = tcp_pending_fd;
  tcp_pending_fd = -1;
  lwip_fcntl(fd, F_SETFL, lwip_fcntl(fd, F_GETFL, 0) & ~O_NONBLOCK);
  tcp = WiFiClient(fd);
  tcp.setConnectionTimeout(TCP_WRITE_TIMEOUT_MS);   // bounds a stalled write
  tcp.setNoDelay(true);
  tcp_retry_ms = TCP_RETRY_MS;
  return true;
}

// ── Why a join failed (ESP-IDF disconnect reason) ───────────────
static void onStaDisconnected(WiFiEvent_t, WiFiEventInfo_t info) {
  uint8_t r = info.wifi_sta_disconnected.reason;
  // 8 (ASSOC_LEAVE) and 36 (STA_LEAVING) are the box's own disconnects:
  // the core calls disconnect() before every retry, and that event would
  // hide the real reason (e.g. 201, network not found).
  if (r == WIFI_REASON_ASSOC_LEAVE || r == 36) return;
  sta_reason = r;
  sta_reason_seen = r;
  t_sta_event = millis();
}

static FailKind failKind(uint8_t r) {
  switch (r) {
    case 0:                                        return F_NONE;
    case WIFI_REASON_NO_AP_FOUND:
    case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
    case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
    case WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD: return F_NOT_FOUND;
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_MIC_FAILURE:                  return F_PASSWORD;
    default:                                       return F_OTHER;
  }
}

static const char* failText(uint8_t r) {           // serial log, English
  switch (failKind(r)) {
    case F_NOT_FOUND: return "network not found (out of range, or 5 GHz only)";
    case F_PASSWORD:  return "wrong password";
    case F_OTHER:     return "no answer from the network";
    default:          return "timed out";
  }
}

// Network names are typed by people: an apostrophe or '<' must not break
// the page (and must not inject markup into it).
static String htmlEscape(const String& in) {
  String out;
  out.reserve(in.length() + 8);
  for (size_t i = 0; i < in.length(); i++) {
    char c = in[i];
    switch (c) {
      case '&':  out += F("&amp;");  break;
      case '<':  out += F("&lt;");   break;
      case '>':  out += F("&gt;");   break;
      case '\'': out += F("&#39;");  break;
      case '"':  out += F("&quot;"); break;
      default:   out += c;
    }
  }
  return out;
}

// ── Provisioning portal ─────────────────────────────────────────
static void handleRoot() {
  String html;
  html.reserve(3000);
  html += F("<!DOCTYPE html><html lang='en'><head><meta charset='utf-8'>"
            "<meta name='viewport' content='width=device-width,initial-scale=1'>"
            "<title>MagicBox</title><style>"
            "body{font-family:sans-serif;background:#EEF6FF;color:#1E3A5F;"
            "max-width:420px;margin:24px auto;padding:0 16px}"
            "h1{font-size:22px}div.c{background:#fff;border-radius:12px;"
            "padding:20px;box-shadow:0 2px 8px rgba(30,58,95,.15)}"
            "label{display:block;margin:12px 0 4px;font-weight:600}"
            "input,select{width:100%;padding:10px;border:1px solid #94A3B8;"
            "border-radius:8px;font-size:15px;box-sizing:border-box}"
            "button{margin-top:18px;width:100%;padding:12px;background:#2563EB;"
            "color:#fff;border:none;border-radius:8px;font-size:16px;font-weight:700}"
            "p.m{color:#64748B;font-size:13px}"
            "label.s{display:flex;gap:8px;align-items:center;font-weight:400;"
            "font-size:14px}label.s input{width:auto}</style></head><body>"
            "<h1>&#128230; MagicBox ");
  html += DEVICE_ID;
  html += F("</h1><div class='c'><form method='POST' action='/save'>"
            "<label>WiFi network</label><select name='ssid'>");
  html += scan_options;
  html += F("</select><p class='m'>The box sees 2.4 GHz networks only. "
            "&#128274; = password; the dots show the signal.</p>"
            "<label>...or type the network name</label>"
            "<input name='ssid_manual' placeholder='(optional)'>"
            "<label>Password</label>"
            "<input type='password' name='pass' id='pw' placeholder='network password'>"
            "<label class='s'><input type='checkbox' "
            "onclick=\"document.getElementById('pw').type=this.checked?'text':'password'\">"
            "Show password</label>"
            "<button type='submit'>Save and connect</button>"
            "</form><p class='m'>Firmware v" FW_VERSION
            " &middot; After saving, the box restarts and connects to the "
            "app on the PC by itself.</p></div></body></html>");
  web.send(200, "text/html", html);
}

static void handleSave() {
  String ssid = web.arg("ssid_manual");
  if (!ssid.length()) ssid = web.arg("ssid");
  String pass = web.arg("pass");
  if (!ssid.length()) {
    web.send(400, "text/plain", "The network name is missing.");
    return;
  }
  prefs.putString("ssid", ssid);
  prefs.putString("pass", pass);
  web.send(200, "text/html",
           F("<html><body style='font-family:sans-serif;text-align:center;"
             "margin-top:40px'><h2>&#9989; Saved!</h2>"
             "<p>The box is restarting and connecting...</p></body></html>"));
  Serial.printf("[PORTAL] Saved network \"%s\": restarting\n", ssid.c_str());
  delay(1500);
  ESP.restart();
}

// Captive-portal trick: any unknown URL (connectivity checks included)
// is redirected to the config page, so phones pop it up automatically.
static void handleNotFound() {
  web.sendHeader("Location", "http://192.168.4.1/", true);
  web.send(302, "text/plain", "");
}

// Android 11+ and iOS 14+ read the setup page's address from DHCP option
// 114 (RFC 8910) and offer "Sign in to network" at once, instead of
// probing the web first; some phones (Samsung) otherwise just say
// "connected without internet" and never open the page.
static void announcePortalUri() {
  static const char uri[] = "http://192.168.4.1/";
  esp_netif_t* ap = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
  if (!ap) return;
  esp_netif_dhcps_stop(ap);
  esp_netif_dhcps_option(ap, ESP_NETIF_OP_SET, ESP_NETIF_CAPTIVEPORTAL_URI,
                         (void*)uri, strlen(uri));
  esp_netif_dhcps_start(ap);
}

static void startPortal() {
  wifi_state = W_PORTAL;
  udp.stop();
  udp_started = false;
  tcpAbortPending();
  tcp.stop();
  tcp_announced = false;

  // Scan first (needs STA side), then bring up the AP. The scan comes back
  // strongest first; a dual-band router may list the same name twice.
  WiFi.disconnect(false, false);
  WiFi.mode(WIFI_AP_STA);
  int n = WiFi.scanNetworks();
  scan_options = "";
  String seen = "\n";
  int shown = 0;
  Serial.printf("[PORTAL] %d networks seen (2.4 GHz only):\n", n < 0 ? 0 : n);
  for (int i = 0; i < n && shown < 12; i++) {
    String s = WiFi.SSID(i);
    if (!s.length() || seen.indexOf("\n" + s + "\n") >= 0) continue;
    seen += s + "\n";
    int rssi = WiFi.RSSI(i);
    bool locked = WiFi.encryptionType(i) != WIFI_AUTH_OPEN;
    Serial.printf("[PORTAL]   %-32s %4d dBm ch%-2d %s\n", s.c_str(), rssi,
                  WiFi.channel(i), locked ? "locked" : "open");
    const char* bars = rssi > -60 ? "&#9679;&#9679;&#9679;"
                     : rssi > -72 ? "&#9679;&#9679;&#9675;"
                                  : "&#9679;&#9675;&#9675;";
    String e = htmlEscape(s);
    scan_options += "<option value='" + e + "'";
    if (s == sta_ssid) scan_options += " selected";
    scan_options += ">" + e + " " + bars + (locked ? " &#128274;" : "") + "</option>";
    shown++;
  }
  WiFi.scanDelete();
  if (!scan_options.length())
    scan_options = F("<option value=''>(no 2.4 GHz network found)</option>");

  char ap_ssid[24];
  snprintf(ap_ssid, sizeof(ap_ssid), AP_PREFIX "%s", DEVICE_ID + 4);  // skip "BOX_"
  WiFi.softAP(ap_ssid);   // open network — classroom setup simplicity
  announcePortalUri();

  dns.start(53, "*", WiFi.softAPIP());
  if (!portal_up) {                  // routes are registered once
    web.on("/", handleRoot);
    web.on("/save", HTTP_POST, handleSave);
    web.onNotFound(handleNotFound);
  }
  web.begin();
  portal_up = true;
  t_portal_retry = millis();

  Serial.printf("[PORTAL] AP \"%s\" up: join it and open http://192.168.4.1/\n",
                ap_ssid);
}

static void staProtocol() {
#if WIFI_NO_11N
  esp_err_t e = esp_wifi_set_protocol(WIFI_IF_STA, WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G);
  Serial.printf("[WiFi] 802.11b/g only (11n off): %s\n", e == ESP_OK ? "ok" : "failed");
#endif
}

// ── WiFi: state machine — portal / STA connect / beacon+TCP ────
static void wifiLoop(unsigned long now) {
  switch (wifi_state) {

    case W_PORTAL:
      dns.processNextRequest();
      web.handleClient();
      // Nobody on the page and a network is saved: the router may simply
      // have come up after the box. Try it again, keeping the AP up. Not
      // while a phone is connected -- joining can move the radio to another
      // channel and would drop the teacher mid-typing.
      if (sta_ssid.length() && WiFi.softAPgetStationNum() == 0 &&
          now - t_portal_retry > PORTAL_RETRY_MS) {
        t_portal_retry = now;
        portal_retrying = true;
        sta_reason = 0;
        wifi_state = W_STA_CONNECTING;
        t_sta_start = now;
        WiFi.begin(sta_ssid.c_str(), sta_pass.c_str());
        Serial.printf("[WiFi] Portal idle: trying \"%s\" again\n", sta_ssid.c_str());
      }
      return;

    case W_STA_CONNECTING:
      if (portal_up) {                 // keep serving the page meanwhile
        dns.processNextRequest();
        web.handleClient();
      }
      if (WiFi.status() == WL_CONNECTED) {
        wifi_state = W_STA_RUNNING;
        fail_reason = 0;
        if (portal_up) {               // joined from the portal: close it
          web.stop();
          dns.stop();
          WiFi.softAPdisconnect(true);
          WiFi.mode(WIFI_STA);
          portal_up = false;
        }
        portal_retrying = false;
        Serial.print("[WiFi] Connected, IP: ");
        Serial.println(WiFi.localIP());
      } else if (now - t_sta_start > STA_TIMEOUT_MS) {
        fail_reason = sta_reason ? sta_reason : 255;
        Serial.printf("[WiFi] Cannot join \"%s\": %s (reason %u)\n",
                      sta_ssid.c_str(), failText(fail_reason), fail_reason);
        WiFi.disconnect(false, false);  // stop the STA's own retries
        if (portal_retrying) {         // portal still up: just wait again
          portal_retrying = false;
          wifi_state = W_PORTAL;
          t_portal_retry = now;
        } else {
          Serial.println("[WiFi] Opening config portal");
          startPortal();
        }
      }
      return;

    case W_STA_RUNNING:
      break;  // continue below
  }

  if (WiFi.status() != WL_CONNECTED) {
    if (udp_started) {
      udp.stop();
      udp_started = false;
      tcpAbortPending();
      tcp.stop();
      tcp_announced = false;
      tcpDrop();
      t_sta_lost = now;
      t_sta_rejoin = now;
      sta_rejoin_ms = STA_REJOIN_MIN_MS;
      Serial.printf("[WiFi] Connection lost (reason %u): waiting for reconnect\n",
                    sta_reason_seen);
    }
    // The core rejoins by itself only for some reasons; for the others it
    // goes quiet and the box would stay offline. Step in only then: no
    // disconnect event for 10 s means the core is not trying any more
    // (interrupting a join in progress makes the router refuse the box).
    if (t_sta_lost && (long)(now - t_sta_event) >= (long)STA_REJOIN_QUIET_MS &&
        now - t_sta_rejoin >= sta_rejoin_ms) {
      t_sta_rejoin = now;
      t_sta_event  = now;   // give this join its own quiet window
      sta_rejoin_ms = min((unsigned long)STA_REJOIN_MAX_MS, sta_rejoin_ms * 2);
      Serial.printf("[WiFi] Still offline after %lu s (reason %u): rejoining \"%s\"\n",
                    (now - t_sta_lost) / 1000, sta_reason_seen, sta_ssid.c_str());
      WiFi.disconnect(false, false);
      staProtocol();
      WiFi.begin(sta_ssid.c_str(), sta_pass.c_str());
    }
    return;
  }

  if (!udp_started) {
    udp.begin(BEACON_PORT);
    udp_started = true;
    if (t_sta_lost)
      Serial.printf("[WiFi] Back after %lu s\n", (now - t_sta_lost) / 1000);
    t_sta_lost = 0;
    Serial.printf("[WiFi] Signal %d dBm, channel %d\n", WiFi.RSSI(), WiFi.channel());
    Serial.print("[WiFi] IP: ");
    Serial.print(WiFi.localIP());
    Serial.printf(", listening for beacon on UDP %d\n", BEACON_PORT);
  }

  // Beacon: "MAGICBOX:EDUGEOLAB:<ip>:<port>" — refreshes the server
  // address every time, so a server restart or IP change is picked up.
  int pkt = udp.parsePacket();
  if (pkt > 0) {
    char buf[80];
    int n = udp.read(buf, sizeof(buf) - 1);
    if (n > 0) {
      buf[n] = 0;
      String msg(buf);
      msg.trim();
      String prefix = String("MAGICBOX:") + DISCOVERY_TOKEN + ":";
      if (msg.startsWith(prefix)) {
        String rest = msg.substring(prefix.length());   // "<ip>:<port>"
        int sep = rest.lastIndexOf(':');
        if (sep > 0) {
          IPAddress ip;
          uint16_t port = (uint16_t)rest.substring(sep + 1).toInt();
          if (ip.fromString(rest.substring(0, sep)) && port > 0) {
            if (ip != server_ip || port != server_port) {
              // A different PC (or the app restarted on another port):
              // forget the backoff and any handshake to the old address.
              tcpAbortPending();
              tcp_retry_ms   = TCP_RETRY_MS;
              t_last_tcp_try = now - TCP_RETRY_MS;   // try right away
            }
            server_ip   = ip;
            server_port = port;
          }
        }
      }
    }
  }

  if (tcp.connected()) return;

  if (tcp_announced) {
    // Session dropped — clean up and let the retry below reconnect.
    tcp.stop();
    tcp_announced = false;
    tcpDrop();
    Serial.printf("[WiFi] TCP closed: will reconnect (signal %d dBm)\n", WiFi.RSSI());
  }

  if (tcp_pending_fd >= 0) {
    if (tcpPollConnect(now)) {
      tcpDrop();
      tcp_dropped = 0;
      t_tcp_sent = now;
      queueHeaders();         // first lines of the session, sent with the next batch
      tcp_announced = true;
      tcp_in.buf = "";
      Serial.println("[WiFi] TCP connected: streaming");
    }
  } else if (server_port != 0 && now - t_last_tcp_try >= tcp_retry_ms) {
    tcpStartConnect(now);
  }
}

// ────────────────────────────────────────────────────────────────
void setup() {
  Serial.begin(115200);
  delay(200);

  snprintf(DEVICE_ID, sizeof(DEVICE_ID), "BOX_%04X",
           (uint16_t)(ESP.getEfuseMac() >> 32));

  // Unknown header lines are ignored by the app's parser — safe to add.
  Serial.printf("[BOOT] MagicBox fw v%s (build %s)\n",
                FW_VERSION, __DATE__);

  // Hold BOOT at power-up → erase saved WiFi (factory reset)
  pinMode(RESET_BTN_PIN, INPUT_PULLUP);
  prefs.begin("magicbox", false);
  delay(50);
  if (digitalRead(RESET_BTN_PIN) == LOW) {
    prefs.clear();
    Serial.println("[PORTAL] BOOT held: saved WiFi erased");
  }
  sta_ssid = prefs.getString("ssid", "");
  sta_pass = prefs.getString("pass", "");

  {
    Preferences hw;
    hw.begin(HW_NAMESPACE, true);     // read-only; absent = default
    imu_flipped = hw.getUChar(HW_KEY_MOUNT, 1) != 0;
    hw.end();
  }
  Serial.printf("[IMU] Sensor mounting: %s\n", imu_flipped ? "FLIPPED" : "NORMAL");

  i2cStart();      // 100 kHz on purpose, see i2cStart()

  SENSOR_LIST = "";

  #if HAS_VEML7700
    veml_ok = veml.begin();
    for (int r = 0; !veml_ok && r < 2; r++) { delay(50); veml_ok = veml.begin(); }
    if (veml_ok) {
      vemlSetRung(VEML_START, millis());
      SENSOR_LIST += "LUX,WHITE,RAW";
    }
    Serial.printf("[VEML7700] %s\n", veml_ok ? "OK" : "FAIL");
  #endif

  #if HAS_BME280
    bme_ok = bme.begin(0x76);
    if (!bme_ok) bme_ok = bme.begin(0x77);
    for (int r = 0; !bme_ok && r < 2; r++) {
      delay(100);
      bme_ok = bme.begin(0x76);
      if (!bme_ok) bme_ok = bme.begin(0x77);
    }
    if (bme_ok) {
      bme.setSampling(Adafruit_BME280::MODE_NORMAL,
                      Adafruit_BME280::SAMPLING_X1,
                      Adafruit_BME280::SAMPLING_X1,
                      Adafruit_BME280::SAMPLING_X1,
                      Adafruit_BME280::FILTER_X2,
                      Adafruit_BME280::STANDBY_MS_1000);
      if (SENSOR_LIST.length()) SENSOR_LIST += ",";
      SENSOR_LIST += "T,H,P,ALT";
    }
    Serial.printf("[BME280] %s\n", bme_ok ? "OK" : "FAIL");
  #endif

  #if HAS_MPU6500
    mpu_ok = mpuInit();
    for (int r = 0; !mpu_ok && r < 2; r++) {   // transient-fault retries
      delay(150);
      mpu_ok = mpuRecover();
    }
    if (mpu_ok) {
      if (SENSOR_LIST.length()) SENSOR_LIST += ",";
      SENSOR_LIST += "AX,AY,AZ,GX,GY,GZ";
    }
    Serial.printf("[MPU6500] %s\n", mpu_ok ? "OK" : "FAIL");
  #endif

  #if HAS_SCD41
    scd41_ok = scd41.begin(Wire);
    t_scd_data = millis();
    if (scd41_ok) {
      scd41.startPeriodicMeasurement();
      if (SENSOR_LIST.length()) SENSOR_LIST += ",";
      SENSOR_LIST += "CO2,TEMP_SCD,HUM_SCD";
    }
    Serial.printf("[SCD41] %s\n", scd41_ok ? "OK" : "FAIL");
  #endif

  #if HAS_SOIL
    // A quick address probe first: seesaw.begin() spends ~100 ms on
    // every address that does not answer.
    for (uint8_t a : SOIL_ADDRS) {
      Wire.beginTransmission(a);
      if (Wire.endTransmission() != 0) continue;
      if (soil.begin(a)) { soil_ok = true; soil_addr = a; break; }
    }
    if (soil_ok) {
      if (SENSOR_LIST.length()) SENSOR_LIST += ",";
      SENSOR_LIST += "SOIL,SOIL_T";
      Serial.printf("[SOIL] OK at 0x%02X\n", soil_addr);
    } else {
      Serial.println("[SOIL] not fitted");
    }
  #endif

  #if HAS_SGP30
    sgp_ok = sgp.begin(&Wire);       // also starts IAQ (IAQ_init)
    if (sgp_ok) {
      t_sgp_start = millis();
      Preferences hw;
      hw.begin(HW_NAMESPACE, true);
      uint16_t be = hw.getUShort(HW_KEY_SGP_ECO2, 0);
      uint16_t bt = hw.getUShort(HW_KEY_SGP_TVOC, 0);
      hw.end();
      if (be && bt && sgp.setIAQBaseline(be, bt))
        Serial.printf("[SGP30] OK, baseline restored (0x%04X 0x%04X)\n", be, bt);
      else
        Serial.println("[SGP30] OK, no baseline yet (12 h to learn one)");
      if (SENSOR_LIST.length()) SENSOR_LIST += ",";
      SENSOR_LIST += "TVOC,ECO2";
    } else {
      Serial.println("[SGP30] not fitted");
    }
  #endif

  #if HAS_SGP41
    {
      uint16_t sn[3], tr = 0;
      bool found = sgp41Send(SGP41_CMD_SERIAL, nullptr, 0);
      if (found) { delay(2); found = sgp41Read(sn, 3); }
      if (found) {
        // Self-test checks the hotplate and both MOX pixels (320 ms).
        bool test = sgp41Send(SGP41_CMD_TEST, nullptr, 0);
        if (test) { delay(330); test = sgp41Read(&tr, 1); }
        if (test && (tr & 0x0F) == 0) {
          sgp41_ok = true;
          if (SENSOR_LIST.length()) SENSOR_LIST += ",";
          SENSOR_LIST += "VOC_IDX,NOX_IDX";
          Serial.printf("[SGP41] OK, serial %04X%04X%04X, self-test passed\n",
                        sn[0], sn[1], sn[2]);
        } else {
          Serial.printf("[SGP41] self-test FAILED (%s0x%02X): SGP41 off\n",
                        test ? "" : "no answer, ", test ? (tr & 0x0F) : 0);
        }
      } else {
        Serial.println("[SGP41] not fitted");
      }
    }
  #endif

  #if HAS_BMV080
    // Probe first: the library's begin() would call Wire.begin() again.
    Wire.setTimeOut(I2C_TIMEOUT_BMV_MS);
    bmv_addr = bmvProbe();
    if (!bmv_addr) {                  // a crossed cable answers only this way
      bmvBus(true);
      bmv_addr = bmvProbe();
      bmv_swapped = bmv_addr != 0;
      if (!bmv_swapped) bmvBus(false);
    }
    if (bmv_addr) {
      bmv = new DFRobot_BMV080_I2C(&Wire, bmv_addr);
      uint16_t st = bmv->openBmv080();
      if (st == 0) {
        bmv->setObstructionDetection(true);
        bmv->setDoVibrationFiltering(true);       // boxes get picked up
        bmv->setMeasurementAlgorithm(BALANCED);   // between fast and precise
        int ms = bmv->setBmv080Mode(CONTINUOUS_MODE);
        bmv_ok = (ms == 0);
        if (!bmv_ok) Serial.printf("[BMV080] start failed (%d)\n", ms);
      } else {
        Serial.printf("[BMV080] open failed at 0x%02X (status %u)\n", bmv_addr, st);
      }
    }
    char sid[13] = "";
    if (bmv_ok) bmv->getBmv080ID(sid);
    if (bmv_swapped) {
      bmvBus(false);
      Serial.printf("[BMV080] found at 0x%02X only with SDA and SCL swapped: "
                    "it works, but cross the two wires back when you can\n",
                    bmv_addr);
    }
    if (bmv_ok) {
      t_bmv_start = t_bmv_data = millis();
      if (SENSOR_LIST.length()) SENSOR_LIST += ",";
      SENSOR_LIST += "PM1,PM25,PM10";
      Serial.printf("[BMV080] OK at 0x%02X, id %s\n", bmv_addr, sid);
    } else if (!bmv_addr) {
      Serial.println("[BMV080] not fitted");
    }
    Wire.setTimeOut(I2C_TIMEOUT_MS);
  #endif

  #if HAS_VEML7700
    // Give auto-range a moment so the very first packet already carries
    // light (≤ 1.5 s, boot only — in normal light it settles in ~0.3 s).
    for (unsigned long t0 = millis(); veml_ok && !c_veml.ok && millis() - t0 < 1500; ) {
      vemlService(millis());
      delay(5);
    }
  #endif

  buildSensorList();        // the same list, from the flags (as after a hot-plug)

  // Bus watch self-check: both lines must read high here. If they read
  // low while Wire owns them but high as plain inputs, the pins cannot be
  // read back under Wire and the watch is switched off rather than stop
  // the sensors. (Really held low: the watch frees the bus in loop().)
  if (!busLinesHigh()) {
    delay(5);
    if (!busLinesHigh()) {
      Wire.end();
      pinMode(I2C_SDA, INPUT_PULLUP);
      pinMode(I2C_SCL, INPUT_PULLUP);
      delay(1);
      bool free_as_gpio = digitalRead(I2C_SDA) && digitalRead(I2C_SCL);
      i2cStart();
      delay(1);
      if (free_as_gpio && !busLinesHigh()) {
        bus_watch = false;
        Serial.println("[I2C] SDA/SCL cannot be read back under Wire: bus watch off");
      }
    }
  }

  sendHeadersTo(Serial);

  if (sta_ssid.length()) {
    wifi_state = W_STA_CONNECTING;
    t_sta_start = millis();
    WiFi.onEvent(onStaDisconnected, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    staProtocol();
    WiFi.setSleep(false);   // power save off: on USB power, and modem sleep
                            // delays the ACKs a 50 Hz stream lives on
    WiFi.begin(sta_ssid.c_str(), sta_pass.c_str());  // non-blocking; wifiLoop() polls
    Serial.printf("[WiFi] Joining \"%s\" ...\n", sta_ssid.c_str());
  } else {
    Serial.println("[WiFi] No saved network: opening config portal");
    startPortal();
  }
}

// ────────────────────────────────────────────────────────────────
void loop() {
  unsigned long now = millis();

  wifiLoop(now);
  tcpService(now);
  pollCommands(Serial, serial_in, now);
  if (tcp.connected()) pollCommands(tcp, tcp_in, now);

  // No sensor is read while SDA or SCL is held low (2.5.2): every
  // transaction would wait for its timeout. busService() frees the bus.
  busService(now);
  const bool i2c_ok = !bus_stuck && !bus_low;   // low just now: skip this pass too
  bool busy_pass = false;     // a slow reading ran: hot-plug waits its turn

  #if HAS_VEML7700
  if (i2c_ok) vemlService(now);   // auto-range: short register reads, never waits
  #endif

  // ── IMU @ 50 Hz (with self-healing) ───────────────────────────
  // 0.5 s of failed reads: the bus is restarted (~1 ms). If the sensor
  // still answers (asleep after a power dip, loose wire) it is started
  // again on the spot, as since 2.2.3 (12 ms, with nothing to lose: it
  // was not delivering). If it does not answer, or three restarts in a
  // row bring no reading, it is left out and the hot-plug search takes
  // over. (To 2.5.1: 30 tries, then off until the next reset.)
  #if HAS_MPU6500
  if (mpu_ok && i2c_ok && now - t_imu >= IMU_MS) {
    t_imu = now;
    float v[6];
    if (!mpuRead(v)) {
      if (++imu_fail >= IMU_GONE_READS) {
        imu_fail = 0;
        busy_pass = true;
        i2cBusReset();
        bool back = imu_restarts < 3 && i2cPing(MPU_ADDR) && mpuInit();
        Serial.printf("[MPU6500] no reading for 0.5 s: %s\n",
                      back ? "started again" : "left out");
        if (back) {
          imu_restarts++;
        } else {
          bool answers = imu_restarts >= 3;
          imu_restarts = 0;
          sensorGone(HP_MPU);
          if (answers) {              // it answers but does not deliver:
            hp[HP_MPU].failed = true; // try again in 10 s, not every second
            hp[HP_MPU].t = now;
          }
        }
      }
    } else {
      imu_fail = 0;
      imu_restarts = 0;
      String s;
      s.reserve(140);
      s += "{\"id\":\"";    s += DEVICE_ID;
      s += "\",\"ts_ms\":"; s += now;
      s += ",\"imu_hz\":50,\"imu\":[[";
      s += String(v[0], 3); s += ",";
      s += String(v[1], 3); s += ",";
      s += String(v[2], 3); s += ",";
      s += String(v[3], 3); s += ",";
      s += String(v[4], 3); s += ",";
      s += String(v[5], 3);
      s += "]]}";
      sendLine(s, true);      // IMU: may be left out when WiFi backs up
    }
  }
  #endif

  // ── BMV080: serve the driver every 200 ms, keep the last result ─
  #if HAS_BMV080
  if (bmv_ok && i2c_ok && now - t_bmv_serve >= BMV_SERVE_MS) {
    t_bmv_serve = now;
    busy_pass = true;
    float p1, p25, p10;
    unsigned long t0 = millis();
    Wire.setTimeOut(I2C_TIMEOUT_BMV_MS);
    if (bmv_swapped) bmvBus(true);
    bool got = bmv->getBmv080Data(&p1, &p25, &p10);
    bool obs = got && bmv->ifObstructed();
    if (bmv_swapped) bmvBus(false);
    Wire.setTimeOut(I2C_TIMEOUT_MS);
    unsigned long took = millis() - t0;
    // The driver reads its FIFO here; a long call delays the 50 Hz IMU.
    // Reported once per new maximum, so the first bench run shows it.
    static unsigned long bmv_took_max = 20;
    if (took > bmv_took_max) {
      bmv_took_max = took;
      Serial.printf("[BMV080] driver call took %lu ms\n", took);
    }
    if (got) {
      t_bmv_data = now;
      if (obs != c_bmv.obstructed)
        Serial.println(obs ? "[BMV080] something static in front of the laser: PM left out"
                           : "[BMV080] view clear again");
      c_bmv = { p1, p25, p10, obs };
    } else if (now - t_bmv_data >= BMV_DEAD_MS) {
      bmv_ok = false;
      sensors_dirty = true;       // PM1, PM25, PM10 leave the SENSORS: list
      Serial.println("[BMV080] no result for 30 s: PM sensor off");
    }
  }
  #endif

  // ── SCD41 @ 0.2 Hz (5 s hardware cycle) ───────────────────────
  #if HAS_SCD41
  // 5 s after a result; when it is not ready yet, again every second
  // (2.5.2; before, a miss cost another 5 s). No result for 12 s, two
  // cycles: the sensor is gone.
  if (scd41_ok && i2c_ok && now - t_scd >= scd_wait) {
    t_scd = now;
    busy_pass = true;
    if (scd41.readMeasurement()) {
      c_scd.co2 = scd41.getCO2();
      c_scd.T   = round(scd41.getTemperature() * 10) / 10.0f;
      c_scd.H   = round(scd41.getHumidity()    * 10) / 10.0f;
      c_scd.ok  = true;
      t_scd_data = now;
      scd_wait   = SCD_MS;
    } else {
      scd_wait = SCD_RETRY_MS;
      if (now - t_scd_data >= SCD_GONE_MS) sensorGone(HP_SCD);
    }
  }
  #endif

  // ── Slow sensors @ 1 Hz ───────────────────────────────────────
  if (now - t_slow >= SLOW_MS) {
    t_slow = now;
    busy_pass = true;
    StaticJsonDocument<512> doc;
    doc["id"]    = DEVICE_ID;
    doc["ts_ms"] = now;
    JsonObject d = doc.createNestedObject("data");

    #if HAS_VEML7700
    // Still there and switched on? One register read. A miss leaves the
    // light out of this packet; two in a row = pulled out.
    if (veml_ok && i2c_ok) {
      if (vemlAlive()) {
        veml_fail = 0;
      } else {
        c_veml.ok = false;
        if (++veml_fail >= GONE_READS) sensorGone(HP_VEML);
      }
    }
    if (veml_ok && i2c_ok && c_veml.ok) {
      // Same keys and units as before. lux is now auto-ranged (≈0.004 lx
      // to direct sunlight); white/raw_als stay on the old gain-1/100 ms
      // count scale so files from older firmware remain comparable.
      // 0.1 lx steps as before; 0.01 lx below 10 lx, where the sensor
      // now resolves them (e.g. a covered box, a dark cupboard).
      d["lux"]     = c_veml.lux < 10.0f ? round(c_veml.lux * 100) / 100.0f
                                        : round(c_veml.lux * 10)  / 10.0f;
      d["white"]   = c_veml.white;
      d["raw_als"] = c_veml.raw;
    }
    #endif

    #if HAS_BME280
    // Still there and measuring? The library cannot say "no answer" (a
    // sensor pulled out read as nonsense), so one register is read first.
    if (bme_ok && i2c_ok) {
      if (bme.alive()) bme_fail = 0;
      else if (++bme_fail >= GONE_READS) sensorGone(HP_BME);
    }
    if (bme_ok && i2c_ok && bme_fail == 0 && now - t_bme_start >= 150) {
      float t = bme.readTemperature();
      float h = bme.readHumidity();
      float p = bme.readPressure() / 100.0f;
      if (t > -40 && t < 85 && h >= 0 && h <= 110 && p > 300 && p < 1100) {
        // 2 decimals: the BME280 resolves 0.01 °C / 0.01 hPa — at 1
        // decimal the live chart shows flat 0.1° staircase steps.
        d["T"]   = round(t * 100) / 100.0f;
        d["H"]   = round(min(h, 100.0f) * 100) / 100.0f;
        d["P"]   = round(p * 100) / 100.0f;
        d["ALT"] = round(bme.readAltitude(1013.25f) * 10) / 10.0f;
      }
    }
    #endif

    #if HAS_MPU6500
    // A motion sensor that lost power for a moment can come back awake
    // but at its reset ranges (2 g instead of 8 g: a box lying flat would
    // read 4 g). One register read a second; the settings are written
    // again when they are not ours. Given up after 3 tries in a row (a
    // clone that does not read the register back).
    static uint8_t mpu_cfg_tries = 0;
    if (mpu_ok && i2c_ok && mpu_cfg_tries < 3) {
      Wire.beginTransmission(MPU_ADDR);
      Wire.write(MPU_ACCEL_CFG);
      Wire.endTransmission(false);
      if (Wire.requestFrom((uint8_t)MPU_ADDR, (uint8_t)1, true) == 1) {
        uint8_t cfg = Wire.read();
        if (cfg == 0x10) {
          mpu_cfg_tries = 0;
        } else {
          mpu_cfg_tries++;
          mpuWrite(MPU_PWR_MGMT, 0x01);
          mpuConfigure();
          Serial.printf("[MPU6500] settings lost (0x%02X): written again\n", cfg);
        }
      }
    }
    #endif

    #if HAS_SOIL
    if (soil_ok && i2c_ok) {
      // touchRead ~3-5 ms, getTemp ~1 ms: fine inside the 20 ms IMU slot.
      // 65535 = no answer; the address is asked first (0.2 ms), because
      // touchRead retries for ~25 ms when nothing answers. getTemp has no
      // error return, hence the range check. A failed read leaves the
      // keys out of this packet; two in a row = pulled out (2.5.2; before,
      // 10 in a row switched it off until the next reset).
      uint16_t c = i2cPing(soil_addr) ? soil.touchRead(0) : 65535;
      if (c != 65535 && c < 4096) {
        soil_fail = 0;
        d["SOIL"] = c;
        float st = soil.getTemp();
        if (st > -40 && st < 85) d["SOIL_T"] = round(st * 10) / 10.0f;
      } else if (++soil_fail >= GONE_READS) {
        sensorGone(HP_SOIL);
      }
    }
    #endif

    #if HAS_SGP30
    if (sgp_ok && i2c_ok) {
      // Absolute humidity (mg/m³) from the BME280, else the SCD41; the
      // set command costs 10 ms, so once a minute is plenty.
      if (now - t_sgp_hum >= SGP_HUM_MS || t_sgp_hum == 0) {
        float ht = NAN, hh = NAN;
        #if HAS_BME280
        if (d["T"].is<float>() && d["H"].is<float>()) { ht = d["T"]; hh = d["H"]; }
        #endif
        #if HAS_SCD41
        if (isnan(ht) && c_scd.ok) { ht = c_scd.T; hh = c_scd.H; }
        #endif
        if (!isnan(ht)) {
          float ah = 216.7f * (hh / 100.0f * 6.112f *
                     expf(17.62f * ht / (243.12f + ht)) / (273.15f + ht));
          sgp.setHumidity((uint32_t)(ah * 1000.0f));
          t_sgp_hum = now;
        }
      }
      // IAQ_measure takes 12 ms. A failed read leaves the keys out; two
      // in a row = pulled out (10, then off until the next reset, to 2.5.1).
      if (sgp.IAQmeasure()) {
        sgp_fail = 0;
        if (now - t_sgp_start >= SGP_WARMUP_MS) {
          d["TVOC"] = sgp.TVOC;
          d["ECO2"] = sgp.eCO2;
        }
        unsigned long run = now - t_sgp_start;
        if (run >= SGP_BASE_FIRST_MS &&
            (t_sgp_base == 0 || now - t_sgp_base >= SGP_BASE_EVERY_MS)) {
          uint16_t be, bt;
          if (sgp.getIAQBaseline(&be, &bt)) {
            Preferences hw;
            hw.begin(HW_NAMESPACE, false);
            hw.putUShort(HW_KEY_SGP_ECO2, be);
            hw.putUShort(HW_KEY_SGP_TVOC, bt);
            hw.end();
            Serial.printf("[SGP30] Baseline saved (0x%04X 0x%04X)\n", be, bt);
          }
          t_sgp_base = now;
        }
      } else if (++sgp_fail >= GONE_READS) {
        sensorGone(HP_SGP30);
      }
    }
    #endif

    #if HAS_SGP41
    if (sgp41_ok && i2c_ok) {
      // Result of last second's command first (~2 ms on the bus), then
      // the next command. An index of 0 = the algorithm is still in its
      // 45 s start-up: the key is left out. A second without an answer
      // leaves the keys out; two in a row = pulled out (2.5.2).
      bool bad = false;
      if (sgp41_pending) {
        uint16_t raw[2];
        if (sgp41Read(raw, sgp41_pending == 2 ? 2 : 1)) {
          int32_t vi = voc_algo.process(raw[0]);
          if (sgp41_pending == 2) {
            int32_t ni = nox_algo.process(raw[1]);
            if (vi > 0) d["VOC_IDX"] = vi;
            if (ni > 0) d["NOX_IDX"] = ni;
          }
        } else {
          bad = true;
        }
      }
      {
        float ht = NAN, hh = NAN;
        #if HAS_BME280
        if (d["T"].is<float>() && d["H"].is<float>()) { ht = d["T"]; hh = d["H"]; }
        #endif
        #if HAS_SCD41
        if (isnan(ht) && c_scd.ok) { ht = c_scd.T; hh = c_scd.H; }
        #endif
        uint16_t comp[2];
        sgp41Comp(ht, hh, comp);
        bool cond = sgp41_cond > 0;
        if (sgp41Send(cond ? SGP41_CMD_COND : SGP41_CMD_MEAS, comp, 2)) {
          sgp41_pending = cond ? 1 : 2;
          if (cond && --sgp41_cond == 0)
            Serial.println("[SGP41] conditioning done, measuring VOC + NOx");
        } else {
          sgp41_pending = 0;
          bad = true;
        }
      }
      if (!bad) sgp41_fail = 0;
      else if (++sgp41_fail >= GONE_READS) sensorGone(HP_SGP41);
    }
    #endif

    #if HAS_BMV080
    if (bmv_ok && now - t_bmv_start >= BMV_WARMUP_MS &&
        now - t_bmv_data <= BMV_STALE_MS) {
      if (c_bmv.obstructed) {
        d["PM_OBS"] = 1;            // beam blocked: the app warns the teacher
      } else {
        d["PM1"]  = (int)lroundf(c_bmv.pm1);
        d["PM25"] = (int)lroundf(c_bmv.pm25);
        d["PM10"] = (int)lroundf(c_bmv.pm10);
      }
    }
    #endif

    #if HAS_SCD41
    // The last result, repeated between two 5 s cycles, never an old one.
    if (scd41_ok && c_scd.ok && now - t_scd_data <= SCD_STALE_MS) {
      d["co2"]      = c_scd.co2;
      d["TEMP_SCD"] = c_scd.T;
      d["HUM_SCD"]  = c_scd.H;
    }
    #endif

    String out;
    serializeJson(doc, out);
    sendLine(out);
  }

  // ── Sensors plugged in while the box runs ─────────────────────
  // Not in a pass that already read a slow sensor, nor just before the
  // 1 Hz packet: one piece of bus work per motion-sample period.
  if (!busy_pass && now - t_slow < SLOW_MS - 30) hotplugService(now);

  if (sensors_dirty) {        // a sensor came or went: tell the application
    sensors_dirty = false;
    buildSensorList();
    sendHeadersAll();
  }
}
