#!/usr/bin/env python3
"""Verify conditional firmware selection and the readback sequence without USB."""
from contextlib import ExitStack
import json
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import Mock, patch

import capture
import fallback as fw
import hil_pow_classic

OLD = ("12345678", "ABCDEF01")
IDLE = "RUNTIME=NONE SERVICE=CLOSED UI=CALCULATOR RUN=0 USB_DISK=0 TERMINAL=RAW BOOTS=42"


def status(pair, counters=True):
    build, crc = pair
    wide = " LCD_SPLIT0=0 LCD_SPLIT12=0 LCD_WIDE_FEED=4 LCD_WIDE_CLOSE_US=0" if counters else ""
    return f"{IDLE} BUILD={build} EXPECTED={crc} ACTUAL={crc} FIRMWARE_CRC=valid{wide}\n"


class FallbackTest(unittest.TestCase):
    def setUp(self):
        self.ctx = ExitStack()
        self.addCleanup(self.ctx.close)
        self.root = Path(self.ctx.enter_context(tempfile.TemporaryDirectory()))
        self.commands = []
        self.before = Mock(data=bytearray())
        self.after = Mock(data=bytearray())
        self.before.status.return_value = status(OLD)
        self.after.status.return_value = status(fw.TARGET)
        self.ctx.enter_context(patch.object(fw, "check_files", return_value={"crc": fw.CRC}))
        self.locate = self.ctx.enter_context(patch.object(hil_pow_classic, "locate", return_value={"locationID": 135}))
        self.connect = self.ctx.enter_context(patch.object(hil_pow_classic, "connect", side_effect=[self.before, self.after]))
        self.identity = self.ctx.enter_context(patch.object(fw.hil, "identity"))
        self.picotool = self.ctx.enter_context(patch.object(fw.subprocess, "run", side_effect=self.pico))
        self.info = f"  flash id: 0x{fw.UID.lower()}\n"
        self.fail_verify = False

    def pico(self, command, **kwargs):
        self.assertEqual(command[-2:], ["--ser", fw.UID])
        self.commands.append(command[1])
        if self.fail_verify and command[1] == "verify":
            raise subprocess.CalledProcessError(1, command)
        return Mock(stdout=self.info if command[1] == "info" else "OK\n")

    def ensure(self, source=OLD, evidence=None):
        return fw.install(self.root, source, self.root / "logs", evidence)

    def test_correct_tuple_skips_flash_even_without_idle_counters(self):
        self.before.status.return_value = status(fw.TARGET, counters=False)
        self.assertEqual(self.ensure(fw.TARGET)["action"], "reused")
        self.before.send.assert_called_once_with(b"\x1e")
        self.picotool.assert_not_called()

    def test_mismatch_and_verified_install(self):
        self.assertEqual(self.ensure()["action"], "installed")
        self.assertEqual(self.commands, ["info", "load", "verify", "reboot"])
        self.assertEqual(self.locate.call_args_list[-1].args, (*fw.BOOTSEL, 135))
        self.assertEqual(self.connect.call_args_list[-1].args[:-1], (*fw.NATIVE, 135))
        self.assertEqual(self.picotool.call_args_list[1].args[0][2:4], ["-v", str(self.root / fw.UF2)])
        self.assertEqual(self.picotool.call_args_list[2].args[0][2], str(self.root / fw.BIN))
        self.assertEqual(self.identity.call_count, 2)

    def test_unexpected_source_or_active_session_aborts_before_commands(self):
        for text in (status(fw.TARGET), status(OLD).replace("RUN=0", "RUN=1"),
                     status(OLD).replace("ACTUAL=ABCDEF01", "ACTUAL=11111111")):
            with self.subTest(text=text), self.assertRaises(ValueError):
                fw.choose(text, OLD)
        self.before.status.return_value = status(fw.TARGET)
        with self.assertRaises(ValueError):
            self.ensure()
        self.before.send.assert_not_called()
        self.picotool.assert_not_called()

    def test_wrong_rom_uid_or_duplicate_id_prevents_load(self):
        self.assertNotEqual(fw.flash_id(self.info * 2), [fw.UID])
        self.info = "  flash id: 0x1234\n"
        with self.assertRaisesRegex(ValueError, "Flash ID"):
            self.ensure()
        self.assertEqual(self.commands, ["info"])

    def test_wrong_native_uid_prevents_bootsel(self):
        self.identity.side_effect = ValueError("wrong Pico UID")
        with self.assertRaisesRegex(ValueError, "UID"):
            self.ensure()
        self.picotool.assert_not_called()
        self.before.send.assert_not_called()

    def test_failed_readback_leaves_bootsel(self):
        self.fail_verify = True
        with self.assertRaises(subprocess.CalledProcessError):
            self.ensure()
        self.assertEqual(self.commands, ["info", "load", "verify"])
        self.after.status.assert_not_called()

    def test_post_reboot_wrong_native_crc_fails(self):
        self.after.status.return_value = status(OLD)
        with self.assertRaisesRegex(ValueError, "post-write"):
            self.ensure()

    def test_same_tuple_uses_direct_evidence_from_the_same_boot(self):
        live = status(fw.TARGET).replace("RUNTIME=NONE", "RUNTIME=APP")
        live += f" PATH=[{capture.APP}] LCD_FRAME_CRC=34129171"
        port = Mock(data=bytearray())
        port.status.return_value = live
        port.wait.side_effect = TimeoutError
        with self.assertRaises(TimeoutError):
            capture.capture_packet(port, self.root)
        evidence = json.loads((self.root / "wsp4-missing.json").read_text())
        self.before.status.return_value = status(fw.TARGET)
        self.assertEqual(self.ensure(fw.TARGET, evidence)["action"], "installed")
        with self.assertRaisesRegex(ValueError, "live boot"):
            fw.choose(status(fw.TARGET).replace("BOOTS=42", "BOOTS=43"), fw.TARGET, evidence)

    def test_busy_or_unverified_screen_does_not_authorize_flash(self):
        port = Mock(data=bytearray())
        port.status.return_value = status(fw.TARGET).replace("RUNTIME=NONE", "RUNTIME=APP") + \
            f" PATH=[{capture.APP}] LCD_FRAME_CRC=34129171"
        port.wait.return_value = b"WSP_BUSY\n"
        self.assertIsNone(capture.wsp4_failure(port))
        port.status.return_value = status(fw.TARGET)
        port.wait.side_effect = TimeoutError
        self.assertIsNone(capture.wsp4_failure(port))
        self.assertFalse((self.root / "wsp4-missing.json").exists())


if __name__ == "__main__":
    unittest.main()
