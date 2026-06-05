/**
 * RFID NTAG213 — Fill-First Mode v5
 * ====================================
 * การทำงาน:
 *   1. แตะบัตรใหม่ (ไม่มีข้อมูล) → แสดง UID บนหน้าจอ และส่ง event: scan_new_uid ไปเว็บ
 *   2. กรอกข้อมูลบนเว็บ แล้วกดบันทึก → เขียนลงบัตร (รวมเบอร์โทร 10 หลัก)
 *   3. แตะบัตรที่มีข้อมูลแล้ว → แสดงชื่อ+วันหมดอายุบนหน้าจอ (ไม่แสดงเบอร์โทร)
 *   4. กดปุ่มลบบนเว็บ → ส่ง erase_tag → แตะบัตร → ลบข้อมูลทั้งหมดในบัตรจริง
 *
 * NTAG213 Page Layout:
 *   Page 4-8  : Name   (5 pages × 4 bytes = 20 bytes)
 *   Page 9    : Expire YYMM (4 bytes)
 *   Page 10   : Magic 'RF' + DD (2 bytes)
 *   Page 11-13: Phone  (3 pages × 4 bytes = 12 bytes, เก็บ 10 หลัก + null)
 *
 * Serial Protocol:
 *   PC -> ESP32:
 *     {"cmd":"set_data","name":"Somchai J","expire":"2025-12-31","phone":"0812345678","uid":"AABBCCDD"}
 *     {"cmd":"set_data","name":"New Name","expire":"2026-01-01","phone":"0812345678","uid":"AABBCCDD","edit":true}
 *     {"cmd":"clear_data"}
 *     {"cmd":"erase_tag","uid":"AABBCCDD"}   ← ลบข้อมูลทั้งหมดในบัตร (รอแตะบัตร)
 *
 *   ESP32 -> PC:
 *     {"event":"ready"}
 *     {"event":"scan_new_uid","uid":"..."}
 *     {"event":"data_set","name":"...","expire":"...","phone":"...","uid":"..."}
 *     {"event":"write_ok","uid":"...","name":"...","expire":"...","phone":"..."}
 *     {"event":"write_fail","uid":"...","reason":"..."}
 *     {"event":"scan_data","uid":"...","name":"...","expire":"..."}
 *     {"event":"erase_ok","uid":"..."}
 *     {"event":"erase_fail","uid":"...","reason":"..."}
 */

#include <SPI.h>
#include <MFRC522.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <ArduinoJson.h>

// ==================== Hardware ====================
#define SS_PIN  5
#define RST_PIN 2

MFRC522 rfid(SS_PIN, RST_PIN);
LiquidCrystal_I2C lcd(0x27, 16, 2);

// ==================== Custom Characters ====================
byte iconCard[8]   = {0b01110, 0b11111, 0b10001, 0b11111, 0b11111, 0b10101, 0b11111, 0b00000};
byte iconClock[8]  = {0b00000, 0b01110, 0b10101, 0b10111, 0b10001, 0b01110, 0b00000, 0b00000};
byte iconCheck[8]  = {0b00000, 0b00001, 0b00011, 0b10110, 0b11100, 0b01000, 0b00000, 0b00000};
byte iconWarn[8]   = {0b00100, 0b01110, 0b01110, 0b11111, 0b11011, 0b11111, 0b00100, 0b00000};
byte iconWrite[8]  = {0b00000, 0b00111, 0b01101, 0b11010, 0b10100, 0b01000, 0b00000, 0b00000};
byte iconPerson[8] = {0b00100, 0b01110, 0b00100, 0b01110, 0b10101, 0b00100, 0b01010, 0b00000};

#define ICON_CARD   0
#define ICON_CLOCK  1
#define ICON_CHECK  2
#define ICON_WARN   3
#define ICON_WRITE  4
#define ICON_PERSON 5

