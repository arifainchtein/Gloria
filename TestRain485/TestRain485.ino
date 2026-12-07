// TestRain485: find and read an RS485 rain sensor (9600 8N1) through the Gloria shield and a Clipsall RS485 board.
//
// Wiring (Gloria sensor terminals, through the shield's 2N7002 level shifters):
//   J3 pin 2 / GPIO33 (JP5 closed) <- Clipsall J2 RX   (Clipsall R2 replaced by 0 ohm, R3 removed)
//   J6 pin 2 / GPIO32 (JP1 closed) -> Clipsall J2 TX
//   J3 pin 1 / GPIO18 (JP6 closed) -> Clipsall J2 DE   (Clipsall R1 changed to 100k)
//   J6 pin 1 / GPIO23 is the flow meter in Gloria.ino; unused here. Same pins as Gloria.ino RS485_*_PIN (2026-11-22).
//   Clipsall J5 5 V and GND from Gloria J7. Sensor A/B to Clipsall J4. Sensor power: check its label (often 10-30 V).
//
// Uses no I2C, so it runs even with the Gloria ADS1115s still fitted.
//
// What it does:
//   1. Listens for 3 s: some "RS485" sensors send data on their own instead of answering Modbus queries.
//   2. Scans Modbus addresses 1-10 and 255 with function 03 and 04, register 0.
//   3. Every 2 s reads registers 0-7 from the sensor it found (function 03, or 04 if only that answered), and prints them raw.
//      Pour a little water on the sensor and watch which register changes.
//
// Serial commands (115200, newline): Scan | Listen | Read#ADDR#REG#COUNT[#FN] | Write#ADDR#REG#VALUE | Poll#on | Poll#off | Baud#4800 (or 2400/9600/19200)
// Works for any Modbus RTU sensor, e.g. a multi-value soil sensor: Scan, then Read#1#0#8 and watch the values.

#include <Arduino.h>

#define RS485_RX_PIN 33
#define RS485_TX_PIN 32
#define RS485_DE_PIN 18   // HIGH = transmit. The Clipsall MAX485 has ~RE tied to GND, so it also hears its own transmission (echo).
#define RS485_BAUD_DEFAULT 9600  // the rain sensor; many soil sensors are 4800 - see the Baud command
uint32_t rs485Baud = RS485_BAUD_DEFAULT;

#define WATCHDOG_WAKE 25  // Valentino TPL5010: pet it so the board does not reset if JP1 is fitted
#define WATCHDOG_DONE 26

#define POLL_MS 2000
#define REPLY_TIMEOUT_MS 300
#define FRAME_GAP_MS 10   // 3.5 characters is about 4 ms at 9600 baud, 8 ms at 4800

HardwareSerial rs485(2);
volatile bool watchdogWake = false;
uint8_t sensorAddr = 0;   // 0 = not found yet
uint8_t sensorFn = 3;
bool polling = true;
uint32_t lastPollMs = 0;
String commandBuffer;

void IRAM_ATTR onWatchdogWake() { watchdogWake = true; }

void petWatchdog() {
  digitalWrite(WATCHDOG_DONE, HIGH);
  delayMicroseconds(100);
  digitalWrite(WATCHDOG_DONE, LOW);
}

void serviceWatchdog() {
  if (!watchdogWake) return;
  watchdogWake = false;
  petWatchdog();
}

uint16_t modbusCrc(const uint8_t* data, size_t len) {
  uint16_t crc = 0xFFFF;
  for (size_t i = 0; i < len; i++) {
    crc ^= data[i];
    for (uint8_t b = 0; b < 8; b++) crc = (crc & 1) ? (crc >> 1) ^ 0xA001 : crc >> 1;
  }
  return crc;
}

void printHex(const char* label, const uint8_t* data, size_t len) {
  Serial.print(label);
  for (size_t i = 0; i < len; i++) Serial.printf(" %02X", data[i]);
  Serial.println();
}

// Reads bytes until the line is quiet for FRAME_GAP_MS, or timeoutMs passes with nothing at all.
size_t readFrame(uint8_t* buf, size_t maxLen, uint32_t timeoutMs) {
  size_t n = 0;
  uint32_t start = millis(), lastByte = 0;
  while (true) {
    serviceWatchdog();
    if (rs485.available()) {
      uint8_t c = rs485.read();
      if (n < maxLen) buf[n++] = c;
      lastByte = millis();
    } else if (n > 0 && millis() - lastByte >= FRAME_GAP_MS) {
      return n;
    } else if (n == 0 && millis() - start >= timeoutMs) {
      return 0;
    }
  }
}

void sendFrame(const uint8_t* data, size_t len) {
  while (rs485.available()) rs485.read();
  digitalWrite(RS485_DE_PIN, HIGH);
  delayMicroseconds(100);
  rs485.write(data, len);
  rs485.flush();            // waits until the last stop bit has left
  delayMicroseconds(200);
  digitalWrite(RS485_DE_PIN, LOW);
}

