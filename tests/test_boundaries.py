# Boundary cases for stationary observations and synthetic relative sweeps.
#
# Copyright (C) 2026 ANYRAID-PROBE contributors
#
# This file may be distributed under the terms of the GNU GPLv3 license.
import math
import unittest

from host import admission, eddy_reference
if __package__:
    from .test_admission import reading, windows
    from .test_eddy_reference import example
else:
    from test_admission import reading, windows
    from test_eddy_reference import example


class StationaryBoundaries(unittest.TestCase):
    def test_freshness_at_first_reply_and_final_decision(self):
        # 49125 ticks + 1/1024 s = exactly 2 ms. Use binary fractions
        # for all host intervals so translating the clock loses no bits.
        for origin in (2., 1234.):
            for index in (0, 1):
                pair = []
                for n in (0, 1):
                    t = origin + n / 512
                    state = reading(n)[1]
                    state['#sent_time'] = t
                    state['#receive_time'] = t + (1/1024 if n == 0 else 1/2048)
                    state['query_clock'] = admission.TICKS + n * 93750
                    state['sample_clock'] = state['query_clock'] - 12000
                    pair.append((t, state))
                now = pair[1][0] + 1/1024
                reply = pair[index][1]
                for age in (49124, 49125, 49126):
                    with self.subTest(origin=origin, index=index, age=age):
                        reply['sample_clock'] = reply['query_clock'] - age
                        ok = admission.quiet_pair(9, -270, 131, pair, now)
                        self.assertEqual(ok, age < 49125)

    def test_quiet_absolute_limit_and_strict_quarter_threshold(self):
        pair = [reading(0), reading(1)]
        for sign in (-1, 1):
            pair[1][1]['z'] = -270 + sign * 16
            self.assertTrue(admission.quiet_pair(9, -270, 65, pair, 1.0031))
            self.assertFalse(admission.quiet_pair(9, -270, 64, pair, 1.0031))
            pair[1][1]['z'] = -270 + sign * 17
            self.assertFalse(admission.quiet_pair(9, -270, 131, pair, 1.0031))

    def test_only_last_frame_may_be_short(self):
        first, last = reading(0)[1], reading(10)[1]
        stop = dict(stream=65535, oid=4, frames=2, faults=0,
                    possible_overflows=0)
        word = bytes.fromhex('03ffffff')
        frames = [dict(sequence=i, oid=4, data=word * 12) for i in range(2)]
        raw = admission.check_stream(65535, frames, stop, first, last)
        self.assertEqual(raw, [0x03ffffff] * 24)
        for i, data in [(0, word * 11), (1, b''), (1, word * 13),
                        (1, word + bytes.fromhex('04000000'))]:
            with self.subTest(frame=i, size=len(data)):
                damaged = frames.copy()
                damaged[i] = dict(frames[i], data=data)
                self.assertRaises(ValueError, admission.check_stream, 65535,
                                  damaged, stop, first, last)

    def test_rate_limits_and_temperature_span_across_windows(self):
        blocks = windows()
        blocks[0]['raw'] = [33000000, 33000001] * 92 + [33000000]
        blocks[1]['raw'] = [33000000, 33000001] * 105
        blocks[-1]['board_c'] = [14.75] * 3
        self.assertEqual(admission.relative_zero(18, blocks)['samples'], 795)
        for i, ticks in [(0, 1), (1, -1)]:
            # Half-second windows at 370 and 420 Hz, then one tick outside.
            bad = blocks.copy()
            bad[i] = dict(blocks[i], end=blocks[i]['end'] + ticks)
            self.assertRaises(ValueError, admission.relative_zero, 18, bad)
        blocks[-1]['board_c'] = [14.751] * 3
        self.assertRaises(ValueError, admission.relative_zero, 18, blocks)


class RelativeSweepBoundaries(unittest.TestCase):
    def test_center_scatter_uses_both_adjacent_slopes(self):
        data = example()
        for batch in ('fit', 'holdout'):
            for direction in ('approach', 'release'):
                for z, _, words in data[batch][direction]:
                    if z > 0:
                        # Halve the raw counts per mm on the right.
                        words[:] = [w + int(z * 5000) for w in words]
        # One repeat 20 counts off the median costs 0.004 mm on the right.
        data['fit']['approach'][1][2][-1] = 33000020
        data['limit_mm'] = .006
        result = eddy_reference.audit(data)
        self.assertAlmostEqual(result['fit_spread_mm'], .004)
        self.assertEqual(result['budget_used_mm'], data['limit_mm'])
        data['limit_mm'] = math.nextafter(.006, 0.)
        self.assertRaises(ValueError, eddy_reference.audit, data)

    def test_touching_uncertainty_intervals_are_not_independent(self):
        data = example()
        data['limit_mm'] = 1.
        data['uncertainty_mm'] = math.nextafter(.25, 0.)
        self.assertFalse(eddy_reference.audit(data)['motion_authorized'])
        data['uncertainty_mm'] = .25
        self.assertRaises(ValueError, eddy_reference.audit, data)