// ==================== NTAG213 Page Layout ====================
#define PAGE_NAME_START   4
#define PAGE_NAME_COUNT   5   // pages 4-8
#define PAGE_EXPIRE       9   // YYMM
#define PAGE_MAGIC        10  // 'RF' + DD
#define PAGE_PHONE_START  11  // pages 11-13 (12 bytes, เก็บ 10 หลัก)
#define PAGE_PHONE_COUNT  3

// ==================== State ====================
bool   pendingDataReady = false;
bool   editMode         = false;
bool   eraseMode        = false;   // true = รอแตะบัตรเพื่อลบข้อมูล

char   pendingName[21]   = {0};
char   pendingExpire[11] = {0};
char   pendingPhone[12]  = {0};   // เบอร์โทร 10 หลัก + null
char   pendingUID[20]    = {0};

// ==================== LCD Helpers ====================
String padRight(String s, int len) {
  while ((int)s.length() < len) s += ' ';
  return s.substring(0, len);
}

void lcdShow(String line1, String line2 = "", int icon1 = -1, int icon2 = -1) {
  lcd.clear();
  lcd.setCursor(0, 0);
  if (icon1 >= 0) { lcd.write(icon1); lcd.print(" "); lcd.print(padRight(line1, 13)); }
  else lcd.print(padRight(line1, 16));
  if (line2.length() > 0) {
    lcd.setCursor(0, 1);
    if (icon2 >= 0) { lcd.write(icon2); lcd.print(" "); lcd.print(padRight(line2, 13)); }
    else lcd.print(padRight(line2, 16));
  }
}

void lcdSplash() {
  lcd.clear();
  lcd.setCursor(0, 0); lcd.print("  RFID MANAGER  ");
  lcd.setCursor(0, 1); lcd.print("   NTAG213 v5   ");
}

void updateIdleLCD() {
  if (eraseMode) {
    lcdShow("ERASE MODE", "SCAN TO ERASE", ICON_WARN);
    return;
  }
  if (pendingDataReady) {
    if (editMode) {
      lcdShow("EDIT MODE", String(pendingName), ICON_WRITE, ICON_PERSON);
    } else {
      lcdShow("READY TO WRITE", String(pendingName), ICON_WRITE, ICON_PERSON);
    }
  } else {
    lcdShow("SCAN RFID CARD", "Waiting...", ICON_CARD);
  }
}

// แสดงชื่อ + วันหมดอายุ (ไม่แสดงเบอร์โทร)
void lcdShowCardData(String name, String expire) {
  String nameDisplay = name;
  if (nameDisplay.length() > 13) nameDisplay = nameDisplay.substring(0, 13);
  String expDisplay = "";
  if (expire.length() >= 10) {
    String dd  = expire.substring(8, 10);
    String mm  = expire.substring(5, 7);
    int    yCE = expire.substring(0, 4).toInt();
    int    yBE = yCE + 543;
    String yyBE = String(yBE).substring(2);
    expDisplay = "EXP " + dd + "/" + mm + "/" + yyBE;
  } else {
    expDisplay = expire;
  }
  lcdShow(nameDisplay, expDisplay, ICON_PERSON, ICON_CLOCK);
}

void lcdShowNewUID(String uid) {
  String shortUID = uid.length() > 8 ? uid.substring(0, 8) : uid;
  lcdShow("NEW CARD FOUND", shortUID, ICON_CARD);
}

// ==================== UID ====================
String uidToString(MFRC522::Uid* uid) {
  String s = "";
  for (byte i = 0; i < uid->size; i++) {
    if (uid->uidByte[i] < 0x10) s += "0";
    s += String(uid->uidByte[i], HEX);
  }
  s.toUpperCase();
  return s;
}

// ==================== NTAG213 R/W ====================
bool readPage(byte page, byte* buf4) {
  byte tmp[18]; byte size = 18;
  MFRC522::StatusCode s = rfid.MIFARE_Read(page, tmp, &size);
  if (s != MFRC522::STATUS_OK) return false;
  memcpy(buf4, tmp, 4);
  return true;
}

bool writePage(byte page, byte* buf4) {
  MFRC522::StatusCode s = rfid.MIFARE_Ultralight_Write(page, buf4, 4);
  return (s == MFRC522::STATUS_OK);
}

