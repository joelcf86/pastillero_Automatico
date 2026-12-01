// ============================================================
//  PASTILLERO AUTOMATICO PROGRAMABLE
//  Arduino Nano (ATmega328P) + OLED SSD1306 128x64 + RTC
// ------------------------------------------------------------
//  Pines:
//    D2 -> Boton DEC (-)
//    D3 -> Boton INC (+)
//    D4 -> Boton OK
//    D5 -> Buzzer
//    A4 -> SDA OLED/RTC
//    A5 -> SCL OLED/RTC
//
//  RTC: DS3231 por defecto. Para DS1307 cambiar RTC_TYPE a 0.
//  EEPROM: configuracion de 4 medicamentos + estado de alarmas.
//
//  Mejoras incluidas:
//    - Dias de la semana por medicamento.
//    - Ajuste completo de hora y fecha.
//    - Auto-repeticion al mantener +/-.
//    - Reloj cacheado (menos trafico I2C) e I2C a 400 kHz.
//    - Persistencia del ultimo aviso para no repetirlo tras reinicio.
//    - Estado propio para probar el buzzer.
//    - La alarma no pierde el contexto donde estabas.
//    - Reintento de RTC sin dejar el equipo bloqueado.
//    - Validacion de la configuracion cargada de EEPROM.
//    - Beep corto en cada pulsacion de boton.
// ============================================================

#include <Wire.h>
#include <U8g2lib.h>
#include <RTClib.h>
#include <EEPROM.h>

// ------------------------------------------------------------
// CONFIGURACION GENERAL
// ------------------------------------------------------------

#define RTC_TYPE 1        // 0 = DS1307, 1 = DS3231

#define BTN_DEC 2
#define BTN_INC 3
#define BTN_OK  4
#define BUZZER  5

#define NUM_MEDICAMENTOS 4
#define DEBOUNCE_TIME     35
#define LONG_PRESS_TIME   900

#define REPEAT_DELAY  600
#define REPEAT_PERIOD 120

#define EEPROM_MAGIC_V1 0xA521
#define EEPROM_MAGIC    0xA522

#define EEPROM_RUNTIME_ADDR  64
#define EEPROM_RUNTIME_MAGIC 0x5A5A

#define DEBUG 0
#define USE_WATCHDOG 0

#if DEBUG
  #define DBG_BEGIN()  Serial.begin(9600)
  #define DBG_PRINT(x) Serial.println(x)
#else
  #define DBG_BEGIN()
  #define DBG_PRINT(x)
#endif

#if USE_WATCHDOG
  #include <avr/wdt.h>
#endif

// Buffer por paginas: usa solo 128 bytes de SRAM.
U8G2_SSD1306_128X64_NONAME_1_HW_I2C display(
  U8G2_R0,
  U8X8_PIN_NONE
);

#if RTC_TYPE == 0
RTC_DS1307 rtc;
#else
RTC_DS3231 rtc;
#endif

// ------------------------------------------------------------
// ESTRUCTURAS
// ------------------------------------------------------------

// daysMask: bit 0=domingo, bit 1=lunes, ... bit 6=sabado.
struct Medicamento {
  byte enabled;
  byte hour;
  byte minute;
  byte daysMask;
};

struct Configuracion {
  uint16_t magic;
  Medicamento medicamentos[NUM_MEDICAMENTOS];
};

// Formato del firmware anterior (sin dias de la semana).
struct MedicamentoV1 {
  byte enabled;
  byte hour;
  byte minute;
};

struct ConfiguracionV1 {
  uint16_t magic;
  MedicamentoV1 medicamentos[NUM_MEDICAMENTOS];
};

// Estado de runtime persistido aparte para no tocar el layout de config.
struct RuntimeState {
  uint16_t magic;
  uint32_t lastFired[NUM_MEDICAMENTOS];
};

Configuracion config;
RuntimeState runtime;

// ------------------------------------------------------------
// ESTADOS
// ------------------------------------------------------------

enum class Estado : uint8_t {
  HOME,
  MENU,
  SET_HOUR,
  SET_MINUTE,
  SET_DAY,
  SET_MONTH,
  SET_YEAR,
  SELECT_MED,
  EDIT_MED_HOUR,
  EDIT_MED_MINUTE,
  EDIT_MED_ENABLE,
  EDIT_MED_DAYS,
  ALARM,
  BUZZER_TEST
};

