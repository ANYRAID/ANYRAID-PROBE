# Stationary USB trial evidence tests.
#
# This file may be distributed under the terms of the GNU GPLv3 license.
import unittest
from host.admission import calibrate, check_stream, drive_code
from host.admission import quiet_pair, relative_zero, TICKS


def reading(n):
    t = 1. + n * .0025
    tick = int(t * TICKS)
    data = dict(session=9, active=1, ready=1, clock=0, reason=0, fault=0,
                z=-269, last_unquiet=0, samples=8+2*n, quiet=8,
                sample_clock=tick, query_clock=tick+12000)
    data.update({'#sent_time': t+.0001, '#receive_time': t+.0005})
    return t, data


def windows():
    return [dict(raw=[33000000+i, 33000001+i]*100, quiet=True, drive=18,
                 start=TICKS*(1+i), end=TICKS*(1+i)+TICKS//2,
                 faults=0, rejected=0, overflows=0, board_c=[14., 14.1, 14.2])
            for i in range(4)]


class TestAdmission(unittest.TestCase):
    def test_pair(self):
        pair = [reading(0), reading(1)]
        self.assertTrue(quiet_pair(9, -270, 131, pair, 1.0031))
        self.assertFalse(quiet_pair(9, -270, 131, pair, 1.005))
        self.assertFalse(quiet_pair(9, -270, 131, pair[:1], 1.0031))
        self.assertFalse(quiet_pair(9, -270, 131, pair[::-1], 1.0031))
        for key, value in [('session', 8), ('samples', 8), ('active', 0),
                           ('reason', 1), ('clock', 1), ('fault', 1),
                           ('ready', 0), ('quiet', 7), ('z', -139),
                           ('sample_clock', TICKS), ('query_clock', 0),
                           ('#sent_time', 1.), ('#receive_time', float('nan'))]:
            pair = [reading(0), reading(1)]
            pair[1][1][key] = value
            self.assertFalse(quiet_pair(9, -270, 131, pair, 1.0031), key)

    def test_inconsistent_clocks(self):
        for updates in [dict(query_clock=25*TICKS,
                             sample_clock=25*TICKS-12000, samples=20000),
                        dict(samples=20000), dict(last_unquiet=1),
                        dict(query_clock=30*TICKS, sample_clock=30*TICKS)]:
            pair = [reading(0), reading(1)]
            pair[1][1].update(updates)
            self.assertFalse(quiet_pair(9, -270, 131, pair, 1.0031))

    def test_drive(self):
        low = [(0x48, 33000000)] * 12
        high = [(0x408, 33000000 | (1 << 28))] * 12
        under = [(0x208, 33000000 | (1 << 28))] * 12
        good = [(20, high), (19, low), (18, low), (17, under)]
        self.assertEqual(drive_code(good), 18)
        for bad in [good[:3], good[1:], good + [(16, high)],
                    good[:2] + [(18, under)], good[:3] + [(17, low)],
                    [(20, low)] + good[1:], [(20, high+low)] + good[1:],
                    [(20, [(0x48, 0x10000010)] * 12)] + good[1:]]:
            self.assertRaises(ValueError, drive_code, bad)

    def test_cycle(self):
        def survey(c):
            status = {20: 0x408, 17: 0x208}.get(c, 0x48)
            word = 33000000 | ((1 << 28) if status != 0x48 else 0)
            return c, [(status, word)]*16
        refs = []
        def acquire(c, n, ref):
            refs.append(ref)
            return windows()[n]
        result, blocks = calibrate(survey, acquire)
        self.assertEqual(result['drive'], 18)
        self.assertEqual(refs[:3], [None]*3)
        self.assertEqual(refs[3]['zero_hz'], result['zero_hz'])
        self.assertRaises(ValueError, calibrate, survey,
                          lambda c, n, ref: blocks[0])

    def test_stream(self):
        first, final = reading(0)[1], reading(10)[1]
        stop = dict(stream=1, oid=4, frames=2, faults=0, possible_overflows=0)
        word = (33000000).to_bytes(4, 'big')
        frames = [dict(oid=4, sequence=0, data=word*12),
                  dict(oid=4, sequence=1, data=word*2)]
        self.assertEqual(check_stream(1, frames, stop, first, final),
                         [33000000]*14)
        for changes in [dict(faults=1), dict(stream=2), dict(frames=1),
                        dict(possible_overflows=1)]:
            self.assertRaises(ValueError, check_stream, 1, frames,
                              dict(stop, **changes), first, final)
        for changes in [dict(sequence=2), dict(oid=3), dict(data=word[:3]),
                        dict(data=word + bytes(4))]:
            bad = [frames[0], dict(frames[1], **changes)]
            self.assertRaises(ValueError, check_stream, 1, bad,
                              stop, first, final)
        self.assertRaises(ValueError, check_stream, 1, frames, stop,
                          first, dict(final, last_unquiet=10))

    def test_zero(self):
        data = windows()
        initial = relative_zero(18, data[:3])
        data[-1]['raw'] = [33000100, 33000101]*100
        final = relative_zero(18, data)
        self.assertEqual(final['zero_hz'], initial['zero_hz'])
        self.assertGreater(final['delta_hz'][-1], 0)
        self.assertRaises(ValueError, relative_zero, 18, data[:2])
        for key, value in [('drive', 19), ('faults', 1), ('quiet', False),
                           ('rejected', 1),
                           ('overflows', 1), ('raw', [0x10000001]*200),
                           ('raw', [33000000]*200),
                           ('raw', [33001000, 33001001]*100), ('start', 1),
                           ('board_c', [14., 15., 14.])]:
            data = windows()
            data[-1][key] = value
            self.assertRaises(ValueError, relative_zero, 18, data)


if __name__ == '__main__':
    unittest.main()