bool tagHasData() {
  byte buf[4];
  if (!readPage(PAGE_MAGIC, buf)) return false;
  return (buf[0] == 'R' && buf[1] == 'F');
}

bool readData(String& name, String& expire) {
  // อ่านชื่อ
  char nameBuf[21] = {0};
  for (int p = 0; p < PAGE_NAME_COUNT; p++) {
    byte buf[4];
    if (!readPage(PAGE_NAME_START + p, buf)) return false;
    memcpy(&nameBuf[p * 4], buf, 4);
  }
  name = String(nameBuf); name.trim();

  // อ่านวันหมดอายุ
  byte expBuf[4], magicBuf[4];
  if (!readPage(PAGE_EXPIRE, expBuf)) return false;
  if (!readPage(PAGE_MAGIC,  magicBuf)) return false;
  char yymm[5] = {0}; memcpy(yymm, expBuf, 4);
  char dd[3] = {0};
  dd[0] = (char)magicBuf[2];
  dd[1] = (char)magicBuf[3];
  expire = "20";
  expire += String(yymm).substring(0, 2) + "-";
  expire += String(yymm).substring(2, 4) + "-";
  expire += String(dd);
  return true;
}

bool writeDataToTag(String name, String expire, String phone) {
  // เขียนชื่อ
  byte nameBuf[20] = {0};
  int len = min((int)name.length(), 20);
  for (int i = 0; i < len; i++) nameBuf[i] = (byte)name.charAt(i);
  for (int p = 0; p < PAGE_NAME_COUNT; p++) {
    byte buf[4] = {0};
    memcpy(buf, &nameBuf[p * 4], 4);
    if (!writePage(PAGE_NAME_START + p, buf)) return false;
    delay(5);
  }

  // เขียนวันหมดอายุ
  String e = expire; e.replace("-", "");
  if (e.length() >= 8) e = e.substring(2);
  while (e.length() < 6) e += "0";
  byte p9[4] = {(byte)e.charAt(0),(byte)e.charAt(1),(byte)e.charAt(2),(byte)e.charAt(3)};
  if (!writePage(PAGE_EXPIRE, p9)) return false;
  delay(5);
  byte p10[4] = {'R','F',(byte)e.charAt(4),(byte)e.charAt(5)};
  if (!writePage(PAGE_MAGIC, p10)) return false;
  delay(5);

  // เขียนเบอร์โทร (12 bytes, 3 pages)
  byte phoneBuf[12] = {0};
  int phoneLen = min((int)phone.length(), 10);
  for (int i = 0; i < phoneLen; i++) phoneBuf[i] = (byte)phone.charAt(i);
  for (int p = 0; p < PAGE_PHONE_COUNT; p++) {
    byte buf[4] = {0};
    memcpy(buf, &phoneBuf[p * 4], 4);
    if (!writePage(PAGE_PHONE_START + p, buf)) return false;
    delay(5);
  }

  return true;
}

// ลบข้อมูลทั้งหมดในบัตร (เขียน 0x00 ทับทุก page ที่ใช้งาน)
bool eraseTagData() {
  byte zero[4] = {0, 0, 0, 0};

  // ลบ name pages 4-8
  for (int p = PAGE_NAME_START; p < PAGE_NAME_START + PAGE_NAME_COUNT; p++) {
    if (!writePage(p, zero)) return false;
    delay(5);
  }
  // ลบ expire page 9
  if (!writePage(PAGE_EXPIRE, zero)) return false;
  delay(5);

  // ลบ magic page 10 (ลบออก ทำให้ tagHasData() = false)
  if (!writePage(PAGE_MAGIC, zero)) return false;
  delay(5);

  // ลบ phone pages 11-13
  for (int p = PAGE_PHONE_START; p < PAGE_PHONE_START + PAGE_PHONE_COUNT; p++) {
    if (!writePage(p, zero)) return false;
    delay(5);
  }

  return true;
}