Estado estado = Estado::HOME;
Estado estadoAnterior = Estado::HOME;

// ------------------------------------------------------------
// GLOBALES
// ------------------------------------------------------------

const char* menuItems[] = {
  "Ajustar reloj",
  "Medicamentos",
  "Probar buzzer",
  "Salir"
};
const byte MENU_ITEMS = 4;

byte menuIndex = 0;
byte medIndex = 0;
byte dayCursor = 0;

// Orden visual: lunes a domingo. RTClib usa domingo=0 ... sabado=6.
const char* dayLabels[7] = {"LU", "MA", "MI", "JU", "VI", "SA", "DO"};
const char  dayShort[7]  = {'L', 'M', 'X', 'J', 'V', 'S', 'D'};
const byte  dayRtcIndex[7] = {1, 2, 3, 4, 5, 6, 0};
const char* rtcDayLabels[7] = {"DO", "LU", "MA", "MI", "JU", "VI", "SA"};

byte tempHour = 0;
byte tempMinute = 0;
byte tempDay = 1;
byte tempMonth = 1;
uint16_t tempYear = 2026;

byte alarmMed = 0;

// ------------------------------------------------------------
// BOTONES
// ------------------------------------------------------------

const byte buttonPins[3] = {BTN_DEC, BTN_INC, BTN_OK};

bool lastReading[3] = {HIGH, HIGH, HIGH};
bool stableState[3] = {HIGH, HIGH, HIGH};
unsigned long debounceTimer[3] = {0, 0, 0};
unsigned long pressStart[3] = {0, 0, 0};
unsigned long nextRepeat[3] = {0, 0, 0};
bool repeating[3] = {false, false, false};

bool longSent = false;

bool evDec = false;
bool evInc = false;
bool evOk = false;
bool evLong = false;

// ------------------------------------------------------------
// RELOJ / BUZZER
// ------------------------------------------------------------

DateTime ahora;
bool rtcOK = false;

unsigned long lastClockRead = 0;
unsigned long lastRtcRetry = 0;
unsigned long lastDisplayUpdate = 0;

unsigned long buzzerTimer = 0;
bool buzzerState = false;

// ------------------------------------------------------------
// PROTOTIPOS
// ------------------------------------------------------------

void beepButton();
void stopBuzzer();
void updateBuzzer();
void saveConfig();
void saveRuntime();

// ------------------------------------------------------------
// UTILIDADES DE PANTALLA
// ------------------------------------------------------------

void printCenter(const char* text, int y) {
  int width = display.getStrWidth(text);
  int x = (128 - width) / 2;
  if (x < 0) x = 0;
  display.drawStr(x, y, text);
}

// Formateo manual: evita snprintf y ahorra ~1.5 KB de flash.
char* put2(char* p, byte v) {
  *p++ = '0' + (v / 10) % 10;
  *p++ = '0' + v % 10;
  return p;
}

char* put4(char* p, uint16_t v) {
  *p++ = '0' + (v / 1000) % 10;
  *p++ = '0' + (v / 100) % 10;
  *p++ = '0' + (v / 10) % 10;
  *p++ = '0' + v % 10;
  return p;
}

void formatTime(char* p, byte h, byte m) {
  p = put2(p, h);
  *p++ = ':';
  p = put2(p, m);
  *p = 0;
}

void formatTimeSec(char* p, byte h, byte m, byte s) {
  p = put2(p, h);
  *p++ = ':';
  p = put2(p, m);
  *p++ = ':';
  p = put2(p, s);
  *p = 0;
}

void formatDate(char* p, byte d, byte mo, uint16_t y) {
  p = put2(p, d);
  *p++ = '/';
  p = put2(p, mo);
  *p++ = '/';
  p = put4(p, y);
  *p = 0;
}

void showMessage(const char* line1, const char* line2) {
  display.firstPage();
  do {
    display.setFont(u8g2_font_6x10_tf);
    printCenter(line1, 27);
    printCenter(line2, 44);
  } while (display.nextPage());
}

// ------------------------------------------------------------
// EEPROM
// ------------------------------------------------------------

void eepromWriteBlock(int addr, const void* data, size_t len) {
  const byte* p = (const byte*)data;
  for (size_t i = 0; i < len; i++) {
    EEPROM.update(addr + (int)i, p[i]);
  }
}

