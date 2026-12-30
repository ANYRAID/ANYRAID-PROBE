# Stationary USB trial checks. No device access or motion permission.
#
# This file may be distributed under the terms of the GNU GPLv3 license.
import math, statistics

TICKS = 48000000
HZ = 24000000. / (1 << 28)


def quiet_pair(session, baseline, threshold, observations, now):
    """Check two independent reads from one bounded F042 session.

    Each item contains the host query start and decoded reply. Count
    the whole transport interval against freshness. A positive result
    says nothing about a different MCU, displacement, or force.
    """
    if (type(session) is not int or not 0 < session <= 0xffffffff
        or type(baseline) is not int or not -4096 <= baseline <= 4095
        or type(threshold) is not int or not 1 <= threshold <= 4095
        or len(observations) != 2 or not math.isfinite(now)):
        return False
    prev = None
    for start, state in observations:
        if not isinstance(state, dict):
            return False
        for k in ('session', 'active', 'reason', 'fault', 'clock', 'samples',
                  'z', 'quiet', 'sample_clock', 'ready', 'query_clock',
                  'last_unquiet'):
            if type(state.get(k)) is not int:
                return False
        sent, rx = state.get('#sent_time'), state.get('#receive_time')
        if not all(type(t) in (int, float) and math.isfinite(t)
                   for t in (start, sent, rx)):
            return False
        if not 0 <= start <= sent < rx <= now:
            return False
        query, tick = state['query_clock'], state['sample_clock']
        if not 0 < tick <= query < 30 * TICKS:
            return False
        error = abs(state['z'] - baseline)
        if (state['session'] != session or state['active'] != 1
            or state['ready'] != 1 or state['quiet'] != 8
            or state['reason'] or state['fault'] or state['clock']
            or not 8 <= state['samples'] <= 25000
            or not 0 <= state['last_unquiet'] <= state['samples'] - 8
            or not -4096 <= state['z'] <= 4095
            or error > 16 or error * 4 >= threshold
            or (query - tick) / TICKS + (rx - start) >= .002):
            return False
        if prev:
            last_start, last_rx, last = prev
            elapsed = (query - last['query_clock']) / TICKS
            # Each board snapshot must lie inside its host request.
            # Allow 1000 ppm clock mismatch and two ticks of rounding.
            if not ((start-last_rx)*.999 - 2./TICKS <= elapsed
                    <= (rx-last_start)*1.001 + 2./TICKS):
                return False
            count = state['samples'] - last['samples']
            sample_dt = (tick - last['sample_clock']) / TICKS
            if abs(count - 800. * sample_dt) > 2.:
                return False
            if (last_rx > start or now - last_rx >= .010
                or count <= 0 or state['last_unquiet'] != last['last_unquiet']
                or tick <= last['query_clock']
                or (query - tick) / TICKS + (now - start) >= .002):
                return False
        prev = start, rx, state
    return True


