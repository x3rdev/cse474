// =============================================================================
// ble_link.cpp  -  BleTask: BLE GATT server for the LightBlue phone app
//                  (core 0, lowest priority).                    [BONUS]
//
// Service BLE_SERVICE_UUID, advertised as "HomeAlarm":
//   ...0002 Status  (read, notify)  "ARMED Z0100"   state [countdown] Z<door beam pir heat>
//   ...0003 Alert   (read, notify)  "ALARM BEAM"    sent the moment the alarm trips
//   ...0004 Command (write)         "ARM" or "DISARM 1234"  -> authQ
//   ...0005 Sensors (read, notify)  "T23.4 R+0.5 B100"  temp, C/min, beam hit %
// All payloads are kept <= 20 bytes so they fit the default BLE MTU.
// In LightBlue: connect, open each characteristic, set format to UTF-8 String,
// tap "Listen for notifications" on Status / Alert / Sensors.
//
// Trigger : notifyQ (from AlarmFSM, core 1) with a BLE_STATUS_MS timeout, so
//           alerts go out immediately and status refreshes every 0.5 s.
// Real-time safety: priority 1 (lowest app task) and it never holds a lock
//           that a real-time task needs for more than a struct copy.
// Measures: notifyQ enqueue -> notify() returned latency ('t' prints it).
// =============================================================================
#include "shared.h"
#include "stats.h"
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>

#define BLE_SENSORS_UUID "6e1a0005-4b2c-4f6a-9a3e-0c1f00a1a1a1"

static BLECharacteristic *s_status  = nullptr;
static BLECharacteristic *s_alert   = nullptr;
static BLECharacteristic *s_cmd     = nullptr;
static BLECharacteristic *s_sensors = nullptr;

static const char *const STATE_SHORT[] = { "DISARMED", "EXIT", "ARMED", "ENTRY", "ALARM" };

class ServerCallbacks : public BLEServerCallbacks {
  void onConnect(BLEServer *) override {
    g_bleConnected = true;
    logEvent("BLE CONNECTED");
  }
  void onDisconnect(BLEServer *) override {
    g_bleConnected = false;
    logEvent("BLE DISCONNECTED");
    BLEDevice::startAdvertising();      // let the phone reconnect
  }
};

// Runs in the BLE host task's context: just parse and hand off to AlarmFSM.
class CommandCallbacks : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic *c) override {
    String v = c->getValue();
    v.trim();
    v.toUpperCase();
    AuthMsg a = {};
    if (v == "ARM") {
      a.kind = AUTH_BLE_ARM;
    } else if (v.startsWith("DISARM")) {
      String pin = v.substring(6);
      pin.trim();
      a.kind = AUTH_BLE_DISARM;
      strlcpy(a.data, pin.c_str(), sizeof(a.data));
    } else {
      logEvent("BLE CMD? %.12s", v.c_str());
      return;
    }
    queueSendCounted(authQ, &a, QI_AUTH);
  }
};

static void setAndNotify(BLECharacteristic *c, const char *text) {
  c->setValue((const uint8_t *)text, strlen(text));
  if (g_bleConnected) c->notify();
}

void bleTask(void *) {
  BLEDevice::init(BLE_DEVICE_NAME);
  BLEServer *server = BLEDevice::createServer();
  server->setCallbacks(new ServerCallbacks());

  BLEService *svc = server->createService(BLE_SERVICE_UUID);
  s_status  = svc->createCharacteristic(BLE_STATUS_UUID,  BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY);
  s_alert   = svc->createCharacteristic(BLE_ALERT_UUID,   BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY);
  s_cmd     = svc->createCharacteristic(BLE_CMD_UUID,     BLECharacteristic::PROPERTY_WRITE | BLECharacteristic::PROPERTY_WRITE_NR);
  s_sensors = svc->createCharacteristic(BLE_SENSORS_UUID, BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY);
  s_cmd->setCallbacks(new CommandCallbacks());
  s_alert->setValue("NO ALARM");
  svc->start();

  BLEAdvertising *adv = BLEDevice::getAdvertising();
  adv->addServiceUUID(BLE_SERVICE_UUID);
  adv->setScanResponse(true);
  BLEDevice::startAdvertising();
  logEvent("BLE ADVERTISING");

  char buf[24];
  for (;;) {
    NotifyMsg n;
    bool woken = xQueueReceive(notifyQ, &n, pdMS_TO_TICKS(BLE_STATUS_MS)) == pdTRUE;
    if (woken) {
      if (n.kind == NOTE_ALARM) {
        snprintf(buf, sizeof(buf), "ALARM %s", n.zone < ZONE_COUNT ? ZONE_NAMES[n.zone] : "BAD PIN");
        setAndNotify(s_alert, buf);
      } else if (n.state == ST_DISARMED) {
        setAndNotify(s_alert, "NO ALARM");
      }
    }

    // Status (also refreshed on every state change)
    AlarmSnapshot s;
    bool have = false;
    if (xSemaphoreTake(g_stateMutex, pdMS_TO_TICKS(10)) == pdTRUE) {
      s = g_snapshot;
      have = true;
      xSemaphoreGive(g_stateMutex);
    }
    if (have) {
      const char *st = s.state <= ST_ALARM ? STATE_SHORT[s.state] : "?";
      char cd[5] = "";
      if (s.countdown) snprintf(cd, sizeof(cd), " %u", s.countdown);
      snprintf(buf, sizeof(buf), "%s%s Z%d%d%d%d", st, cd,
               (s.zoneMask >> ZONE_DOOR) & 1, (s.zoneMask >> ZONE_BEAM) & 1,
               (s.zoneMask >> ZONE_PIR) & 1, (s.zoneMask >> ZONE_HEAT) & 1);
      setAndNotify(s_status, buf);
    }
    snprintf(buf, sizeof(buf), "T%.1f R%+.1f B%d", (float)g_tempC, (float)g_tempRate, (int)g_beamHitPct);
    setAndNotify(s_sensors, buf);

    // Latency from AlarmFSM queuing the event to the notifications being sent
    // (only when a phone is connected, otherwise nothing was actually sent).
    if (woken && g_bleConnected) latencyAdd(g_bleLatency, (uint32_t)(esp_timer_get_time() - n.tUs));
  }
}
