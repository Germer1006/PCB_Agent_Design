import tempfile
import unittest
from pathlib import Path
from zipfile import ZipFile

from D.handoff import DEFAULT_DESIGN, check_handoff, read_pad_nets


class HandoffTest(unittest.TestCase):
    def test_a_snapshot_is_valid_for_preview_and_stays_blocked_for_power(self):
        report = check_handoff(DEFAULT_DESIGN)
        self.assertEqual(report["profile"], "isolated_preview")
        self.assertFalse(report["power_ready"])

    def test_net_attribute_is_inherited_until_deleted(self):
        source = """%TO.P,U1,20*%
%TO.N,/VDDA*%
X0Y0D03*
%TO.P,U1,21*%
X0Y1D03*
%TD*%
%TO.P,U1,22*%
X0Y2D03*
"""
        pads = read_pad_nets(source)
        self.assertEqual(pads[("U1", "20")], {"/VDDA"})
        self.assertEqual(pads[("U1", "21")], {"/VDDA"})
        self.assertNotIn(("U1", "22"), pads)

    def test_gerber_mismatch_rejects_the_candidate(self):
        with tempfile.TemporaryDirectory() as directory:
            archive = Path(directory) / "mismatch.zip"
            with ZipFile(archive, "w") as gerber:
                gerber.writestr("test-F_Cu.gtl", "%TF.FileFunction,Copper,L1,Top*%\n"
                                "%TO.P,U1,30*%\n%TO.N,/MISMATCH*%\nX0Y0D03*\n")
            with self.assertRaisesRegex(ValueError, r"U1\.30 expected /PWM_SW"):
                check_handoff(DEFAULT_DESIGN, archive)