void validateConfig() {
  for (byte i = 0; i < NUM_MEDICAMENTOS; i++) {
    Medicamento &m = config.medicamentos[i];
    if (m.hour > 23)   m.hour = 8;
    if (m.minute > 59) m.minute = 0;
    if (m.enabled > 1) m.enabled = 0;
    m.daysMask &= 0x7F;
  }
}

void saveConfig() {
  eepromWriteBlock(0, &config, sizeof(config));
}

void loadConfig() {
  uint16_t storedMagic;
  EEPROM.get(0, storedMagic);

  // Migrar del firmware anterior: activa todos los dias.
  if (storedMagic == EEPROM_MAGIC_V1) {
    ConfiguracionV1 oldConfig;
    EEPROM.get(0, oldConfig);

    config.magic = EEPROM_MAGIC;
    for (byte i = 0; i < NUM_MEDICAMENTOS; i++) {
      config.medicamentos[i].enabled  = oldConfig.medicamentos[i].enabled;
      config.medicamentos[i].hour     = oldConfig.medicamentos[i].hour;
      config.medicamentos[i].minute   = oldConfig.medicamentos[i].minute;
      config.medicamentos[i].daysMask = 0x7F;
    }
    validateConfig();
    saveConfig();
    return;
  }

  if (storedMagic == EEPROM_MAGIC) {
    EEPROM.get(0, config);
    validateConfig();
    return;
  }

  // Primera ejecucion o EEPROM desconocida.
  config.magic = EEPROM_MAGIC;
  for (byte i = 0; i < NUM_MEDICAMENTOS; i++) {
    config.medicamentos[i].enabled  = 0;
    config.medicamentos[i].hour     = 8;
    config.medicamentos[i].minute   = 0;
    config.medicamentos[i].daysMask = 0x7F;
  }
  saveConfig();
}

void saveRuntime() {
  eepromWriteBlock(EEPROM_RUNTIME_ADDR, &runtime, sizeof(runtime));
}

void loadRuntime() {
  EEPROM.get(EEPROM_RUNTIME_ADDR, runtime);

  if (runtime.magic != EEPROM_RUNTIME_MAGIC) {
    runtime.magic = EEPROM_RUNTIME_MAGIC;
    for (byte i = 0; i < NUM_MEDICAMENTOS; i++) {
      runtime.lastFired[i] = 0;
    }
    saveRuntime();
  }
}

// ------------------------------------------------------------
// RTC
// ------------------------------------------------------------

bool initRTC() {
  if (!rtc.begin()) {
    return false;
  }

#if RTC_TYPE == 0
  if (!rtc.isrunning()) {
    rtc.adjust(DateTime(F(__DATE__), F(__TIME__)));
  }
#else
  if (rtc.lostPower()) {
    rtc.adjust(DateTime(F(__DATE__), F(__TIME__)));
  }
#endif

  return true;
}

void serviceRTC() {
  if (rtcOK) return;

  unsigned long nowMs = millis();
  if (nowMs - lastRtcRetry < 3000) return;
  lastRtcRetry = nowMs;

  if (initRTC()) {
    rtcOK = true;
    ahora = rtc.now();
    lastClockRead = millis();
    estado = Estado::HOME;
    showMessage("RTC OK", "SISTEMA LISTO");
  }
}

void updateClock() {
  if (!rtcOK) return;

  unsigned long nowMs = millis();
  if (nowMs - lastClockRead < 200) return;

  lastClockRead = nowMs;
  ahora = rtc.now();
}

byte daysInMonth(byte m, uint16_t y) {
  if (m < 1 || m > 12) return 31;
  static const byte dm[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || (y % 400 == 0))) return 29;
  return dm[m - 1];
}

void applyClock() {
  byte d = tempDay;
  byte dim = daysInMonth(tempMonth, tempYear);
  if (d > dim) d = dim;

  rtc.adjust(DateTime(tempYear, tempMonth, d, tempHour, tempMinute, 0));
  ahora = rtc.now();
  lastClockRead = millis();
}

// ------------------------------------------------------------
// BOTONES
// ------------------------------------------------------------

void beepButton() {
  // No cortar la alarma ni la prueba de buzzer.
  if (estado == Estado::ALARM || estado == Estado::BUZZER_TEST) return;
  tone(BUZZER, 2500, 40);
}

