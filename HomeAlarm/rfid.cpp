// =============================================================================
// rfid.cpp  -  RfidTask: RC522 card reader over SPI (core 1).
//
// Period  : 10 Hz poll (the RC522 has no interrupt line wired; 100 ms is fast
//           enough that a tap always lands in at least one poll).
// Debounce: the same UID is ignored for RFID_REPEAT_MS after it is read, so one
//           tap = one event even if the card rests on the reader.
// Sends   : AUTH_CARD_OK / AUTH_CARD_BAD with the UID on authQ (to AlarmFSM).
// Full queue: dropped and counted; the user simply taps again.
// =============================================================================
#include "shared.h"
#include <SPI.h>
#include <MFRC522.h>

static MFRC522 s_rfid(PIN_RFID_SS, PIN_RFID_RST);

static bool isAuthorized(const char *uid) {
  for (const char *ok : AUTHORIZED_UIDS)
    if (strcmp(uid, ok) == 0) return true;
  return false;
}

void rfidTask(void *) {
  SPI.begin(PIN_RFID_SCK, PIN_RFID_MISO, PIN_RFID_MOSI, PIN_RFID_SS);
  s_rfid.PCD_Init();
  byte ver = s_rfid.PCD_ReadRegister(MFRC522::VersionReg);
  if (ver == 0x00 || ver == 0xFF) logEvent("RFID NOT FOUND");
  else                            Serial.printf("RC522 firmware 0x%02X\n", ver);

  char     lastUid[13] = "";
  uint32_t lastMs = 0;
  TickType_t last = xTaskGetTickCount();

  for (;;) {
    xTaskDelayUntil(&last, pdMS_TO_TICKS(1000 / RFID_HZ));

    if (!s_rfid.PICC_IsNewCardPresent() || !s_rfid.PICC_ReadCardSerial()) continue;

    // UID -> uppercase hex string (max 10 bytes; we keep the first 6 = 12 chars)
    char uid[13];
    int len = min((int)s_rfid.uid.size, 6);
    for (int i = 0; i < len; i++) sprintf(&uid[i * 2], "%02X", s_rfid.uid.uidByte[i]);
    uid[len * 2] = '\0';
    s_rfid.PICC_HaltA();
    s_rfid.PCD_StopCrypto1();

    uint32_t now = millis();
    if (strcmp(uid, lastUid) == 0 && now - lastMs < RFID_REPEAT_MS) { lastMs = now; continue; }
    strcpy(lastUid, uid);
    lastMs = now;

    AuthMsg a;
    a.kind = isAuthorized(uid) ? AUTH_CARD_OK : AUTH_CARD_BAD;
    strlcpy(a.data, uid, sizeof(a.data));
    Serial.printf("RFID uid %s (%s)\n", uid, a.kind == AUTH_CARD_OK ? "authorized" : "unknown");
    queueSendCounted(authQ, &a, QI_AUTH);
  }
}
