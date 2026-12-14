"""Host-side reference tests for the S2MPS11 calendar. No firmware or I/O."""
import unittest
from datetime import datetime, timedelta


def decode(raw):
    sec, minute, hour, weekday, day, month, year = bytes.fromhex(raw)
    value = datetime(2000 + (year & 127), month & 15, day & 31,
                     hour & 31, minute & 127, sec & 127)
    if value.year > 2099 or (weekday & 127) != 1 << (value.isoweekday() % 7):
        raise ValueError("invalid year or weekday")
    return value


def anchor(first, second, ticks):
    delta = decode(second) - decode(first)
    if not 0 < ticks < 24_000_000 or delta not in (timedelta(), timedelta(seconds=1)):
        raise ValueError("incoherent captures")
    return decode(second)


class CalendarTests(unittest.TestCase):
    vector = "00 0D 53 01 0D 0C 1A"

    def test_sunday_pm(self):
        self.assertEqual(decode(self.vector), datetime(2026, 12, 13, 19, 13))
        self.assertEqual(anchor(self.vector, self.vector, 24000), decode(self.vector))

    def test_noon(self):
        self.assertEqual(decode("00 00 4C 01 0D 0C 1A").hour, 12)

    def test_rollover(self):
        self.assertEqual(anchor("3B 3B 57 10 1F 0C 1A", "00 00 00 20 01 01 1B", 30000),
                         datetime(2027, 1, 1))
        self.assertEqual(anchor("3B 3B 57 08 1C 02 18", "00 00 00 10 1D 02 18", 30000),
                         datetime(2024, 2, 29))

    def test_invalid_calendar(self):
        for raw in ("00 0D 53 03 0D 0C 1A", "00 0D 53 02 0D 0C 1A",
                    "3C 00 00 01 0D 0C 1A", "00 00 58 01 0D 0C 1A",
                    "00 00 00 01 1D 02 1A", "00 00 00 20 01 01 64"):
            with self.subTest(raw=raw), self.assertRaises(ValueError):
                decode(raw)

    def test_invalid_pair(self):
        for other, ticks in (("02 0D 53 01 0D 0C 1A", 24000),
                             ("3B 0C 53 01 0D 0C 1A", 24000),
                             (self.vector, 0), (self.vector, 24_000_000)):
            with self.subTest(other=other, ticks=ticks), self.assertRaises(ValueError):
                anchor(self.vector, other, ticks)


if __name__ == "__main__":
    unittest.main()