void updateButtons() {
  evDec = false;
  evInc = false;
  evOk = false;
  evLong = false;

  unsigned long nowMs = millis();

  for (byte i = 0; i < 3; i++) {
    bool reading = digitalRead(buttonPins[i]);

    if (reading != lastReading[i]) {
      debounceTimer[i] = nowMs;
      lastReading[i] = reading;
    }

    if (nowMs - debounceTimer[i] > DEBOUNCE_TIME) {
      if (reading != stableState[i]) {
        stableState[i] = reading;

        if (stableState[i] == LOW) {
          pressStart[i] = nowMs;
          beepButton();

          if (i == 0) {
            evDec = true;
            repeating[0] = true;
            nextRepeat[0] = nowMs + REPEAT_DELAY;
          }
          if (i == 1) {
            evInc = true;
            repeating[1] = true;
            nextRepeat[1] = nowMs + REPEAT_DELAY;
          }
        } else {
          repeating[i] = false;

          if (i == 2) {
            if (!longSent) evOk = true;
            longSent = false;
          }
        }
      }
    }

    // Auto-repeticion solo para - y +.
    if (i != 2 && stableState[i] == LOW && repeating[i] &&
        nowMs >= nextRepeat[i]) {
      nextRepeat[i] = nowMs + REPEAT_PERIOD;
      if (i == 0) evDec = true;
      if (i == 1) evInc = true;
    }

    // Pulsacion larga del boton OK.
    if (i == 2 && stableState[i] == LOW && !longSent &&
        nowMs - pressStart[2] >= LONG_PRESS_TIME) {
      evLong = true;
      longSent = true;
    }
  }
}

// ------------------------------------------------------------
// BUZZER
// ------------------------------------------------------------

void stopBuzzer() {
  noTone(BUZZER);
  buzzerState = false;
}

void updateBuzzer() {
  if (millis() - buzzerTimer >= 350) {
    buzzerTimer = millis();
    buzzerState = !buzzerState;

    if (buzzerState) tone(BUZZER, 2200);
    else             noTone(BUZZER);
  }
}

// ------------------------------------------------------------
// ALARMAS
// ------------------------------------------------------------

uint32_t getDateKey(const DateTime& d) {
  return (uint32_t)d.year() * 10000UL
       + (uint32_t)d.month() * 100UL
       + d.day();
}

void checkAlarms() {
  if (!rtcOK) return;
  if (estado == Estado::ALARM || estado == Estado::BUZZER_TEST) return;

  uint32_t today = getDateKey(ahora);
  byte todayBit = (byte)(1U << ahora.dayOfTheWeek());

  for (byte i = 0; i < NUM_MEDICAMENTOS; i++) {
    Medicamento &m = config.medicamentos[i];

    if (!m.enabled) continue;
    if (!(m.daysMask & todayBit)) continue;
    if (ahora.hour() != m.hour || ahora.minute() != m.minute) continue;
    if (runtime.lastFired[i] == today) continue;

    runtime.lastFired[i] = today;
    saveRuntime();

    alarmMed = i;
    estadoAnterior = estado;
    estado = Estado::ALARM;

    buzzerTimer = millis();
    buzzerState = false;
    return;
  }
}

void acknowledgeAlarm() {
  stopBuzzer();

  if (estadoAnterior == Estado::BUZZER_TEST) {
    estado = Estado::MENU;
  } else {
    estado = estadoAnterior;
  }
}

// ------------------------------------------------------------
// INTERFAZ
// ------------------------------------------------------------

bool findNextAlarm(byte &medOut, DateTime &whenOut) {
  bool found = false;
  uint32_t best = 0;

  for (byte i = 0; i < NUM_MEDICAMENTOS; i++) {
    if (!config.medicamentos[i].enabled) continue;

    for (byte d = 0; d <= 7; d++) {
      DateTime cand(
        ahora.year(), ahora.month(), ahora.day(),
        config.medicamentos[i].hour,
        config.medicamentos[i].minute,
        0
      );
      cand = cand + TimeSpan((int32_t)d * 86400L);

      if (cand.unixtime() <= ahora.unixtime()) continue;

      byte bit = (byte)(1U << cand.dayOfTheWeek());
      if (!(config.medicamentos[i].daysMask & bit)) continue;

      if (!found || cand.unixtime() < best) {
        found = true;
        best = cand.unixtime();
        medOut = i;
        whenOut = cand;
      }
      break;
    }
  }
  return found;
}