// ==================== Handle Serial ====================
void handleSerial() {
  if (Serial.available() == 0) return;
  String incoming = Serial.readStringUntil('\n');
  incoming.trim();
  if (incoming.length() == 0) return;

  StaticJsonDocument<320> doc;
  if (deserializeJson(doc, incoming)) {
    Serial.println(F("{\"event\":\"error\",\"reason\":\"json_parse_fail\"}"));
    return;
  }

  const char* cmd = doc["cmd"] | "";

  // ─── set_data ───
  if (strcmp(cmd, "set_data") == 0) {
    const char* name   = doc["name"]   | "";
    const char* expire = doc["expire"] | "";
    const char* phone  = doc["phone"]  | "";
    const char* uid    = doc["uid"]    | "";
    bool        isEdit = doc["edit"]   | false;

    if (strlen(name) == 0 || strlen(expire) == 0) {
      Serial.println(F("{\"event\":\"error\",\"reason\":\"missing_fields\"}"));
      return;
    }
    strncpy(pendingName,   name,   20); pendingName[20]  = 0;
    strncpy(pendingExpire, expire, 10); pendingExpire[10] = 0;
    strncpy(pendingPhone,  phone,  10); pendingPhone[10]  = 0;
    strncpy(pendingUID,    uid,    19); pendingUID[19]    = 0;
    pendingDataReady = true;
    editMode         = isEdit;
    eraseMode        = false;

    StaticJsonDocument<256> resp;
    resp["event"]  = "data_set";
    resp["name"]   = pendingName;
    resp["expire"] = pendingExpire;
    resp["phone"]  = pendingPhone;
    resp["uid"]    = pendingUID;
    resp["edit"]   = editMode;
    char buf[256]; serializeJson(resp, buf);
    Serial.println(buf);

    if (editMode) {
      lcdShow("EDIT MODE", String(pendingName), ICON_WRITE, ICON_PERSON);
    } else {
      lcdShow("READY TO WRITE", String(pendingName), ICON_WRITE, ICON_PERSON);
    }
    return;
  }

  // ─── clear_data ───
  if (strcmp(cmd, "clear_data") == 0) {
    pendingDataReady = false;
    editMode         = false;
    eraseMode        = false;
    memset(pendingName,   0, sizeof(pendingName));
    memset(pendingExpire, 0, sizeof(pendingExpire));
    memset(pendingPhone,  0, sizeof(pendingPhone));
    memset(pendingUID,    0, sizeof(pendingUID));
    Serial.println(F("{\"event\":\"data_cleared\"}"));
    updateIdleLCD();
    return;
  }

  // ─── erase_tag ───
  if (strcmp(cmd, "erase_tag") == 0) {
    const char* uid = doc["uid"] | "";
    strncpy(pendingUID, uid, 19); pendingUID[19] = 0;
    pendingDataReady = false;
    editMode         = false;
    eraseMode        = true;

    Serial.println(F("{\"event\":\"erase_ready\",\"msg\":\"scan card to erase\"}"));
    lcdShow("ERASE MODE", "SCAN TO ERASE", ICON_WARN);
    return;
  }
}

// ==================== Setup ====================
void setup() {
  Serial.begin(115200);
  SPI.begin();
  rfid.PCD_Init();
  delay(100);

  lcd.init();
  lcd.backlight();
  lcd.createChar(ICON_CARD,   iconCard);
  lcd.createChar(ICON_CLOCK,  iconClock);
  lcd.createChar(ICON_CHECK,  iconCheck);
  lcd.createChar(ICON_WARN,   iconWarn);
  lcd.createChar(ICON_WRITE,  iconWrite);
  lcd.createChar(ICON_PERSON, iconPerson);

  lcdSplash();
  delay(2000);
  updateIdleLCD();
  Serial.println(F("{\"event\":\"ready\",\"msg\":\"NTAG213 v5\"}"));
}

