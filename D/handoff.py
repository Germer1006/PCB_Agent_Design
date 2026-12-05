"""Check the A parameter set against the STM32G431 D preview profile."""

import argparse
from collections import defaultdict
import hashlib
from io import BytesIO
import json
import math
import re
from pathlib import Path
from zipfile import BadZipFile, ZipFile

REPO = Path(__file__).resolve().parents[1]
DEFAULT_DESIGN = REPO / "A" / "outputs" / "r6"
PINS = {
    "PWM_SW": ("PA8", 30, "TIM1_CH1"),
    "VOUT_SENSE": ("PA0", 8, "ADC12_IN1"),
    "IOUT_SENSE": ("PA1", 9, "ADC12_IN2"),
    "VIN_SENSE": ("PA2", 10, "ADC1_IN3"),
    "UART_TX": ("PA9", 31, "USART1_TX"),
    "UART_RX": ("PA10", 32, "USART1_RX"),
}


def sha256(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def read_pad_nets(source):
    """Read the object attributes on KiCad X2 pad flashes in top copper."""
    pads = defaultdict(set)
    pad = net = None
    for line in source.splitlines():
        if line.startswith("%TO.P,") and line.endswith("*%"):
            values = line[6:-2].split(",")
            pad = tuple(values[:2])
        elif line.startswith("%TO.N,") and line.endswith("*%"):
            net = line[6:-2]
        elif line in ("%TD*%", "%TD.P*%"):
            pad = None
            if line == "%TD*%":
                net = None
        elif line == "%TD.N*%":
            net = None
        elif pad and net and line.startswith(("X", "Y")) and line.endswith("D03*"):
            pads[pad].add(net)
    return pads


def check_gerber(path, pin_plan):
    data = path.read_bytes()
    with ZipFile(BytesIO(data)) as archive:
        top = [item for item in archive.infolist() if item.filename.lower().endswith(".gtl")]
        if len(top) != 1 or top[0].file_size > 5_000_000:
            raise ValueError("Expected one KiCad top-copper .gtl file with X2 attributes")
        source = archive.read(top[0]).decode("utf-8-sig")
    if "%TF.FileFunction,Copper,L1,Top*%" not in source:
        raise ValueError("Top copper has no KiCad X2 file-function attribute")
    project = re.search(r"^%TF\.ProjectId,([^*]+)\*%", source, re.M)
    pads = read_pad_nets(source)
    signals = {}
    for signal in (*PINS, "SWDIO", "SWCLK", "NRST"):
        plan = pin_plan[signal]
        pad_number = str(plan["pin_no"])
        observed = pads[("U1", pad_number)]
        if observed != {f"/{signal}"}:
            raise ValueError(f"Gerber U1.{pad_number} expected /{signal}; observed {sorted(observed)}")
        signals[signal] = {"gpio": plan["pin"], "pad": pad_number, "net": f"/{signal}"}
    return {
        "archive": path.name,
        "sha256": hashlib.sha256(data).hexdigest(),
        "project_attribute": project[1] if project else None,
        "copper_file": top[0].filename,
        "matched_u1_signal_pads": signals,
        "related_pad_labels": {f"{ref}.{pin}": sorted(pads.get((ref, pin), []))
                               for ref, pin in (("U1", "20"), ("U1", "21"), ("U2", "6"),
                                                ("TP2", "1"), ("R9", "1"), ("R9", "2"))},
    }


def check_handoff(directory, gerber=None):
    spec_path = directory / "design_spec.json"
    header_path = directory / "boost_params.h"
    spec = json.loads(spec_path.read_text(encoding="utf-8"))
    header = header_path.read_text(encoding="utf-8")
    revision = re.search(r"/\* revision ([\w.-]+);", header)
    if not revision or revision[1] != spec["revision"]:
        raise ValueError("A design_spec and boost_params.h must have the same current-format revision")
    if spec["schema"] != "boost-design-spec/1" or spec["topology"]["type"] != "async_boost":
        raise ValueError("D preview supports A boost-design-spec/1 asynchronous Boost")
    mcus = [part["mpn"] for part in spec["components"] if part["role"] == "mcu"]
    if mcus != ["STM32G431CBT6"]:
        raise ValueError("The D preview target is STM32G431CBT6")
    for signal, (name, number, peripheral) in PINS.items():
        pin = spec["mcu_pin_plan"][signal]
        if (pin["pin"], pin["pin_no"]) != (name, number) or not pin["function"].startswith(peripheral):
            raise ValueError(f"{signal} does not match the compiled preview pin map")

    control = spec["control"]
    protection = spec["protection"]
    requirements = {item["source_field"]: item["source_value"] for item in spec["requirements"]}
    sensing = spec["sensing"]
    adc_max = 2 ** sensing["adc_bits"] - 1
    adc_volts = sensing["adc_vref_v"] / adc_max
    expected = {
        "PWM_FSW_HZ": control["f_pwm_hz"],
        "PWM_TIM_CLK_HZ": 170_000_000,
        "PWM_ARR": control["pwm_arr"],
        "PWM_CCR_MAX": control["pwm_ccr_max"],
        "CTRL_FREQ_HZ": control["f_ctrl_hz"],
        "CTRL_TS_S": 1 / control["f_ctrl_hz"],
        "TIM1_RCR": control["tim1_rcr"],
        "ADC_FULL_SCALE": adc_max,
        "ADC_VREF_V": sensing["adc_vref_v"],
        "VIN_V_PER_CODE": adc_volts / sensing["vin"]["ratio"],
        "VOUT_V_PER_CODE": adc_volts / sensing["vout"]["ratio"],
        "IOUT_A_PER_CODE": adc_volts / sensing["iout"]["transimpedance_v_per_a"],
        "VOUT_SET_V": requirements["vout"]["set_v"],
        "IOUT_SET_A": requirements["iout"]["cc_set_a"],
        "SOFTSTART_MS": control["soft_start_ms"],
        "CV_KP": control["cv_pi"]["Kp"],
        "CV_KI_TS": control["cv_pi"]["Ki_Tc"],
        "CC_KP": control["cc_pi"]["Kp"],
        "CC_KI_TS": control["cc_pi"]["Ki_Tc"],
        "DUTY_MIN": control["duty_limit"][0],
        "DUTY_MAX": control["duty_limit"][1],
        "OVP_SW_V": protection["ovp_sw"]["value"],
        "OVP_HW_V": protection["ovp_hw"]["value"],
        "OCP_SW_A": protection["ocp_sw"]["value"],
        "OCP_HW_A": protection["ocp_hw"]["value"],
        "OCP_SW_DELAY_MS": protection["ocp_sw"]["delay_ms"],
        "UVLO_OFF_V": protection["uvlo"]["off_v"],
        "UVLO_ON_V": protection["uvlo"]["on_v"],
    }
    if adc_max != 4095 or control["duty_limit"][0] != 0:
        raise ValueError("Preview requires a 12-bit ADC and zero minimum duty")
    for name, value in expected.items():
        literals = re.findall(rf"^#define\s+{name}\s+([^\s/]+)", header, re.M)
        if len(literals) != 1 or not math.isclose(
            float(literals[0].strip("()").rstrip("fu")), value, rel_tol=5e-8
        ):
            raise ValueError(f"{name} differs between design_spec.json and boost_params.h")

    report = {
        "revision": spec["revision"],
        "upstream_snapshot_status": spec["status"],
        "target": mcus[0],
        "profile": "isolated_preview",
        "power_ready": False,
        "blocking_items": [
            "A present-day formal handoff and supply evidence",
            "B version-matched schematic and verified pin, polarity and range table",
            "DAC/COMP to TIM1 break routing, tolerances and fault latch tests",
            "Measured calibration, ADC acquisition and ISR timing",
            "Independent input protection and physical board bring-up",
        ],
        "source_sha256": {
            spec_path.name: sha256(spec_path),
            header_path.name: sha256(header_path),
        },
    }
    if gerber:
        report["gerber_pad_evidence"] = check_gerber(gerber, spec["mcu_pin_plan"])
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--design", type=Path, default=DEFAULT_DESIGN)
    parser.add_argument("--gerber", type=Path, help="Optional KiCad Gerber X2 ZIP for pad comparison")
    parser.add_argument("--require-power-ready", action="store_true")
    args = parser.parse_args()
    try:
        report = check_handoff(args.design, args.gerber)
    except (OSError, BadZipFile, ValueError, TypeError, KeyError, ZeroDivisionError) as error:
        parser.exit(1, f"D handoff rejected: {error}\n")
    print(json.dumps(report, indent=2))
    return 2 if args.require_power_ready and not report["power_ready"] else 0


if __name__ == "__main__":
    raise SystemExit(main())
