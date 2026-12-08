import json
import unittest

from telemetry import Decoder, MagFrame, parse_line


def line(**updates):
    frame = {
        "gps": 1, "seq": 12, "ms": 105, "age_ms": 20, "proto": 1, "valid": 127,
        "lat_e7": 195000000, "lon_e7": -992500000, "alt_msl_mm": -12345,
        "speed_mm_s": 5144, "cog_e5": 8810000, "sv": 9, "hdop_centi": 82,
        "utc_ms": 55800250, "baud": 115200, "rx": 1200, "uart_err": 0,
        "rx_lost": 0, "bad": 1, "drops": 0,
    }
    frame.update(updates)
    return json.dumps(frame).encode("ascii") + b"\n"


class GnssTelemetryTest(unittest.TestCase):
    def test_coordinates_and_units(self):
        frame = parse_line(line())
        self.assertEqual((frame.latitude_deg, frame.longitude_deg), (19.5, -99.25))
        self.assertEqual((frame.altitude_msl_m, frame.speed_m_s, frame.course_deg), (-12.345, 5.144, 88.1))
        self.assertEqual((frame.satellites, frame.hdop, frame.utc_ms), (9, 0.82, 55800250))

    def test_zero_is_a_valid_coordinate(self):
        frame = parse_line(line(lat_e7=0, lon_e7=0))
        self.assertEqual((frame.latitude_deg, frame.longitude_deg), (0.0, 0.0))

    def test_fix_and_link_are_independent(self):
        frame = parse_line(line(proto=2, valid=16, sv=0))
        self.assertEqual((frame.protocol, frame.satellites), ("UBX", 0))
        self.assertIsNone(frame.latitude_deg)
        self.assertIsNone(frame.course_deg)
        frame = parse_line(line(proto=0, valid=0, age_ms=-1))
        self.assertIsNone(frame.protocol)
        self.assertIsNone(frame.age_ms)
        self.assertIsNone(frame.latitude_deg)

    def test_rejects_invalid_fields_and_protocol(self):
        for update in ({"valid": 4}, {"proto": 0}, {"age_ms": 2500}, {"gps": True},
                       {"lat_e7": -900000001}, {"lon_e7": 1800000001}, {"utc_ms": 86400000}):
            with self.subTest(update=update), self.assertRaises(ValueError):
                parse_line(line(**update))

    def test_interleaved_stream_and_recovery(self):
        decoder = Decoder()
        message = line()
        self.assertEqual(decoder.feed(b'{"v":1}\n{"imu":1}\n{"sd":1}\n' + message[:65]), [])
        frames = decoder.feed(message[65:] + (b"a" * 600) + b"\n{\n" + line(seq=13))
        self.assertEqual([frame.sequence for frame in frames], [12, 13])
        self.assertEqual(decoder.errors, 2)

    def test_magnetometer_is_independent_of_the_fix(self):
        sample = dict(mag=1, seq=12, ms=130, age_ms=4, ok=1, model=1, err=0,
                      errors=0, drops=0, b_lsb=[-321, 0, 275], heading_cdeg=18000)
        decoder = Decoder()
        gps, mag = decoder.feed(line(proto=2, valid=16, sv=0) + json.dumps(sample).encode() + b"\n")
        self.assertIsNone(gps.latitude_deg)
        self.assertIsInstance(mag, MagFrame)
        self.assertEqual((mag.model, mag.axes_lsb), ("QMC5883L", (-321, 0, 275)))
        self.assertEqual(mag.heading_deg, 180)
        for invalid in (-1, 36000, 0.5, True):
            with self.subTest(heading=invalid), self.assertRaises(ValueError):
                parse_line(json.dumps(dict(sample, heading_cdeg=invalid)).encode())
        sample.pop("heading_cdeg")
        self.assertIsNone(parse_line(json.dumps(sample).encode()).heading_deg)
        sample.update(ok=0, age_ms=-1, err=3, b_lsb=None)
        self.assertIsNone(parse_line(json.dumps(sample).encode()).axes_lsb)
        with self.assertRaises(ValueError):
            parse_line(json.dumps(dict(sample, heading_cdeg=0)).encode())
        sample["b_lsb"] = [0, 0, 0]
        with self.assertRaises(ValueError):
            parse_line(json.dumps(sample).encode())


if __name__ == "__main__":
    unittest.main()
