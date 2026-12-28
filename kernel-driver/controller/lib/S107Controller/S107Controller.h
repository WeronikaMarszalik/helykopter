#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace s107 {

constexpr uint32_t kPeriodMs = 183;
constexpr uint32_t kWatchdogMs = 500;
constexpr uint32_t kArmTimeoutMs = 1000;
constexpr uint32_t kBenchMs = 2000;
constexpr unsigned kStopFrames = 3;
constexpr unsigned kMaxThrottle = 127;
constexpr unsigned kMaxAxis = 127;

// Frame timings in microseconds, taken from captured frames.
constexpr uint16_t kHeaderMark = 2096;
constexpr uint16_t kHeaderSpace = 1968;
constexpr uint16_t kMark = 354;
constexpr uint16_t kZeroSpace = 248;
constexpr uint16_t kOneSpace = 662;

// Header mark and space, 32 mark/space pairs, stop mark.
constexpr unsigned kWordBits = 32;
constexpr size_t kFrameLength = 67;

// Captured frame #263, line 46 in
// windows-prework/logs/device-monitor-261029-114318.log.
constexpr uint32_t kReferenceWord = 0x3F3F8051;
constexpr uint16_t kReference[kFrameLength] = {
    2126, 1912, 384, 204, 404, 242, 366, 632, 386, 632, 384, 634, 384, 634,
    384,  632,  384, 638, 380, 202, 402, 206, 402, 636, 382, 638, 380, 634,
    382,  636,  382, 638, 380, 634, 416, 588, 384, 226, 398, 196, 410, 198,
    404,  206,  402, 206, 402, 204, 402, 228, 396, 202, 404, 634, 384, 204,
    402,  634,  382, 206, 404, 204, 404, 202, 404, 634, 382};

struct Controls {
  uint8_t throttle = 0;
  uint8_t yaw = 63;
  uint8_t pitch = 63;
  uint8_t trim = 81;
  uint8_t channel = 1;

  uint32_t word() const {
    return (uint32_t(yaw) << 24) | (uint32_t(pitch) << 16) |
           (uint32_t(throttle | (channel << 7)) << 8) | trim;
  }
};

inline void encode(uint32_t word, uint16_t out[kFrameLength]) {
  out[0] = kHeaderMark;
  out[1] = kHeaderSpace;
  for (unsigned i = 0; i < kWordBits; ++i) {
    const bool one = word & (uint32_t(1) << (kWordBits - 1 - i));
    out[2 + 2 * i] = kMark;
    out[3 + 2 * i] = one ? kOneSpace : kZeroSpace;
  }
  out[kFrameLength - 1] = kMark;
}

inline bool inRange(uint16_t value, uint16_t low, uint16_t high) {
  return value >= low && value <= high;
}

inline bool decode(const uint16_t* raw, size_t length, bool overflow,
                   uint32_t& word) {
  if (overflow || length != kFrameLength) return false;
  if (!inRange(raw[0], 1700, 2500) || !inRange(raw[1], 1600, 2400)) {
    return false;
  }
  word = 0;
  for (unsigned i = 0; i < kWordBits; ++i) {
    const uint16_t mark = raw[2 + 2 * i];
    const uint16_t space = raw[3 + 2 * i];
    const bool zero = inRange(space, 120, 400);
    const bool one = inRange(space, 500, 850);
    if (!inRange(mark, 180, 550) || (!zero && !one)) return false;
    word = (word << 1) | one;
  }
  return inRange(raw[kFrameLength - 1], 180, 550);
}

enum class Mode { Idle, Armed, Control, Bench, Stopping };

class Controller {
 public:
  Mode mode = Mode::Idle;
  Controls values;
  uint32_t token = 0;
  uint32_t sequence = 0;
  const char* reason = "boot";

  const char* name() const {
    switch (mode) {
      case Mode::Armed:
        return "armed";
      case Mode::Control:
        return "control";
      case Mode::Bench:
        return "bench";
      case Mode::Stopping:
        return "stopping";
      default:
        return "idle";
    }
  }

  void stop(uint32_t now, const char* why) {
    reason = why;
    token = 0;
    sequence = 0;
    values.throttle = 0;
    if (mode == Mode::Control) {
      mode = Mode::Stopping;
      stopFramesLeft = kStopFrames;
      nextFrameAt = now;
    } else if (mode != Mode::Stopping) {
      mode = Mode::Idle;
    }
  }