void drawNextAlarm(int y) {
  byte nm = 0;
  DateTime nw;

  if (!findNextAlarm(nm, nw)) {
    printCenter("Sin recordatorios", y);
    return;
  }

  char buf[20];
  char* p = buf;
  *p++ = 'P'; *p++ = 'r'; *p++ = 'o'; *p++ = 'x'; *p++ = ' ';

  const char* dl = rtcDayLabels[nw.dayOfTheWeek()];
  *p++ = dl[0];
  *p++ = dl[1];
  *p++ = ' ';

  p = put2(p, nw.hour());
  *p++ = ':';
  p = put2(p, nw.minute());
  *p++ = ' ';
  *p++ = 'M';
  *p++ = '0' + (nm + 1);
  *p = 0;

  printCenter(buf, y);
}

void drawHome() {
  char buf[16];

  display.firstPage();
  do {
    display.setFont(u8g2_font_6x10_tf);
    printCenter("PASTILLERO", 9);
    display.drawHLine(0, 11, 128);

    formatTimeSec(buf, ahora.hour(), ahora.minute(), ahora.second());
    display.setFont(u8g2_font_helvB18_tf);
    printCenter(buf, 30);

    formatDate(buf, ahora.day(), ahora.month(), ahora.year());
    display.setFont(u8g2_font_6x10_tf);
    printCenter(buf, 44);

    display.setFont(u8g2_font_5x8_tf);
    drawNextAlarm(54);
    printCenter("Mant. OK: Menu", 63);
  } while (display.nextPage());
}

void drawMenu() {
  display.firstPage();
  do {
    display.setFont(u8g2_font_6x10_tf);
    display.drawStr(0, 9, "MENU PRINCIPAL");
    display.drawHLine(0, 11, 128);

    for (byte i = 0; i < MENU_ITEMS; i++) {
      int y = 22 + i * 10;
      if (i == menuIndex) display.drawStr(0, y, ">");
      display.drawStr(10, y, menuItems[i]);
    }

    display.setFont(u8g2_font_5x8_tf);
    display.drawStr(0, 63, "-/+ Mover  OK Entrar");
  } while (display.nextPage());
}

void drawTimeEdit(const char* title) {
  char buf[8];
  formatTime(buf, tempHour, tempMinute);

  display.firstPage();
  do {
    display.setFont(u8g2_font_6x10_tf);
    display.drawStr(0, 9, title);
    display.drawHLine(0, 11, 128);

    display.setFont(u8g2_font_helvB18_tf);
    printCenter(buf, 40);

    display.setFont(u8g2_font_5x8_tf);
    display.drawStr(0, 63, "OK: Siguiente  Larga: Salir");
  } while (display.nextPage());
}

void drawDateEdit(const char* title) {
  char buf[12];
  formatDate(buf, tempDay, tempMonth, tempYear);

  display.firstPage();
  do {
    display.setFont(u8g2_font_6x10_tf);
    display.drawStr(0, 9, title);
    display.drawHLine(0, 11, 128);

    display.setFont(u8g2_font_helvB18_tf);
    printCenter(buf, 40);

    display.setFont(u8g2_font_5x8_tf);
    display.drawStr(0, 63, "OK: Siguiente  Larga: Salir");
  } while (display.nextPage());
}

void drawSelectMed() {
  Medicamento &m = config.medicamentos[medIndex];

  char title[8];
  title[0] = 'M'; title[1] = 'E'; title[2] = 'D'; title[3] = ' ';
  title[4] = '0' + (medIndex + 1);
  title[5] = 0;

  char info[16];
  char* ip = info;
  ip = put2(ip, m.hour);
  *ip++ = ':';
  ip = put2(ip, m.minute);
  *ip++ = ' '; *ip++ = ' ';
  if (m.enabled) { *ip++ = 'O'; *ip++ = 'N'; }
  else           { *ip++ = 'O'; *ip++ = 'F'; *ip++ = 'F'; }
  *ip = 0;

  char days[15];
  byte p = 0;
  for (byte i = 0; i < 7; i++) {
    byte bit = (byte)(1U << dayRtcIndex[i]);
    days[p++] = (m.daysMask & bit) ? dayShort[i] : '-';
    if (i < 6) days[p++] = ' ';
  }
  days[p] = 0;

  display.firstPage();
  do {
    display.setFont(u8g2_font_6x10_tf);
    display.drawStr(0, 9, "MEDICAMENTOS");
    display.drawHLine(0, 11, 128);

    display.setFont(u8g2_font_helvB18_tf);
    printCenter(title, 32);

    display.setFont(u8g2_font_6x10_tf);
    printCenter(info, 46);

    display.setFont(u8g2_font_5x8_tf);
    printCenter(days, 55);
    display.drawStr(0, 63, "-/+ Elegir  OK Editar");
  } while (display.nextPage());
}

