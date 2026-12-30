import unittest

from xr_scene_check import check


class SceneCheck(unittest.TestCase):
    def test_progress(self):
        self.assertEqual(check(['Menu', 'race', 'telemetry=heartbeat presented=10',
                                'telemetry=heartbeat presented=10',
                                'telemetry=heartbeat presented=18'], ['menu', 'race']), (8, 1))

    def test_incomplete_or_rejected(self):
        for tail in ['telemetry=gx2_frames rejected=1', 'telemetry=heartbeat presented=1',
                     'telemetry=heartbeat presented=2', 'telemetry=gx2_frames dropped=2']:
            with self.assertRaises(ValueError):
                check(['phase', 'telemetry=heartbeat presented=2', tail], ['phase'])
        with self.assertRaises(ValueError):
            check(['race', 'menu'], ['menu', 'race'])


if __name__ == '__main__':
    unittest.main()