// ==================== Loop ====================
void loop() {
  handleSerial();
  if (!rfid.PICC_IsNewCardPresent() || !rfid.PICC_ReadCardSerial()) return;

  String uid = uidToString(&rfid.uid);

  MFRC522::PICC_Type t = rfid.PICC_GetType(rfid.uid.sak);
  if (t != MFRC522::PICC_TYPE_MIFARE_UL) {
    String typeName = rfid.PICC_GetTypeName(t);
    lcdShow("WRONG CARD!", typeName.substring(0, 13), ICON_WARN);
    Serial.println("{\"event\":\"error\",\"uid\":\"" + uid +
                   "\",\"reason\":\"not_ntag\",\"type\":\"" + typeName + "\"}");
    rfid.PICC_HaltA();
    delay(2000);
    updateIdleLCD();
    return;
  }

  // ===== ERASE MODE =====
  if (eraseMode) {
    // ตรวจ UID ถ้ามีการระบุ
    if (strlen(pendingUID) > 0 && uid != String(pendingUID)) {
      lcdShow("WRONG CARD!", uid.substring(0, 13), ICON_WARN);
      Serial.println("{\"event\":\"error\",\"uid\":\"" + uid +
                     "\",\"reason\":\"uid_mismatch\",\"expected\":\"" + String(pendingUID) + "\"}");
      rfid.PICC_HaltA();
      delay(2000);
      updateIdleLCD();
      return;
    }

    lcdShow("ERASING...", uid.substring(0, 13), ICON_WARN);
    bool ok = eraseTagData();
    rfid.PICC_HaltA();
    rfid.PCD_StopCrypto1();

    if (ok) {
      lcd.clear();
      lcd.setCursor(0, 0); lcd.write(ICON_CHECK); lcd.print(" ERASE SUCCESS!");
      lcd.setCursor(0, 1); lcd.print(padRight("Card is blank", 16));
      Serial.println("{\"event\":\"erase_ok\",\"uid\":\"" + uid + "\"}");
    } else {
      lcdShow("ERASE FAILED!", "Try again...", ICON_WARN);
      Serial.println("{\"event\":\"erase_fail\",\"uid\":\"" + uid + "\",\"reason\":\"write_error\"}");
      delay(2000);
      updateIdleLCD();
      return;
    }

    // ออกจาก erase mode
    eraseMode = false;
    memset(pendingUID, 0, sizeof(pendingUID));

    delay(3000);
    updateIdleLCD();
    return;
  }

  bool hasData = tagHasData();

  // ===== EDIT MODE =====
  if (hasData && pendingDataReady && editMode) {
    if (strlen(pendingUID) > 0 && uid != String(pendingUID)) {
      lcdShow("WRONG CARD!", uid.substring(0, 13), ICON_WARN);
      Serial.println("{\"event\":\"error\",\"uid\":\"" + uid +
                     "\",\"reason\":\"uid_mismatch\",\"expected\":\"" + String(pendingUID) + "\"}");
      rfid.PICC_HaltA();
      delay(2000);
      updateIdleLCD();
      return;
    }

    lcdShow("UPDATING...", String(pendingName), ICON_WRITE, ICON_PERSON);
    Serial.println("{\"event\":\"scan_edit\",\"uid\":\"" + uid + "\"}");

    bool ok = writeDataToTag(String(pendingName), String(pendingExpire), String(pendingPhone));
    rfid.PICC_HaltA();
    rfid.PCD_StopCrypto1();

    if (ok) {
      lcd.clear();
      lcd.setCursor(0, 0); lcd.write(ICON_CHECK); lcd.print(" EDIT SUCCESS!");
      lcd.setCursor(0, 1); lcd.print(padRight(String(pendingName), 16));

      StaticJsonDocument<192> resp;
      resp["event"]  = "write_ok";
      resp["uid"]    = uid;
      resp["name"]   = pendingName;
      resp["expire"] = pendingExpire;
      resp["phone"]  = pendingPhone;
      resp["edit"]   = true;
      char buf[192]; serializeJson(resp, buf);
      Serial.println(buf);
    } else {
      lcdShow("EDIT FAILED!", "Try again...", ICON_WARN);
      Serial.println("{\"event\":\"write_fail\",\"uid\":\"" + uid + "\",\"reason\":\"write_error\"}");
      delay(2000);
      updateIdleLCD();
      return;
    }

    pendingDataReady = false; editMode = false;
    memset(pendingName,   0, sizeof(pendingName));
    memset(pendingExpire, 0, sizeof(pendingExpire));
    memset(pendingPhone,  0, sizeof(pendingPhone));
    memset(pendingUID,    0, sizeof(pendingUID));
    delay(3000);
    updateIdleLCD();
    return;
  }

  if (hasData) {
    // ===== READ DATA =====
    String name, expire;
    if (!readData(name, expire)) {
      lcdShow("READ ERROR!", "Try again...", ICON_WARN);
      Serial.println("{\"event\":\"error\",\"uid\":\"" + uid + "\",\"reason\":\"read_fail\"}");
      rfid.PICC_HaltA(); rfid.PCD_StopCrypto1();
      delay(2000);
      updateIdleLCD();
      return;
    }

    // แสดงชื่อ + วันหมดอายุ บน LCD (ไม่แสดงเบอร์โทร)
    lcdShowCardData(name, expire);

    StaticJsonDocument<256> doc;
    doc["event"]  = "scan_data";
    doc["uid"]    = uid;
    doc["name"]   = name;
    doc["expire"] = expire;
    // หมายเหตุ: ไม่ส่งเบอร์โทรในกรณีอ่านปกติ เบอร์โทรถูกอ่านจากหน่วยความจำเว็บ
    char buf[256]; serializeJson(doc, buf);
    Serial.println(buf);

    rfid.PICC_HaltA(); rfid.PCD_StopCrypto1();
    delay(4000);
    updateIdleLCD();

  } else {
    // ===== NEW CARD =====
    if (!pendingDataReady) {
      lcdShowNewUID(uid);
      Serial.println("{\"event\":\"scan_new_uid\",\"uid\":\"" + uid + "\"}");
      rfid.PICC_HaltA();
      delay(1000);
      return;
    }

    if (strlen(pendingUID) > 0 && uid != String(pendingUID)) {
      lcdShow("WRONG CARD!", uid.substring(0, 13), ICON_WARN);
      Serial.println("{\"event\":\"error\",\"uid\":\"" + uid +
                     "\",\"reason\":\"uid_mismatch\",\"expected\":\"" + String(pendingUID) + "\"}");
      rfid.PICC_HaltA();
      delay(2000);
      updateIdleLCD();
      return;
    }

    lcdShow("WRITING...", String(pendingName), ICON_WRITE, ICON_PERSON);
    Serial.println("{\"event\":\"scan_new\",\"uid\":\"" + uid + "\"}");

    bool ok = writeDataToTag(String(pendingName), String(pendingExpire), String(pendingPhone));
    rfid.PICC_HaltA();
    rfid.PCD_StopCrypto1();

    if (ok) {
      lcd.clear();
      lcd.setCursor(0, 0); lcd.write(ICON_CHECK); lcd.print(" WRITE SUCCESS!");
      lcd.setCursor(0, 1); lcd.print(padRight(String(pendingName), 16));

      StaticJsonDocument<192> resp;
      resp["event"]  = "write_ok";
      resp["uid"]    = uid;
      resp["name"]   = pendingName;
      resp["expire"] = pendingExpire;
      resp["phone"]  = pendingPhone;
      char buf[192]; serializeJson(resp, buf);
      Serial.println(buf);

      pendingDataReady = false; editMode = false;
      memset(pendingName,   0, sizeof(pendingName));
      memset(pendingExpire, 0, sizeof(pendingExpire));
      memset(pendingPhone,  0, sizeof(pendingPhone));
      memset(pendingUID,    0, sizeof(pendingUID));
      delay(3000);
    } else {
      lcdShow("WRITE FAILED!", "Try again...", ICON_WARN);
      Serial.println("{\"event\":\"write_fail\",\"uid\":\"" + uid + "\",\"reason\":\"write_error\"}");
      delay(2000);
    }

    updateIdleLCD();
  }
}