def drive_code(survey):
    """Require both amplitude boundaries and adjacent clean drive codes.

    Each row contains the actual drive readback and STATUS/DATA pairs.
    Only diagnostic sweeps can use high or low amplitude warnings.
    """
    clean = []
    high = low = False
    for n, (code, pairs) in enumerate(survey):
        if (type(code) is not int or code != 20 - n or code < 16
            or len(pairs) < 12):
            raise ValueError("Invalid sweep")
        flags = set()
        for status, word in pairs:
            if (type(status) is not int or type(word) is not int
                or status not in (0x48, 0x408, 0x448, 0x208, 0x248)
                or not 0 < word < 0x20000000
                or not 0 < (word & 0xfffffff) <= 0x03ffffff
                or bool(status & 0x600) != bool(word & 0x10000000)):
                raise ValueError("Ambiguous drive status")
            flags.add(status & 0x600)
        if len(flags) != 1:
            raise ValueError("Intermittent drive error")
        flag, = flags
        if flag == 0x400 and not clean and not low:
            high = True
        elif flag == 0x200 and clean:
            low = True
        elif not flag and high and not low:
            clean.append(code)
        else:
            raise ValueError("Drive order")
    if not low or len(clean) < 2:
        raise ValueError("No bracketed drive margin")
    # At an even width, prefer the lower of the two central codes.
    return clean[len(clean) // 2]


def check_stream(index, frames, stop, before, after):
    """Validate the trial tail, flags and uninterrupted quiet history."""
    if (not frames or type(index) is not int or not 0 < index <= 65535
        or stop['stream'] != index or stop['frames'] != len(frames)
        or stop['faults'] != 0 or stop['possible_overflows'] != 0):
        raise ValueError("Missing or faulty stop report")
    if (before['session'] != after['session'] or not before['ready']
        or not after['ready'] or after['samples'] <= before['samples']
        or before['last_unquiet'] != after['last_unquiet']):
        raise ValueError("Interrupted quiet history")
    words = []
    for n, frame in enumerate(frames):
        data = frame['data']
        if (frame['sequence'] != n or frame['oid'] != stop['oid']
            or n < len(frames) - 1 and len(data) != 48
            or not 0 < len(data) <= 48 or len(data) % 4):
            raise ValueError("Damaged or incomplete sample sequence")
        words.extend(int.from_bytes(data[i:i+4], 'big')
                     for i in range(0, len(data), 4))
    if not all(0 < w <= 0x03ffffff for w in words):
        raise ValueError("Invalid sample in stream")
    return words


def relative_zero(code, blocks):
    """Calibrate a stationary relative signal and freeze for validation.

    Caller owns a fresh stationary session. No tracking during approach.
    The first two windows train, later windows only test the frozen zero.
    """
    if type(code) is not int or not 16 <= code <= 19 or len(blocks) < 3:
        raise ValueError("Missing stationary evidence")
    windows, temperatures = [], []
    end = 0
    for b in blocks:
        if (any(type(b[k]) is not int for k in
                ('drive', 'start', 'end', 'overflows', 'rejected'))
            or b['drive'] != code or b['start'] <= end
            or not 0 < b['start'] < b['end'] < 30 * TICKS
            or b['overflows'] != 0 or b['rejected'] != 0
            or type(b['faults']) is not int or b['faults'] != 0
            or b['quiet'] is not True):
            raise ValueError("Invalid window")
        end = b['end']
        raw = b['raw']
        if (len(raw) < 120 or not all(type(v) is int
                                    and 0 < v <= 0x03ffffff for v in raw)):
            raise ValueError("Invalid conversion")
        if min(raw) == max(raw):
            raise ValueError("Unchanging conversion")
        if not 370 <= len(raw) * TICKS / (end - b['start']) <= 420:
            raise ValueError("Sample time")
        temps = b['board_c']
        if len(temps) < 3 or not all(type(v) in (int, float)
                                     and -10 < v < 45 for v in temps):
            raise ValueError("Missing board temperature")
        temperatures.extend(temps)
        windows.append([v * HZ for v in raw])
    if max(temperatures) - min(temperatures) > .75:
        raise ValueError("Temperature changed")
    train = windows[0] + windows[1]
    zero = statistics.median(train)
    mad = statistics.median(abs(v - zero) for v in train)
    # Trial screening limits in Hz. Never a contact or Z threshold.
    band = max(50., 6. * 1.4826 * mad)
    if band > 150. or not 2750000 < zero < 3000000:
        raise ValueError("No stable baseline")
    residuals = [statistics.median(w) - zero for w in windows]
    if (max(map(abs, residuals)) > band / 2.
        or any(abs(v - zero) > band for w in windows for v in w)):
        raise ValueError("Unstable reference")
    return dict(drive=code, zero_hz=zero, mad_hz=mad, band_hz=band,
                delta_hz=residuals, board_c=statistics.median(temperatures),
                samples=sum(map(len, windows)),
                noise_hz=statistics.pstdev(train))


def calibrate(survey, acquire):
    """One bounded calibration. Only the callbacks may perform I/O.

    survey(code) returns the read-back code and diagnostic pairs.
    acquire(code, index, reference) returns one new stationary block.
    No old reference may be substituted after a failure.
    """
    rows = [survey(code) for code in (20, 19, 18, 17)]
    code = drive_code(rows)
    blocks = [acquire(code, n, None) for n in range(3)]
    initial = relative_zero(code, blocks)
    blocks.append(acquire(code, 3, initial.copy()))
    result = relative_zero(code, blocks)
    if any(result[k] != initial[k] for k in ('zero_hz', 'band_hz', 'noise_hz')):
        raise ValueError("Reference changed during validation")
    return result, blocks
