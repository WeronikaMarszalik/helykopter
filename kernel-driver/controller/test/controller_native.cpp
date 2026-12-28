#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>

#include "../lib/S107Controller/S107Controller.h"

using namespace s107;

static uint32_t decodeWord(const uint16_t* raw) {
  uint32_t word = 0;
  assert(decode(raw, kFrameLength, false, word));
  return word;
}

static unsigned throttleByte(const uint16_t* raw) {
  return (decodeWord(raw) >> 8) & 0xFF;
}

static void testFrames() {
  uint16_t raw[kFrameLength];
  uint32_t word;
  assert(decodeWord(kReference) == 0x3F3F8051);
  assert(!decode(kReference, 65, false, word));
  assert(!decode(kReference, kFrameLength, true, word));
  for (uint32_t expected : {0u, 0xFFFFFFFFu, 0x3F3F8051u, 0x0F002800u}) {
    encode(expected, raw);
    assert(decodeWord(raw) == expected);
  }
  raw[3] = 450;
  assert(!decode(raw, kFrameLength, false, word));
}

static void testSession() {
  uint16_t raw[kFrameLength];
  Controller c;
  assert(!c.frame(0, raw));
  assert(c.command("STOP", 0));
  assert(!c.frame(0, raw));
  assert(!c.command("SET 1 1 10 63 63 81 1", 0));
  assert(!c.frame(0, raw));

  assert(c.command("ARM 123", 1));
  assert(!c.frame(1, raw));
  assert(c.command("SET 123 1 10 15 0 81 0", 2));
  assert(c.frame(2, raw));
  assert(decodeWord(raw) == 0x0F000A51);
  assert(!c.frame(184, raw));
  assert(c.frame(185, raw));

  c.tick(501);
  assert(c.mode == Mode::Control);
  c.tick(502);
  assert(c.mode == Mode::Stopping && c.values.throttle == 0);
  assert(!c.command("SET 123 2 20 63 63 81 0", 503));

  unsigned stopFrames = 0;
  for (unsigned t = 503; t < 1100; ++t) {
    if (!c.frame(t, raw)) continue;
    ++stopFrames;
    assert(throttleByte(raw) == 0);
  }
  assert(stopFrames == 3 && c.mode == Mode::Idle);

  assert(c.command("ARM 456", 2000));
  assert(c.command("SET 456 1 20 63 63 81 1", 2001));
  assert(!c.command("SET 456 1 20 63 63 81 1", 2002));
  assert(c.values.throttle == 0 && c.mode == Mode::Stopping);
}

static void testBench() {
  uint16_t raw[kFrameLength];
  Controller c;
  assert(c.command("TEST", 0));
  unsigned sent = 0;
  for (unsigned t = 0; t <= 2100; ++t) {
    if (!c.frame(t, raw)) continue;
    ++sent;
    assert(!memcmp(raw, kReference, sizeof(raw)));
  }
  assert(sent == 11 && c.mode == Mode::Idle);
}

static void testContinuousFullThrottle() {
  uint16_t raw[kFrameLength];
  Controller c;
  assert(c.command("ARM 1", 0));
  for (unsigned t = 1; t < 60001; t += 100) {
    const std::string line = "SET 1 " + std::to_string(t) + " 127 63 63 81 1";
    assert(c.command(line.c_str(), t));
    if (c.frame(t, raw)) assert(throttleByte(raw) == 0xFF);
  }
  c.tick(60001);
  assert(c.mode == Mode::Control);
  c.tick(60401);
  assert(c.mode == Mode::Stopping && c.values.throttle == 0);
}

static void testInvalidCommandsStop() {
  for (const char* line : {
           "SET 1 2 128 63 63 81 1",
           "SET 1 2 -1 63 63 81 1",
           "SET 1 2 1 128 63 81 1",
           "SET 1 2 1 63 63 81 2",
           "SET 1 2 1 63 63 81 1 extra",
           "SET 1 2 999999999999999999999999 0 0 0 0",
           "STOP 0",
           "SET 2 2 10 63 63 81 1",
       }) {
    Controller c;
    assert(c.command("ARM 1", 0));
    assert(c.command("SET 1 1 10 63 63 81 1", 1));
    assert(!c.command(line, 2));
    assert(c.values.throttle == 0);
  }
}

static void testClockWraparound() {
  Controller c;
  assert(c.command("ARM 1", 0xFFFFFF00));
  assert(c.command("SET 1 1 10 63 63 81 1", 0xFFFFFF01));
  c.tick(0x000000F5);
  assert(c.mode == Mode::Stopping);
}

static void testArmExpires() {
  uint16_t raw[kFrameLength];
  Controller c;
  assert(c.command("ARM 1", 0));
  c.tick(1000);
  assert(c.mode == Mode::Idle && !c.frame(1000, raw));
}

static void testChannelLockedDuringSession() {
  Controller c;
  assert(c.command("ARM 1", 0));
  assert(c.command("SET 1 1 10 63 63 81 1", 1));
  assert(!c.command("SET 1 2 10 63 63 81 0", 2));
  assert(c.values.channel == 1 && c.values.throttle == 0);
}

int main() {
  testFrames();
  testSession();
  testBench();
  testContinuousFullThrottle();
  testInvalidCommandsStop();
  testClockWraparound();
  testArmExpires();
  testChannelLockedDuringSession();
  puts("All controller tests passed.");
}