// Sends a Modbus read (function 03 holding or 04 input registers). Returns the number of registers read, or -1.
// The receiver is always enabled, so the request comes back as an echo first; it is stripped here.
int modbusRead(uint8_t addr, uint8_t fn, uint16_t reg, uint16_t count, uint16_t* out, bool verbose) {
  uint8_t req[8] = {addr, fn, (uint8_t)(reg >> 8), (uint8_t)reg, (uint8_t)(count >> 8), (uint8_t)count, 0, 0};
  uint16_t crc = modbusCrc(req, 6);
  req[6] = crc & 0xFF;
  req[7] = crc >> 8;
  sendFrame(req, sizeof(req));
  if (verbose) printHex("  sent    ", req, sizeof(req));

  uint8_t buf[260];
  size_t n = readFrame(buf, sizeof(buf), REPLY_TIMEOUT_MS);
  size_t offset = 0;
  if (n >= 8 && memcmp(buf, req, 8) == 0) {   // echo of our own request
    offset = 8;
    if (n == 8) {                               // the reply may come after a gap
      n = readFrame(buf + 8, sizeof(buf) - 8, REPLY_TIMEOUT_MS);
      n = n ? n + 8 : 8;
    }
  }
  uint8_t* r = buf + offset;
  size_t rn = n - offset;
  if (verbose) {
    if (offset == 0 && n > 0) Serial.println("  (no echo: check the Clipsall RX path)");
    if (rn) printHex("  received", r, rn);
    else Serial.println("  no reply");
  }
  if (rn < 5) return -1;
  if (modbusCrc(r, rn - 2) != (uint16_t)(r[rn - 2] | (r[rn - 1] << 8))) {
    if (verbose) Serial.println("  bad CRC");
    return -1;
  }
  if (r[0] != addr && addr != 255) return -1;
  if (r[1] & 0x80) {
    if (verbose) Serial.printf("  Modbus exception code %u\n", r[2]);
    return -1;
  }
  if (r[1] != fn) return -1;
  uint8_t bytes = r[2];
  if (rn < (size_t)(3 + bytes + 2)) return -1;
  int regs = bytes / 2;
  for (int i = 0; i < regs && i < count; i++) out[i] = (r[3 + 2 * i] << 8) | r[4 + 2 * i];
  if (addr == 255) sensorAddr = r[0];   // a sensor answering the 255 "any address" query tells us its real address
  return regs;
}

// Sends a Modbus write single register (function 06). The reply is an echo of the request, so the
// Clipsall's own echo comes first and the device's reply second. Returns true if the device confirmed.
bool modbusWrite(uint8_t addr, uint16_t reg, uint16_t value) {
  uint8_t req[8] = {addr, 6, (uint8_t)(reg >> 8), (uint8_t)reg, (uint8_t)(value >> 8), (uint8_t)value, 0, 0};
  uint16_t crc = modbusCrc(req, 6);
  req[6] = crc & 0xFF;
  req[7] = crc >> 8;
  sendFrame(req, sizeof(req));
  printHex("  sent    ", req, sizeof(req));

  uint8_t buf[64];
  size_t n = readFrame(buf, sizeof(buf), REPLY_TIMEOUT_MS);
  size_t offset = 0;
  if (n >= 8 && memcmp(buf, req, 8) == 0) {   // echo of our own request
    offset = 8;
    if (n == 8) {
      n = readFrame(buf + 8, sizeof(buf) - 8, REPLY_TIMEOUT_MS);
      n = n ? n + 8 : 8;
    }
  } else if (n > 0) {
    Serial.println("  (no echo: check the Clipsall RX path)");
  }
  uint8_t* r = buf + offset;
  size_t rn = n - offset;
  if (rn == 0) { Serial.println("  no reply"); return false; }
  printHex("  received", r, rn);
  if (rn < 5 || modbusCrc(r, rn - 2) != (uint16_t)(r[rn - 2] | (r[rn - 1] << 8))) { Serial.println("  bad CRC"); return false; }
  if (r[1] & 0x80) { Serial.printf("  Modbus exception code %u (1 bad function, 2 bad register, 3 bad value)\n", r[2]); return false; }
  if (rn == 8 && memcmp(r, req, 6) == 0) { Serial.println("  OK - written"); return true; }
  Serial.println("  unexpected reply");
  return false;
}

void listen(uint32_t ms) {
  Serial.printf("Listening %lu ms for data the sensor sends on its own...\n", (unsigned long)ms);
  uint32_t start = millis();
  uint8_t buf[128];
  bool any = false;
  while (millis() - start < ms) {
    size_t n = readFrame(buf, sizeof(buf), 50);
    if (n) {
      any = true;
      printHex("  heard", buf, n);
      bool ascii = true;
      for (size_t i = 0; i < n; i++) if (buf[i] != '\r' && buf[i] != '\n' && (buf[i] < 32 || buf[i] > 126)) ascii = false;
      if (ascii) Serial.printf("  as text: %.*s\n", (int)n, (const char*)buf);
    }
  }
  if (!any) Serial.println("  nothing (normal for a Modbus sensor: it only talks when asked)");
}

