import unittest
from xr_clip_profile import samples


def frame(ms, count, methods, draws, guest=10, n=1, name='INTRO.XMV'):
    return [f'telemetry=runtime_progress guest_us={guest} profile_frames={n}',
            f'telemetry=gx2_frames draws_presented={draws}',
            f'telemetry=heartbeat elapsed_ms={ms} presented={count} '
            f'nv2a_accepted={methods} vfs_last="D:/ovid/{name}"']


class ClipTests(unittest.TestCase):
    def test_mixed_loading_stall_and_video(self):
        log = (frame(0, 0, 0, 0) + frame(1000, 40, 300, 81)
               + frame(2000, 40, 300, 81, n=0)
               + frame(3000, 42, 680, 85, guest=100, n=2))
        self.assertEqual(list(samples(log, 'intro.xmv', 190, 2)),
                         [(1000, 0, 0, 0), (1000, 2, 200, 2)])

    def test_gaps_and_other_files(self):
        for gap in [['receiver=host expected=20 received=25'],
                    frame(500, 1, 190, 2, name='other.xmv'),
                    frame(500, 1, 190, 2)[1:]]:
            log = frame(0, 0, 0, 0) + gap + frame(1000, 2, 380, 4)
            self.assertEqual(list(samples(log, 'intro.xmv', 190, 2)), [])


if __name__ == '__main__':
    unittest.main()
