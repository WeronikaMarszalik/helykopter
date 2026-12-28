"""Decode S107 frames from a receiver log.

Merged pulses are split by their length, so a decoded frame may contain
reconstructed zero bits.
"""

import re
import sys

TIMESTAMPED_LINE = re.compile(r"\d\d:\d\d:\d\d\.\d+ > ?(.*)$")
FRAME = re.compile(
    r"\[([A-Za-z0-9_\-]+) #(\d+)\] protocol=\w+(?: OVERFLOW)?"
    r"\s*uint16_t rawData\[(\d+)\] = \{([\d,\s]*)\};"
)


def strip_timestamp(line):
    match = TIMESTAMPED_LINE.match(line)
    return match.group(1) if match else line


def read_frames(path):
    """Return (number, durations) for every distinct complete record in the log."""
    with open(path, errors="replace") as log:
        text = "\n".join(strip_timestamp(line) for line in log.read().split("\n"))
    seen = set()
    frames = []
    for label, number, length, values in FRAME.findall(text):
        durations = tuple(int(value) for value in values.split(",") if value.strip())
        key = (label, number, durations)
        if len(durations) != int(length) or key in seen:
            continue
        seen.add(key)
        frames.append((int(number), durations))
    return frames


def decode_bits(durations):
    """Return the 32 bits of a frame, or None if it does not decode."""
    if not (1700 < durations[0] < 2500 and 1700 < durations[1] < 2300):
        return None
    bits = []
    for mark, space in zip(durations[2::2], durations[3::2]):
        if mark >= 1400:
            bits += [0, 0]
        elif mark >= 700:
            bits += [0]
        bits.append(1 if space > 420 else 0)
    return bits if len(bits) == 32 else None


def main():
    frames = read_frames(sys.argv[1])
    decoded = 0
    repeats = 0
    previous = None
    for number, durations in frames:
        bits = decode_bits(durations)
        if bits is None:
            continue
        decoded += 1
        digits = "".join(map(str, bits))
        if digits == previous:
            repeats += 1
            continue
        if previous is not None:
            print(f"  x{repeats}")
        word = int(digits, 2).to_bytes(4, "big").hex(" ").upper()
        print(f"#{number} {word} {digits}", end="")
        previous = digits
        repeats = 1
    print(f"  x{repeats}")
    print(f"{len(frames)} frames {decoded} decoded")


if __name__ == "__main__":
    main()
