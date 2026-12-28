#include <Arduino.h>
#include <esp_arduino_version.h>

#include "S107Controller.h"

constexpr uint8_t kTxPin = 4;   // BC547B base, drives the IR LEDs.
constexpr uint8_t kRxPin = 14;  // IR receiver output, active low.
constexpr uint8_t kLedPin = 2;  // On-board LED, lit while a frame is sent.

constexpr uint32_t kBaudRate = 115200;
constexpr uint32_t kCarrierHz = 38000;
constexpr uint8_t kPwmBits = 8;
constexpr uint32_t kCarrierDuty = 85;  // One third of the 8-bit range.
constexpr uint32_t kStatusPeriodMs = 250;
constexpr uint32_t kFrameGapUs = 6000;
constexpr unsigned kMaxCharsPerLoop = 192;
constexpr size_t kRxCapacity = 128;

s107::Controller controller;
bool pwmReady = false;

char pending[128];
size_t pendingLength = 0;
bool discardLine = false;

uint32_t txCount = 0;
uint32_t rxCount = 0;
uint32_t cleanCount = 0;
uint32_t referenceCount = 0;
uint32_t consecutiveReference = 0;
uint32_t bestReference = 0;
uint32_t nextStatus = 0;

// Shared with receiveEdge() and guarded by rxMux.
portMUX_TYPE rxMux = portMUX_INITIALIZER_UNLOCKED;
volatile uint16_t rxRaw[kRxCapacity];
volatile size_t rxLength = 0;
volatile uint32_t rxEdge = 0;
volatile uint32_t rxEdges = 0;
volatile bool rxRunning = false;
volatile bool rxReady = false;
volatile bool rxOverflow = false;
volatile bool rxHigh = true;

void IRAM_ATTR receiveEdge() {
  const uint32_t now = micros();
  const bool high = digitalRead(kRxPin);
  portENTER_CRITICAL_ISR(&rxMux);
  ++rxEdges;
  if (!rxReady) {
    if (!rxRunning) {
      if (!high) {
        rxRunning = true;
        rxEdge = now;
        rxHigh = false;
      }
    } else {
      const uint32_t duration = now - rxEdge;
      if (duration > kFrameGapUs) {
        rxReady = true;
        rxRunning = false;
      } else if (rxLength < kRxCapacity) {
        rxRaw[rxLength++] = duration;
        rxEdge = now;
        rxHigh = high;
      } else {
        rxOverflow = rxReady = true;
        rxRunning = false;
      }
    }
  }
  portEXIT_CRITICAL_ISR(&rxMux);
}

void carrier(bool on) {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcWrite(kTxPin, on ? kCarrierDuty : 0);
#else
  ledcWrite(0, on ? kCarrierDuty : 0);
#endif
}

const char* jsonBool(bool value) {
  return value ? "true" : "false";
}

void status(const char* event = "status", bool ok = true) {
  Serial.printf(
      "{\"event\":\"%s\",\"ok\":%s,\"firmware\":\"parakopter-tx-2\","
      "\"protocol\":1,\"mode\":\"%s\",\"reason\":\"%s\",\"throttle\":%u,"
      "\"token\":%lu,\"sequence\":%lu,\"tx\":%lu,\"rx\":%lu,\"clean\":%lu,"
      "\"reference\":%lu,\"consecutive\":%lu,\"best\":%lu,\"uptime\":%lu,"
      "\"tx_pin\":%u,\"rx_pin\":%u,\"carrier_hz\":%lu,\"period_ms\":%lu,"
      "\"watchdog_ms\":%lu,\"throttle_limit\":%u,\"pwm_ready\":%s,"
      "\"rx_edges\":%lu,\"rx_level\":%d}\n",
      event, jsonBool(ok), controller.name(), controller.reason,
      controller.values.throttle, (unsigned long)controller.token,
      (unsigned long)controller.sequence, (unsigned long)txCount,
      (unsigned long)rxCount, (unsigned long)cleanCount,
      (unsigned long)referenceCount, (unsigned long)consecutiveReference,
      (unsigned long)bestReference, (unsigned long)millis(), kTxPin, kRxPin,
      (unsigned long)kCarrierHz, (unsigned long)s107::kPeriodMs,
      (unsigned long)s107::kWatchdogMs, s107::kMaxThrottle, jsonBool(pwmReady),
      (unsigned long)rxEdges, digitalRead(kRxPin));
}