void scan() {
  Serial.printf("Scanning Modbus addresses 1-16 and 255 at %lu baud, functions 03 and 04, register 0 ...\n", (unsigned long)rs485Baud);
  const uint8_t addrs[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 255};
  for (uint8_t fn = 3; fn <= 4; fn++) {
    for (uint8_t a : addrs) {
      uint16_t v;
      if (modbusRead(a, fn, 0, 1, &v, false) > 0) {
        if (a != 255) sensorAddr = a;
        sensorFn = fn;
        Serial.printf("  FOUND: address %u answers function %02u, register 0 = %u (0x%04X)\n", sensorAddr, fn, v, v);
        return;
      }
      serviceWatchdog();
    }
  }
  Serial.println("  no sensor answered. Check: baud rate (Baud#4800 for many soil sensors), sensor power, A/B (try swapping),");
  Serial.println("  the Clipsall R2/R3/R1 changes, jumpers JP6/JP1/JP2.");
  Serial.println("  Detail of one request to address 1:");
  uint16_t v;
  modbusRead(1, 3, 0, 1, &v, true);
}

void poll() {
  uint16_t regs[8];
  int n = modbusRead(sensorAddr, sensorFn, 0, 8, regs, false);
  if (n <= 0) {   // some sensors refuse a block read; read registers one by one
    Serial.printf("addr %u fn %02u:", sensorAddr, sensorFn);
    for (uint16_t r = 0; r < 8; r++) {
      uint16_t v;
      if (modbusRead(sensorAddr, sensorFn, r, 1, &v, false) > 0) Serial.printf("  r%u=%u", r, v);
      else Serial.printf("  r%u=--", r);
    }
    Serial.println();
    return;
  }
  Serial.printf("addr %u fn %02u:", sensorAddr, sensorFn);
  for (int i = 0; i < n; i++) Serial.printf("  r%d=%u", i, regs[i]);
  Serial.println();
}

void handleCommand(String cmd) {
  cmd.trim();
  if (cmd.startsWith("Baud#")) {
    uint32_t b = cmd.substring(5).toInt();
    if (b == 2400 || b == 4800 || b == 9600 || b == 19200) {
      rs485Baud = b;
      rs485.updateBaudRate(rs485Baud);
      sensorAddr = 0;
      Serial.printf("RS485 now %lu baud 8N1 - send Scan\n", (unsigned long)rs485Baud);
    } else Serial.println("Baud#2400, Baud#4800, Baud#9600 or Baud#19200");
  } else if (cmd.equalsIgnoreCase("Scan")) scan();
  else if (cmd.equalsIgnoreCase("Listen")) listen(5000);
  else if (cmd.equalsIgnoreCase("Poll#on")) polling = true;
  else if (cmd.equalsIgnoreCase("Poll#off")) polling = false;
  else if (cmd.startsWith("Read#")) {
    int a, r, c, f = 3;
    if (sscanf(cmd.c_str(), "Read#%d#%d#%d#%d", &a, &r, &c, &f) >= 3 && c >= 1 && c <= 32) {
      uint16_t v[32];
      int n = modbusRead(a, f, r, c, v, true);
      for (int i = 0; i < n; i++) Serial.printf("  reg %d = %u (0x%04X, signed %d)\n", r + i, v[i], v[i], (int16_t)v[i]);
    } else Serial.println("Read#ADDR#REG#COUNT[#FN], e.g. Read#1#0#4 or Read#1#0#4#4");
  } else if (cmd.startsWith("Write#")) {
    int a, r, v;
    if (sscanf(cmd.c_str(), "Write#%d#%d#%d", &a, &r, &v) == 3 && a >= 0 && a <= 247 && r >= 0 && r <= 65535 && v >= 0 && v <= 65535) {
      modbusWrite(a, r, v);
    } else Serial.println("Write#ADDR#REG#VALUE (function 06), e.g. Write#1#101#1");
  } else {
    Serial.println("Commands: Scan | Listen | Read#ADDR#REG#COUNT[#FN] | Write#ADDR#REG#VALUE | Poll#on | Poll#off | Baud#4800");
  }
}

void setup() {
  Serial.begin(115200);
  delay(100);
  Serial.println("\nTestRain485 starting");
  pinMode(WATCHDOG_DONE, OUTPUT);
  digitalWrite(WATCHDOG_DONE, LOW);
  petWatchdog();
  pinMode(WATCHDOG_WAKE, INPUT);
  attachInterrupt(digitalPinToInterrupt(WATCHDOG_WAKE), onWatchdogWake, RISING);

  pinMode(RS485_DE_PIN, OUTPUT);
  digitalWrite(RS485_DE_PIN, LOW);
  rs485.begin(rs485Baud, SERIAL_8N1, RS485_RX_PIN, RS485_TX_PIN);

  listen(3000);
  scan();
  handleCommand("Help");
}

void loop() {
  serviceWatchdog();
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n') {
      handleCommand(commandBuffer);
      commandBuffer = "";
    } else if (c != '\r') commandBuffer += c;
  }
  if (polling && sensorAddr != 0 && millis() - lastPollMs >= POLL_MS) {
    lastPollMs = millis();
    poll();
  }
}
