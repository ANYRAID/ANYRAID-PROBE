# Offline audit of cold, fixed-drive LDC1612 relative displacement.
#
# This file may be distributed under the terms of the GNU GPLv3 license.
"""Read one JSON file. See test_eddy_reference.py for a synthetic example.

For future authorized sweeps, bin by measured motion on a shared relative
axis (positive away from the target). Include timing and binning uncertainty.
The setup ID binds board, firmware, registers, target and fixture. Verify
the motion record and predeclared budget separately. No printer connection,
absolute distance, thermal correction or machine coordinates are used.
"""
import argparse
import json
import sys
from math import isfinite
from statistics import median


def require(condition, message):
    if not condition:
        raise ValueError(message)


def fields(obj, names):
    require(isinstance(obj, dict) and set(obj) == set(names.split()),
            'Expected exactly these fields: ' + names)


def number(x):
    return type(x) in (int, float) and isfinite(x)


def identifier(value):
    require(isinstance(value, str) and value.strip(), 'Missing record ID')
    return value.strip()


def sweep(batch, band):
    fields(batch, 'batch setup drive errors overflows approach release')
    identifier(batch['batch'])
    identifier(batch['setup'])
    require(type(batch['drive']) is int and 0 <= batch['drive'] <= 31,
            'Invalid drive code')
    for key in ('errors', 'overflows'):
        require(type(batch[key]) is int and batch[key] == 0,
                'Incomplete or invalid stream: ' + key)
    stations = {}
    for direction in ('approach', 'release'):
        rows = batch[direction]
        require(isinstance(rows, list) and rows, 'Missing ' + direction)
        positions = []
        for row in rows:
            require(isinstance(row, list) and len(row) == 3,
                    'Expected [delta_mm, board_c, raw_words]')
            mm, temp, words = row
            require(number(mm), 'Missing measured displacement')
            require(number(temp) and band <= temp < band + 1,
                    'Missing temperature or outside cold band')
            require(isinstance(words, list) and len(words) >= 3
                    and all(type(w) is int and 0 < w <= 0x03ffffff
                            for w in words), 'Bad or flagged LDC1612 word')
            positions.append(mm)
            stations.setdefault(mm, []).extend(words)
        if direction == 'approach':
            expected = sorted(stations)
            require(positions == expected[::-1], 'Unordered approach')
        else:
            require(positions == expected, 'Unpaired or unordered release')
    return stations


def audit(data):
    fields(data, 'displacement_source cold_c uncertainty_mm limit_mm'
           ' fit holdout')
    source = identifier(data['displacement_source'])
    kind, _, record = source.partition(':')
    require(kind == 'measured' and record.strip(), 'Need measured motion')
    band = data['cold_c']
    require(type(band) is int, 'Expected an integer cold band')
    error, limit = data['uncertainty_mm'], data['limit_mm']
    require(number(error) and number(limit) and 0 < 2 * error < limit,
            'Missing or inadequate error budget')
    a, b = data['fit'], data['holdout']
    fit, check = sweep(a, band), sweep(b, band)
    require(a['batch'].strip() != b['batch'].strip(), 'Repeated batch')
    require(a['drive'] == b['drive'] and a['setup'] == b['setup'],
            'Drive or setup changed')
    require(len(fit) >= 3 and not fit.keys() & check.keys(),
            'Need three fit positions and independent holdout positions')

    # Counts must decrease as the gap increases. Require separation of
    # both directions and all repeats, including the withheld stations.
    stations = dict(fit)
    stations.update(check)
    positions = sorted(stations)
    for x, y in zip(positions, positions[1:]):
        require(y - x > 2 * error and min(stations[x]) > max(stations[y]),
                'Overlapping references or nonmonotonic response')

    knots = [(median(fit[z]), z) for z in sorted(fit)]
    worst, spread = 0., 0.
    pending = set(check)
    for (hi, near), (lo, far) in zip(knots, knots[1:]):
        scale = (far - near) / (hi - lo)
        # Express endpoint scatter in mm using each incident segment.
        # This does not evaluate distances beyond the end knots.
        for raw, z in ((hi, near), (lo, far)):
            spread = max(spread, max(abs(v - raw) for v in fit[z]) * scale)
        inside = [z for z in check if near < z < far]
        require(inside, 'Missing independent holdout in a fit interval')
        for z in inside:
            pending.remove(z)
            for v in check[z]:
                require(lo < v < hi, 'Holdout outside raw interval')
                predicted_delta = (hi - v) * scale
                worst = max(worst, abs(predicted_delta - (z - near)))
    require(not pending, 'Holdout outside displacement range')
    # Charge both reference readings against the declared budget.
    budget = max(worst, spread) + 2 * error
    require(budget <= limit, 'Error budget exceeded (%.9g mm)' % budget)
    zero = knots[len(knots) // 2][1]
    relative = [(raw, z - zero) for raw, z in knots]
    require(all(number(dz) for raw, dz in relative), 'Invalid displacement')
    return dict(drive=a['drive'], setup=a['setup'], cold_c=band,
                displacement_source=source,
                fit_batch=a['batch'], holdout_batch=b['batch'],
                knots_raw_delta_mm=relative, holdout_max_mm=worst,
                fit_spread_mm=spread, budget_used_mm=budget,
                temperature_compensation=False, motion_authorized=False)


def unique(pairs):
    obj = dict(pairs)
    require(len(obj) == len(pairs), 'Duplicate JSON field')
    return obj


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('records', help='JSON file or - for stdin')
    args = parser.parse_args()
    try:
        path = args.records
        with (sys.stdin if path == '-' else open(path, encoding='utf-8')) as f:
            result = audit(json.load(f, object_pairs_hook=unique))
    except (OSError, ValueError, OverflowError) as exc:
        parser.error(str(exc))
    print(json.dumps(result, allow_nan=False, indent=2))