void runPendingLine() {
  pending[pendingLength] = 0;
  if (!strcmp(pending, "TEST") && controller.mode == s107::Mode::Idle) {
    referenceCount = consecutiveReference = bestReference = 0;
  }
  status("ack", pwmReady && controller.command(pending, millis()));
}

void readCommands() {
  for (unsigned i = 0; i < kMaxCharsPerLoop && Serial.available(); ++i) {
    const char c = char(Serial.read());
    if (c == '\r') continue;
    if (c == '\n') {
      if (!discardLine && pendingLength > 0) runPendingLine();
      pendingLength = 0;
      discardLine = false;
    } else if (c < 32 || c > 126 || pendingLength >= sizeof(pending) - 1) {
      discardLine = true;
      pendingLength = 0;
      controller.stop(millis(), "invalid_line");
    } else if (!discardLine) {
      pending[pendingLength++] = c;
    }
  }
}

void readReceiver() {
  uint16_t raw[kRxCapacity];
  size_t length = 0;
  bool overflow = false;

  portENTER_CRITICAL(&rxMux);
  if (rxRunning && rxHigh && uint32_t(micros() - rxEdge) > kFrameGapUs) {
    rxReady = true;
    rxRunning = false;
  }
  if (rxReady) {
    length = rxLength;
    overflow = rxOverflow;
    for (size_t i = 0; i < length; ++i) raw[i] = rxRaw[i];
    rxLength = 0;
    rxReady = rxRunning = rxOverflow = false;
  }
  portEXIT_CRITICAL(&rxMux);
  if (length == 0) return;

  ++rxCount;
  uint32_t word = 0;
  const bool valid = s107::decode(raw, length, overflow, word);
  if (valid) ++cleanCount;
  if (valid && word == s107::kReferenceWord) {
    ++referenceCount;
    ++consecutiveReference;
    if (consecutiveReference > bestReference) {
      bestReference = consecutiveReference;
    }
  } else {
    consecutiveReference = 0;
  }

  Serial.printf(
      "{\"event\":\"rx\",\"valid\":%s,\"word\":\"%08lX\","
      "\"overflow\":%s,\"count\":%u,\"uptime\":%lu,\"raw\":[",
      jsonBool(valid), (unsigned long)word, jsonBool(overflow),
      unsigned(length), (unsigned long)millis());
  for (size_t i = 0; i < length; ++i) {
    Serial.printf(i > 0 ? ",%u" : "%u", raw[i]);
  }
  Serial.println("]}");
}

void sendFrame(const uint16_t* raw) {
  digitalWrite(kLedPin, HIGH);
  for (size_t i = 0; i < s107::kFrameLength; ++i) {
    carrier(i % 2 == 0);
    delayMicroseconds(raw[i]);
  }
  carrier(false);
  digitalWrite(kLedPin, LOW);
  ++txCount;
}

void setup() {
  pinMode(kTxPin, OUTPUT);
  digitalWrite(kTxPin, LOW);
  pinMode(kLedPin, OUTPUT);
  digitalWrite(kLedPin, LOW);
  Serial.begin(kBaudRate);
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  pwmReady = ledcAttach(kTxPin, kCarrierHz, kPwmBits);
#else
  pwmReady = ledcSetup(0, kCarrierHz, kPwmBits) > 0;
  ledcAttachPin(kTxPin, 0);
#endif
  if (pwmReady) carrier(false);
  pinMode(kRxPin, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(kRxPin), receiveEdge, CHANGE);
  status("ready");
}

void loop() {
  controller.tick(millis());
  readCommands();
  readReceiver();

  uint16_t raw[s107::kFrameLength];
  if (pwmReady && controller.frame(millis(), raw)) sendFrame(raw);

  if (int32_t(millis() - nextStatus) >= 0) {
    nextStatus = millis() + kStatusPeriodMs;
    status();
  }
  delay(1);
}