void drawMedConfig() {
  Medicamento &m = config.medicamentos[medIndex];

  display.firstPage();
  do {
    display.setFont(u8g2_font_6x10_tf);
    display.setCursor(0, 9);
    display.print("MED ");
    display.print(medIndex + 1);

    if (estado == Estado::EDIT_MED_HOUR)        display.print(" - HORA");
    else if (estado == Estado::EDIT_MED_MINUTE) display.print(" - MINUTO");
    else                                        display.print(" - RECORDATORIO");

    display.drawHLine(0, 11, 128);

    if (estado == Estado::EDIT_MED_ENABLE) {
      display.setFont(u8g2_font_helvB18_tf);
      printCenter(m.enabled ? "ON" : "OFF", 38);

      display.setFont(u8g2_font_5x8_tf);
      display.drawStr(0, 63, "+ ON   - OFF   OK: Dias");
    } else {
      char buf[8];
      formatTime(buf, tempHour, tempMinute);

      display.setFont(u8g2_font_helvB18_tf);
      printCenter(buf, 40);

      display.setFont(u8g2_font_5x8_tf);
      display.drawStr(0, 63, "OK: Siguiente  Larga: Salir");
    }
  } while (display.nextPage());
}

void drawMedDays() {
  Medicamento &m = config.medicamentos[medIndex];

  display.firstPage();
  do {
    display.setFont(u8g2_font_6x10_tf);
    display.setCursor(0, 9);
    display.print("MED ");
    display.print(medIndex + 1);
    display.print(" - DIAS");
    display.drawHLine(0, 11, 128);

    for (byte i = 0; i < 7; i++) {
      byte x = 2 + (i * 18);
      byte bit = (byte)(1U << dayRtcIndex[i]);

      if (i == dayCursor) display.drawFrame(x, 18, 17, 28);

      display.setFont(u8g2_font_5x8_tf);
      display.drawStr(x + 3, 30, dayLabels[i]);
      display.drawStr(x + 5, 42, (m.daysMask & bit) ? "X" : "-");
    }

    display.setFont(u8g2_font_5x8_tf);
    display.drawStr(0, 62, "OK=Cambiar  Larga=Guardar");
  } while (display.nextPage());
}

void drawAlarm() {
  Medicamento &m = config.medicamentos[alarmMed];
  char buf[12];

  display.firstPage();
  do {
    display.setFont(u8g2_font_helvB18_tf);
    printCenter("ALARMA!", 22);

    display.setFont(u8g2_font_6x10_tf);
    display.setCursor(10, 38);
    display.print("MEDICAMENTO ");
    display.print(alarmMed + 1);

    char* p = buf;
    *p++ = 'H'; *p++ = 'o'; *p++ = 'r'; *p++ = 'a'; *p++ = ' ';
    p = put2(p, m.hour);
    *p++ = ':';
    p = put2(p, m.minute);
    *p = 0;
    printCenter(buf, 50);

    display.setFont(u8g2_font_5x8_tf);
    printCenter("OK: Confirmar aviso", 61);
  } while (display.nextPage());
}

void drawBuzzerTest() {
  display.firstPage();
  do {
    display.setFont(u8g2_font_6x10_tf);
    display.drawStr(0, 9, "PRUEBA BUZZER");
    display.drawHLine(0, 11, 128);

    display.setFont(u8g2_font_helvB18_tf);
    printCenter("BEEP!", 38);

    display.setFont(u8g2_font_5x8_tf);
    printCenter("OK: Detener", 61);
  } while (display.nextPage());
}

void drawRtcError() {
  display.firstPage();
  do {
    display.setFont(u8g2_font_6x10_tf);
    printCenter("ERROR DE RTC", 25);
    printCenter("Revisa el modulo", 40);

    display.setFont(u8g2_font_5x8_tf);
    printCenter("Reintentando...", 57);
  } while (display.nextPage());
}

// ------------------------------------------------------------
// LOGICA
// ------------------------------------------------------------