  void tick(uint32_t now) {
    const uint32_t silence = now - lastCommandAt;
    if ((mode == Mode::Armed && silence >= kArmTimeoutMs) ||
        (mode == Mode::Control && silence >= kWatchdogMs)) {
      stop(now, "watchdog");
    }
    if (mode == Mode::Bench && now - benchStartedAt >= kBenchMs) {
      stop(now, "bench_complete");
    }
  }

  bool command(const char* line, uint32_t now) {
    // Expire the session first so that a late SET cannot revive it.
    tick(now);

    char input[128];
    if (strlen(line) >= sizeof(input)) return fail(now, "line_too_long");
    strcpy(input, line);

    char* args[kMaxArgs];
    unsigned count = 0;
    char* rest = nullptr;
    for (char* arg = strtok_r(input, " ", &rest); arg;
         arg = strtok_r(nullptr, " ", &rest)) {
      if (count == kMaxArgs) return fail(now, "bad_command");
      args[count++] = arg;
    }
    if (count == 0) return fail(now, "bad_command");

    const char* verb = args[0];
    if (count == 1 && !strcmp(verb, "STATUS")) return true;
    if (count == 1 && !strcmp(verb, "STOP")) {
      stop(now, "stop");
      return true;
    }
    if (count == 1 && !strcmp(verb, "TEST")) return startBench(now);

    uint32_t numbers[kMaxArgs - 1] = {};
    for (unsigned i = 1; i < count; ++i) {
      if (!parseNumber(args[i], numbers[i - 1])) return fail(now, "bad_number");
    }
    if (count == 2 && !strcmp(verb, "ARM")) return arm(numbers[0], now);
    if (count == 8 && !strcmp(verb, "SET")) return set(numbers, now);
    return fail(now, "bad_command");
  }

  // Fills `out` and returns true when the next frame is due.
  bool frame(uint32_t now, uint16_t out[kFrameLength]) {
    tick(now);
    if (mode == Mode::Idle || mode == Mode::Armed) return false;
    if (int32_t(now - nextFrameAt) < 0) return false;
    nextFrameAt = now + kPeriodMs;
    if (mode == Mode::Bench) {
      memcpy(out, kReference, sizeof(kReference));
    } else {
      encode(values.word(), out);
    }
    if (mode == Mode::Stopping && --stopFramesLeft == 0) mode = Mode::Idle;
    return true;
  }

 private:
  static constexpr unsigned kMaxArgs = 10;
  static constexpr uint32_t kMaxNumber = 2147483647;

  uint32_t lastCommandAt = 0;
  uint32_t benchStartedAt = 0;
  uint32_t nextFrameAt = 0;
  unsigned stopFramesLeft = 0;

  static bool parseNumber(const char* text, uint32_t& number) {
    uint64_t value = 0;
    for (; *text; ++text) {
      if (*text < '0' || *text > '9') return false;
      value = value * 10 + (*text - '0');
      if (value > kMaxNumber) return false;
    }
    number = uint32_t(value);
    return true;
  }

  bool startBench(uint32_t now) {
    if (mode != Mode::Idle) return fail(now, "busy");
    mode = Mode::Bench;
    values = Controls{};
    benchStartedAt = nextFrameAt = now;
    reason = "bench";
    return true;
  }

  bool arm(uint32_t newToken, uint32_t now) {
    if (mode != Mode::Idle || newToken == 0) return fail(now, "arm_rejected");
    mode = Mode::Armed;
    values = Controls{};
    token = newToken;
    sequence = 0;
    lastCommandAt = now;
    reason = "armed";
    return true;
  }

  // Arguments: token, sequence, throttle, yaw, pitch, trim, channel.
  bool set(const uint32_t* args, uint32_t now) {
    if ((mode != Mode::Armed && mode != Mode::Control) || args[0] != token ||
        args[1] <= sequence) {
      return fail(now, "session_rejected");
    }
    if (args[2] > kMaxThrottle || args[3] > kMaxAxis || args[4] > kMaxAxis ||
        args[5] > kMaxAxis || args[6] > 1) {
      return fail(now, "out_of_range");
    }
    if (mode == Mode::Control && args[6] != values.channel) {
      return fail(now, "channel_change");
    }
    if (mode == Mode::Armed) {
      mode = Mode::Control;
      nextFrameAt = now;
    }
    sequence = args[1];
    lastCommandAt = now;
    values.throttle = args[2];
    values.yaw = args[3];
    values.pitch = args[4];
    values.trim = args[5];
    values.channel = args[6];
    reason = "control";
    return true;
  }

  bool fail(uint32_t now, const char* why) {
    stop(now, why);
    return false;
  }
};

}  // namespace s107
