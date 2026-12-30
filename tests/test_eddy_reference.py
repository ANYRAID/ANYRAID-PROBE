# Synthetic sweeps for the offline relative displacement calculation.
#
# This file may be distributed under the terms of the GNU GPLv3 license.
import json
import unittest
from host.eddy_reference import audit, unique


def example(offset=0):
    def row(delta, direction):
        raw = int(33000000 - 10000 * delta) + direction
        return [offset + delta, 14.3, [raw - 1, raw, raw + 1]]

    def batch(name, positions):
        return dict(batch=name, setup='synthetic', drive=19,
                    errors=0, overflows=0,
                    approach=[row(z, 1) for z in reversed(positions)],
                    release=[row(z, -1) for z in positions])

    return dict(displacement_source='measured:synthetic', cold_c=14,
                uncertainty_mm=0.001, limit_mm=0.01,
                fit=batch('A', [-1, 0, 1]),
                holdout=batch('B', [-0.5, 0.5]))


class RelativeCurveTest(unittest.TestCase):
    def reject(self, data):
        with self.assertRaises(ValueError):
            audit(data)

    def test_signed_and_translation_invariant(self):
        result = audit(example())
        self.assertEqual(result, audit(example(123)))
        self.assertEqual(result['knots_raw_delta_mm'],
                         [(33010000, -1), (33000000, 0), (32990000, 1)])
        self.assertAlmostEqual(result['holdout_max_mm'], 0.0002)
        self.assertAlmostEqual(result['budget_used_mm'], 0.0022)
        self.assertFalse(result['temperature_compensation'])
        self.assertFalse(result['motion_authorized'])

    def test_missing_reference(self):
        for field in example():
            data = example()
            del data[field]
            self.reject(data)
        for source in ('', 'measured:', 'drive', 'frequency'):
            data = example()
            data['displacement_source'] = source
            self.reject(data)
        with self.assertRaises(ValueError):
            json.loads('{"drive":19,"drive":20}', object_pairs_hook=unique)

    def test_stream_identity_and_quality(self):
        for key, value in [('batch', ' A '), ('drive', 18), ('drive', True),
                           ('setup', 'changed'), ('errors', 1),
                           ('overflows', 1), ('approach', []),
                           ('release', [])]:
            data = example()
            data['holdout'][key] = value
            self.reject(data)

    def test_reject_one_bad_word_before_fitting(self):
        for block in ('fit', 'holdout'):
            for word in (0, -1, True, 0x04000000, 0x10000001, 0x20000001,
                         0x40000001, 0x80000001, 0xffff0000):
                data = example()
                data[block]['release'][0][2][1] = word
                self.reject(data)

    def test_invalid_position_or_temperature(self):
        for index, value in [(0, None), (0, float('inf')), (1, None),
                             (1, 13.9), (1, 15), (1, float('nan'))]:
            data = example()
            data['fit']['approach'][0][index] = value
            self.reject(data)

    def test_motion_required(self):
        for field, value in [(0, 0), (2, [33000000] * 3)]:
            data = example()
            for name in ('approach', 'release'):
                for row in data['fit'][name]:
                    row[field] = value
            self.reject(data)
        data = example()
        data['fit']['release'].reverse()
        self.reject(data)
        data = example()
        data['fit']['release'].append([2, 14, [32980000] * 3])
        self.reject(data)

    def test_holdout_coverage_and_order(self):
        for position in (0, 1.5, -0.25):
            data = example()
            for side, idx in [('approach', 0), ('release', 1)]:
                row = data['holdout'][side][idx]
                row[0] = position
                row[2] = [int(33000000 - 10000 * position)] * 3
            self.reject(data)
        data = example()
        data['holdout']['release'][0][2][0] = 32990000
        self.reject(data)

    def test_reject_large_error_even_when_median_matches(self):
        for name in ('fit', 'holdout'):
            data = example()
            data[name]['approach'][0][2][-1] += 500
            self.reject(data)
        for limit in (0, 0.002, float('inf'), True):
            data = example()
            data['limit_mm'] = limit
            self.reject(data)


if __name__ == '__main__':
    unittest.main()