void handleMenu() {
  if (evDec) menuIndex = (menuIndex + MENU_ITEMS - 1) % MENU_ITEMS;
  if (evInc) menuIndex = (menuIndex + 1) % MENU_ITEMS;

  if (!evOk) return;

  switch (menuIndex) {
    case 0:
      tempHour   = ahora.hour();
      tempMinute = ahora.minute();
      tempDay    = ahora.day();
      tempMonth  = ahora.month();
      tempYear   = ahora.year();
      estado = Estado::SET_HOUR;
      break;

    case 1:
      medIndex = 0;
      estado = Estado::SELECT_MED;
      break;

    case 2:
      estado = Estado::BUZZER_TEST;
      buzzerTimer = millis();
      buzzerState = false;
      break;

    case 3:
      estado = Estado::HOME;
      break;
  }
}

void handleState() {
  if (!rtcOK) return;

  if (estado == Estado::ALARM) {
    updateBuzzer();
    if (evOk || evLong) acknowledgeAlarm();
    return;
  }

  if (estado == Estado::BUZZER_TEST) {
    updateBuzzer();
    if (evOk || evLong) {
      stopBuzzer();
      estado = Estado::MENU;
    }
    return;
  }

  if (evLong) {
    switch (estado) {
      case Estado::HOME:
        estado = Estado::MENU;
        break;

      case Estado::MENU:
        estado = Estado::HOME;
        break;

      case Estado::SET_HOUR:
      case Estado::SET_MINUTE:
      case Estado::SET_DAY:
      case Estado::SET_MONTH:
      case Estado::SET_YEAR:
        estado = Estado::MENU;   // cancelar ajuste
        break;

      case Estado::SELECT_MED:
        estado = Estado::MENU;
        break;

      case Estado::EDIT_MED_HOUR:
      case Estado::EDIT_MED_MINUTE:
      case Estado::EDIT_MED_ENABLE:
      case Estado::EDIT_MED_DAYS:
        saveConfig();
        estado = Estado::SELECT_MED;
        break;

      default:
        estado = Estado::HOME;
        break;
    }
    return;
  }

  switch (estado) {
    case Estado::HOME:
      break;

    case Estado::MENU:
      handleMenu();
      break;

    case Estado::SET_HOUR:
      if (evDec) tempHour = (tempHour + 23) % 24;
      if (evInc) tempHour = (tempHour + 1) % 24;
      if (evOk)  estado = Estado::SET_MINUTE;
      break;

    case Estado::SET_MINUTE:
      if (evDec) tempMinute = (tempMinute + 59) % 60;
      if (evInc) tempMinute = (tempMinute + 1) % 60;
      if (evOk)  estado = Estado::SET_DAY;
      break;

    case Estado::SET_DAY: {
      byte dim = daysInMonth(tempMonth, tempYear);
      if (evDec) tempDay = (tempDay > 1) ? tempDay - 1 : dim;
      if (evInc) tempDay = (tempDay < dim) ? tempDay + 1 : 1;
      if (evOk)  estado = Estado::SET_MONTH;
      break;
    }

    case Estado::SET_MONTH:
      if (evDec) tempMonth = (tempMonth > 1) ? tempMonth - 1 : 12;
      if (evInc) tempMonth = (tempMonth < 12) ? tempMonth + 1 : 1;
      if (tempDay > daysInMonth(tempMonth, tempYear))
        tempDay = daysInMonth(tempMonth, tempYear);
      if (evOk) estado = Estado::SET_YEAR;
      break;

    case Estado::SET_YEAR:
      if (evDec) tempYear = (tempYear > 2000) ? tempYear - 1 : 2099;
      if (evInc) tempYear = (tempYear < 2099) ? tempYear + 1 : 2000;
      if (tempDay > daysInMonth(tempMonth, tempYear))
        tempDay = daysInMonth(tempMonth, tempYear);
      if (evOk) {
        applyClock();
        estado = Estado::MENU;
      }
      break;

    case Estado::SELECT_MED:
      if (evDec) medIndex = (medIndex + NUM_MEDICAMENTOS - 1) % NUM_MEDICAMENTOS;
      if (evInc) medIndex = (medIndex + 1) % NUM_MEDICAMENTOS;
      if (evOk) {
        tempHour   = config.medicamentos[medIndex].hour;
        tempMinute = config.medicamentos[medIndex].minute;
        estado = Estado::EDIT_MED_HOUR;
      }
      break;

    case Estado::EDIT_MED_HOUR:
      if (evDec) tempHour = (tempHour + 23) % 24;
      if (evInc) tempHour = (tempHour + 1) % 24;
      if (evOk)  estado = Estado::EDIT_MED_MINUTE;
      break;

    case Estado::EDIT_MED_MINUTE:
      if (evDec) tempMinute = (tempMinute + 59) % 60;
      if (evInc) tempMinute = (tempMinute + 1) % 60;
      if (evOk) {
        config.medicamentos[medIndex].hour   = tempHour;
        config.medicamentos[medIndex].minute = tempMinute;
        estado = Estado::EDIT_MED_ENABLE;
      }
      break;

    case Estado::EDIT_MED_ENABLE:
      if (evInc) config.medicamentos[medIndex].enabled = 1;
      if (evDec) config.medicamentos[medIndex].enabled = 0;
      if (evOk) {
        dayCursor = 0;
        estado = Estado::EDIT_MED_DAYS;
      }
      break;

    case Estado::EDIT_MED_DAYS:
      if (evDec) dayCursor = (dayCursor + 6) % 7;
      if (evInc) dayCursor = (dayCursor + 1) % 7;
      if (evOk) {
        byte bit = (byte)(1U << dayRtcIndex[dayCursor]);
        config.medicamentos[medIndex].daysMask ^= bit;
      }
      break;

    default:
      estado = Estado::HOME;
      break;
  }
}

