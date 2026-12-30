# Offline check of a temporary probe dictionary and host admission.
#
# This file may be distributed under the terms of the GNU GPLv3 license.
import json, os, sys
from unittest.mock import Mock, patch

sys.path.insert(0, os.path.join(os.environ['PROBE_BUILD'], 'klippy'))
import msgproto
with patch.dict(sys.modules, serialhdl=Mock(), chelper=Mock(), pins=Mock(),
                clocksync=Mock()):
    import mcu


def check_dictionary(raw):
    parser = msgproto.MessageParser()
    parser.process_identify(raw, decompress=False)
    cfg = parser.get_constants()
    assert cfg['MCU'] == 'stm32f042x6'
    assert cfg['PROBE_TRIAL_SECONDS'] == 30
    assert cfg['RESERVE_PINS_USB'] == 'PA9,PA10'
    assert cfg['CLOCK_FREQ'] == 48000000
    commands = {c.split()[0] for c in json.loads(raw)['commands']}
    forbidden = ('config_stepper', 'stepper_stop_on_trigger', 'queue_step',
                 'reset_step_clock', 'config_spi_without_cs',
                 'config_spi_shutdown', 'debug_write', 'config_endstop',
                 'analog_in_attach_trigger_analog', 'config_digital_out',
                 'config_ldc1612_with_intb', 'i2c_set_sw_bus', 'spi_set_sw_bus')
    assert commands.isdisjoint(forbidden)
    assert commands.issuperset(('adxl345_guard', 'query_adxl345_guard',
                                'config_ldc1612', 'config_analog_in',
                                'set_pwm_out', 'trsync_set_timeout'))
    parser.lookup_command(
        'ldc1612_rejected oid=%c sequence=%hu index=%c errors=%c raw=%u')
    parser.lookup_command(
        'ldc1612_stopped oid=%c stream=%hu frames=%hu'
        ' possible_overflows=%hu faults=%hu')
    state = parser.lookup_command(
        'adxl345_guard_state oid=%c session=%u active=%c reason=%c'
        ' fault=%c clock=%u samples=%u z=%i quiet=%c sample_clock=%u'
        ' ready=%c query_clock=%u last_unquiet=%u')
    size = len(state.msgid_bytes) + sum(p.max_length for p in state.param_types)
    assert size < msgproto.MESSAGE_MAX - msgproto.MESSAGE_MIN
    return parser


def check_connection(parser, fileoutput):
    board = Mock()
    board.create_oid.return_value = 1
    board.get_constants.side_effect = parser.get_constants
    board.is_fileoutput.return_value = fileoutput

    def lookup(fmt, cq=None):
        parser.lookup_command(fmt)
        return Mock()
    board.lookup_command.side_effect = lookup
    conn = mcu.MCUConnectHelper.__new__(mcu.MCUConnectHelper)
    conn._name, conn._mcu, conn._serial = 'probe', board, Mock()
    conn._attach, conn._attach_file, conn.log_info = Mock(), Mock(), Mock()
    if not fileoutput:
        try:
            conn._mcu_identify()
        except mcu.error as exc:
            assert 'temporary probe test firmware' in str(exc)
        else:
            raise AssertionError("Live probe trial accepted")
        conn._attach.assert_called_once_with()
        board.lookup_command.assert_not_called()
        conn._serial.register_response.assert_not_called()
        return
    conn._mcu_identify()
    conn._attach_file.assert_called_once_with()
    board.lookup_command.assert_called_once_with('emergency_stop')
    mcu.chelper.get_ffi.return_value = (Mock(), Mock())
    sync = mcu.MCU_trsync(board, Mock())
    sync._build_config()
    assert sync._stepper_stop_cmd is None
    sync = mcu.MCU_trsync(board, Mock())
    sync.add_stepper(Mock())
    try:
        sync._build_config()
    except msgproto.error as exc:
        assert 'Unknown command: stepper_stop_on_trigger' in str(exc)
    else:
        raise AssertionError("Local stepper accepted")


if __name__ == '__main__':
    if not __debug__ or len(sys.argv) != 2:
        raise SystemExit("Run with python3 probe_trial.py out/klipper.dict")
    with open(sys.argv[1], 'rb') as f:
        parser = check_dictionary(f.read())
    for mode in (False, True):
        check_connection(parser, mode)
    print("Temporary probe dictionary and host admission checks passed")
