import json
import unittest

from telemetry import Decoder, parse_line


def packet(**changes):
    data = {"imu": 1, "seq": 42, "ms": 1050, "age_ms": 12, "ok": 1, "sat": 4,
            "addr": 0x69, "id": 0xD1, "state": 2, "err": 0, "errors": 0, "drops": 0,
            "a_mm_s2": [9807, -125, 39227], "g_mdps": [0, -12345, 500000]}
    data.update(changes)
    return json.dumps(data, separators=(",", ":")).encode("ascii")


class TelemetryTests(unittest.TestCase):
    def test_units_and_timestamp(self):
        frame = parse_line(packet())
        self.assertEqual(frame.accel_m_s2, (9.807, -0.125, 39.227))
        self.assertEqual(frame.gyro_deg_s, (0, -12.345, 500))
        self.assertEqual((frame.time_ms, frame.age_ms, frame.saturation), (1050, 12, 4))

    def test_invalid_read_has_no_axes(self):
        frame = parse_line(packet(ok=0, age_ms=0, sat=0, state=3, err=1,
                                  a_mm_s2=None, g_mdps=None))
        self.assertFalse(frame.valid)
        self.assertIsNone(frame.accel_m_s2)
        self.assertIsNone(frame.gyro_deg_s)

    def test_reject_inconsistent_and_out_of_range_data(self):
        for changes in ({"ok": True}, {"age_ms": 100}, {"id": 0}, {"state": 3},
                        {"g_mdps": [0, 0, 500001]}, {"a_mm_s2": [0, False, 0]},
                        {"ok": 0, "age_ms": 0, "sat": 0}, {"imu": 2}):
            with self.subTest(changes=changes), self.assertRaises(ValueError):
                parse_line(packet(**changes))

    def test_fragmentation_and_other_cdc_traffic(self):
        decoder = Decoder()
        line = packet()
        self.assertEqual(decoder.feed(b'{"v":1,"seq":3}\n{"sd":1,"type":"end"}\n' + line[:30]), [])
        self.assertEqual(decoder.feed(line[30:] + b"\r\n"), [parse_line(line)])
        self.assertEqual(decoder.errors, 0)

    def test_bounded_resynchronization(self):
        decoder = Decoder()
        self.assertEqual(decoder.feed(b"x" * 65536), [])
        self.assertEqual(len(decoder.buffer), 0)
        self.assertEqual(decoder.feed(b"discard\n{broken}\n" + packet() + b"\n"), [parse_line(packet())])
        self.assertEqual(decoder.errors, 2)


if __name__ == "__main__":
    unittest.main()