void updateDisplay() {
  if (millis() - lastDisplayUpdate < 120) return;
  lastDisplayUpdate = millis();

  if (!rtcOK) {
    drawRtcError();
    return;
  }

  switch (estado) {
    case Estado::HOME:            drawHome();      break;
    case Estado::MENU:            drawMenu();      break;
    case Estado::SET_HOUR:        drawTimeEdit("AJUSTAR HORA");   break;
    case Estado::SET_MINUTE:      drawTimeEdit("AJUSTAR MINUTO"); break;
    case Estado::SET_DAY:         drawDateEdit("AJUSTAR DIA");    break;
    case Estado::SET_MONTH:       drawDateEdit("AJUSTAR MES");    break;
    case Estado::SET_YEAR:        drawDateEdit("AJUSTAR ANIO");   break;
    case Estado::SELECT_MED:      drawSelectMed(); break;
    case Estado::EDIT_MED_HOUR:
    case Estado::EDIT_MED_MINUTE:
    case Estado::EDIT_MED_ENABLE: drawMedConfig(); break;
    case Estado::EDIT_MED_DAYS:   drawMedDays();   break;
    case Estado::ALARM:           drawAlarm();     break;
    case Estado::BUZZER_TEST:     drawBuzzerTest(); break;
  }
}

// ------------------------------------------------------------
// SETUP
// ------------------------------------------------------------

void setup() {
  DBG_BEGIN();
  DBG_PRINT(F("=== INICIO ==="));

  Wire.begin();
  Wire.setClock(400000);   // Bajar a 100000 si el modulo I2C es inestable.

  pinMode(BTN_DEC, INPUT_PULLUP);
  pinMode(BTN_INC, INPUT_PULLUP);
  pinMode(BTN_OK,  INPUT_PULLUP);
  pinMode(BUZZER, OUTPUT);
  noTone(BUZZER);

  display.begin();
  display.setContrast(180);
  showMessage("PASTILLERO", "INICIANDO...");

  loadConfig();
  loadRuntime();

  rtcOK = initRTC();
  if (rtcOK) {
    ahora = rtc.now();
    showMessage("PASTILLERO", "SISTEMA LISTO");
  } else {
    showMessage("ERROR RTC", "REINTENTANDO...");
  }

  delay(600);   // Solo en el arranque, para que se vea el mensaje.

  estado = Estado::HOME;
  lastClockRead = millis();
  lastRtcRetry  = millis();
  lastDisplayUpdate = 0;

#if USE_WATCHDOG
  wdt_enable(WDTO_8S);
#endif

  DBG_PRINT(F("SISTEMA OPERATIVO"));
}

// ------------------------------------------------------------
// LOOP
// ------------------------------------------------------------

void loop() {
#if USE_WATCHDOG
  wdt_reset();
#endif

  if (!rtcOK) {
    stopBuzzer();
    serviceRTC();
    if (!rtcOK) updateDisplay();
    return;
  }

  updateClock();
  updateButtons();
  checkAlarms();
  handleState();
  updateDisplay();
}
