# Offline tests for the trial LDC1612 sample admission rules.
#
# This file may be distributed under the terms of the GNU GPLv3 license.
import os, sys, unittest
from unittest.mock import Mock, call, patch

sys.path.insert(0, os.path.join(os.environ['PROBE_BUILD'], 'klippy'))
with patch.dict(sys.modules, mcu=Mock()):
    from extras import ldc1612


def sensor(trial):
    ld = ldc1612.LDC1612.__new__(ldc1612.LDC1612)
    ld.mcu = Mock()
    ld.mcu.get_constants.return_value = {'PROBE_TRIAL_SECONDS': 30} \
        if trial else {}
    ld.mcu.get_enumerations.return_value = {}
    ld.mcu.is_fileoutput.return_value = True
    ld.printer = Mock(command_error=ValueError)
    ld.i2c = Mock()
    ld.ffreader = Mock()
    ld.ffreader.get_last_overflows.return_value = 0
    ld.calibration = Mock()
    ld.dccal = Mock()
    ld.dccal.get_drive_current.return_value = 19
    ld.name, ld.oid, ld.data_rate = 'probe', 3, 400
    ld.clock_freq, ld.sensor_div, ld.freq_conv = 24000000, 1, 1.
    ld.set_reg = Mock()
    ld._build_config()
    ld._start_measurements()
    return ld


class TestTrialData(unittest.TestCase):
    def test_clean(self):
        for trial in (False, True):
            ld = sensor(trial)
            mask = 0xf8fd if trial else 0xf801
            self.assertIn(call(ldc1612.REG_ERROR_CONFIG, mask),
                          ld.set_reg.call_args_list)
            self.assertIn(call(ldc1612.REG_CONFIG, 0x1681 if trial else 0x1601),
                          ld.set_reg.call_args_list)
            ld.ffreader.pull_samples.return_value = [(1., 1), (2., 0x03ffffff)]
            msg = ld._process_batch(0.)
            ld.calibration.apply_calibration.assert_called_once_with(
                [(1., 1., 999.9), (2., 67108863., 999.9)])
            self.assertEqual(msg['errors'], 0)

    def test_rejected_words(self):
        words = [0, 0x04000000, 0x0fffffff, 0xffff0000, 0xffff0003]
        words += [(bits << 28) | 123 for bits in range(1, 16)]
        for word in words:
            with self.subTest(raw=hex(word)), self.assertLogs(level='ERROR'):
                ld = sensor(True)
                samples = [(1., 12), (2., word), (3., 34)]
                ld.ffreader.pull_samples.return_value = samples
                with self.assertRaises(ValueError):
                    ld._process_batch(0.)
                self.assertEqual(samples, [(1., 12., 999.9), (3., 34., 999.9)])
                self.assertEqual(ld.last_error_count, 1)
                # A clean later batch cannot rehabilitate this acquisition.
                ld.ffreader.pull_samples.return_value = [(4., 56)]
                with self.assertRaises(ValueError):
                    ld._process_batch(0.)
                ld.calibration.apply_calibration.assert_not_called()

    def test_overflow(self):
        ld = sensor(True)
        ld.ffreader.pull_samples.return_value = [(1., 12)]
        ld.ffreader.get_last_overflows.return_value = 1
        with self.assertRaises(ValueError):
            ld._process_batch(0.)
        ld.calibration.apply_calibration.assert_not_called()

    def test_ordinary(self):
        ld = sensor(False)
        ld.ffreader.pull_samples.return_value = [(1., 0x1000002a),
                                                 (2., 0xffff0000)]
        with self.assertLogs(level='ERROR'):
            msg = ld._process_batch(0.)
        self.assertEqual(msg['errors'], 2)
        self.assertEqual(msg['data'], [(1., 42., 999.9)])
        ld.calibration.apply_calibration.assert_called_once_with(msg['data'])


if __name__ == '__main__':
    unittest.main()
