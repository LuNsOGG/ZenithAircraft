import math
import unittest

from attitude import GRAVITY, AttitudeEstimator, Mounting


DEFAULT = Mounting("+x", "+z")


def level_accel(roll_deg=0, pitch_deg=0, g=GRAVITY):
    roll, pitch = math.radians(roll_deg), math.radians(pitch_deg)
    return (g * math.sin(pitch), g * math.sin(roll) * math.cos(pitch),
            g * math.cos(roll) * math.cos(pitch))


class AttitudeTests(unittest.TestCase):
    def setUp(self):
        self.estimator = AttitudeEstimator(DEFAULT)

    def test_static_tilt_and_signs(self):
        attitude = self.estimator.update(123, level_accel(23, -17), (0, 0, 0))
        self.assertAlmostEqual(attitude.roll_deg, 23)
        self.assertAlmostEqual(attitude.pitch_deg, -17)
        self.assertEqual(attitude.time_ms, 123)
        self.assertFalse(attitude.gyro_only)

    def test_default_and_alternate_mount(self):
        self.assertEqual(DEFAULT.to_body((1, 2, 3)), (1, -2, -3))
        self.assertEqual(Mounting().to_body((1, 2, 3)), (2, 1, -3))
        mount = Mounting("-y", "+x")
        self.assertEqual(mount.to_body((1, 2, 3)), (-2, 3, -1))
        self.assertEqual(mount.to_sensor((-2, 3, -1)), (1, 2, 3))
        estimator = AttitudeEstimator(mount)
        self.assertAlmostEqual(estimator.update(0, (GRAVITY, 0, 0), (0, 0, 0)).pitch_deg, 0)
        with self.assertRaises(ValueError):
            Mounting("+z", "-z")

    def test_yaw_and_its_zero_leave_level_unchanged(self):
        for ms in range(0, 1050, 50):
            attitude = self.estimator.update(ms, level_accel(), (0, 0, -15))
        self.assertAlmostEqual(attitude.yaw_deg, 15)
        self.assertAlmostEqual(attitude.roll_deg, 0)
        self.assertAlmostEqual(attitude.pitch_deg, 0)
        self.assertFalse(self.estimator.zero_yaw())
        for ms in range(1050, 3100, 50):
            self.estimator.update(ms, level_accel(), (0, 0, 0))
        self.assertTrue(self.estimator.zero_yaw())
        self.assertAlmostEqual(self.estimator.current.yaw_deg, 0)
        attitude = self.estimator.update(3100, level_accel(), (0, 0, -15))
        self.assertAlmostEqual(attitude.yaw_deg, .375)

    def test_stationary_yaw_bias_correction_keeps_real_turns(self):
        bias = .32
        accel = level_accel(2, -3)
        for ms in range(0, 2050, 50):
            self.estimator.update(ms, accel, (0, 0, bias))
        self.assertLess(self.estimator.current.yaw_deg, -.6)
        self.assertTrue(self.estimator.zero_horizon())
        self.assertTrue(self.estimator.zero_yaw())
        for ms in range(2050, 62050, 50):
            attitude = self.estimator.update(ms, accel, (0, 0, bias))
        self.assertAlmostEqual(attitude.yaw_deg, 0, delta=.01)
        self.assertAlmostEqual(attitude.roll_deg, 0, delta=.01)
        self.assertAlmostEqual(attitude.pitch_deg, 0, delta=.01)
        sensor_turn = tuple(-axis / GRAVITY for axis in accel)
        attitude = self.estimator.update(62050, accel, (
            40 * sensor_turn[0], 40 * sensor_turn[1], 40 * sensor_turn[2] + bias))
        self.assertAlmostEqual(attitude.yaw_deg, 1, delta=.01)

    def test_horizon_zero_preserves_yaw_and_persists_on_reacquire(self):
        accel = level_accel(12, -7)
        gyro = tuple(-15 * axis / GRAVITY for axis in accel)
        for ms in range(0, 1050, 50):
            before = self.estimator.update(ms, accel, gyro)
        self.assertAlmostEqual(before.yaw_deg, 15)
        self.assertFalse(self.estimator.zero_horizon())
        before = self.estimator.update(1050, accel, (0, 0, 0))
        self.assertFalse(self.estimator.zero_horizon())
        for ms in range(1100, 1800, 50):
            before = self.estimator.update(ms, accel, (0, 0, 0))
        self.assertTrue(self.estimator.zero_horizon())
        self.assertAlmostEqual(self.estimator.current.roll_deg, 0)
        self.assertAlmostEqual(self.estimator.current.pitch_deg, 0)
        self.assertAlmostEqual(self.estimator.current.yaw_deg, before.yaw_deg)
        self.estimator.reset()
        attitude = self.estimator.update(300, level_accel(12, -7), (0, 0, 0))
        self.assertAlmostEqual(attitude.roll_deg, 0)
        self.assertAlmostEqual(attitude.pitch_deg, 0)
        self.assertAlmostEqual(attitude.yaw_deg, 0)

    def test_leveling_reanchors_tilt_and_rejects_motion(self):
        accel = level_accel(11, -8)
        bias = (.55, -.38, .27)
        for ms in range(0, 1000, 50):
            self.estimator.update(ms, accel, bias)
        self.estimator.update(1000, level_accel(9, -8), bias)
        self.assertFalse(self.estimator.zero_horizon())
        for ms in range(1050, 1900, 50):
            before = self.estimator.update(ms, accel, bias)
        self.assertTrue(self.estimator.zero_horizon())
        for ms in range(1900, 11900, 50):
            after = self.estimator.update(ms, accel, bias)
        self.assertAlmostEqual(after.roll_deg, 0, delta=.01)
        self.assertAlmostEqual(after.pitch_deg, 0, delta=.01)
        self.assertGreater(abs(after.yaw_deg - before.yaw_deg), .1)

    def test_reversed_mount_gives_positive_roll_and_pitch(self):
        for gyro, expected in (((0, 12, 0), (1.2, 0)), ((12, 0, 0), (0, 1.2))):
            with self.subTest(gyro=gyro):
                estimator = AttitudeEstimator()
                estimator.update(0, level_accel(), gyro)
                rotation = estimator.update(100, level_accel(g=2 * GRAVITY), gyro)
                self.assertAlmostEqual(rotation.roll_deg, expected[0])
                self.assertAlmostEqual(rotation.pitch_deg, expected[1])

    def test_gyro_propagates_forces_outside_correction(self):
        for rates, expected in (((15, 0, 0), (3, 0)), ((0, -15, 0), (0, 3))):
            with self.subTest(rates=rates):
                self.estimator.reset()
                self.estimator.update(0, level_accel(), rates)
                attitude = self.estimator.update(200, level_accel(g=2 * GRAVITY), rates)
                self.assertTrue(attitude.gyro_only)
                self.assertAlmostEqual(attitude.roll_deg, expected[0])
                self.assertAlmostEqual(attitude.pitch_deg, expected[1])

    def test_combined_roll_and_pitch_at_usb_rate(self):
        for time_ms in range(0, 6000, 50):
            seconds = time_ms / 1000
            roll = 30 * math.sin(.45 * seconds)
            pitch = 18 * math.sin(.35 * seconds)
            roll_rate = 13.5 * math.cos(.45 * seconds)
            pitch_rate = 6.3 * math.cos(.35 * seconds)
            angle = math.radians(roll)
            sensor_gyro = DEFAULT.to_sensor((roll_rate, pitch_rate * math.cos(angle),
                                             -pitch_rate * math.sin(angle)))
            attitude = self.estimator.update(time_ms, level_accel(roll, pitch), sensor_gyro)
            self.assertAlmostEqual(attitude.roll_deg, roll, delta=.05)
            self.assertAlmostEqual(attitude.pitch_deg, pitch, delta=.05)

    def test_correction_converges_after_gyro_bias(self):
        self.estimator.update(0, level_accel(12), (0, 0, 0))
        for ms in range(50, 4050, 50):
            attitude = self.estimator.update(ms, level_accel(), (0, 0, 0))
        self.assertLess(abs(attitude.roll_deg), 0.2)

    def test_board_time_wrap_and_duplicates(self):
        start = self.estimator.update(0xFFFFFFF0, level_accel(), (10, 0, 0))
        same = self.estimator.update(0xFFFFFFF0, level_accel(15), (10, 0, 0))
        self.assertIs(start, same)
        attitude = self.estimator.update(0x00000022, level_accel(g=2 * GRAVITY), (10, 0, 0))
        self.assertAlmostEqual(attitude.roll_deg, .5)

    def test_saturation_gap_and_gyro_only_expiry(self):
        self.assertIsNone(self.estimator.update(0, level_accel(), (90, 0, 0)))
        self.estimator.update(50, level_accel(), (0, 0, 0))
        self.assertIsNone(self.estimator.update(100, level_accel(), (0, 0, 0), saturation=0x08))
        self.estimator.update(150, level_accel(), (0, 0, 0))
        self.assertIsNone(self.estimator.update(450, level_accel(g=2 * GRAVITY), (0, 0, 0)))
        self.estimator.update(500, level_accel(), (0, 0, 0))
        for ms in range(600, 2650, 100):
            attitude = self.estimator.update(ms, level_accel(), (0, 0, 0), saturation=0x01)
        self.assertIsNone(attitude)
        self.assertIsNotNone(self.estimator.update(2700, level_accel(), (0, 0, 0)))


if __name__ == "__main__":
    unittest.main()
