"""Build and run D's host checks, or cross-compile the isolated STM32G431 preview."""

import argparse
import json
import os
from pathlib import Path
import struct
import subprocess
from zipfile import BadZipFile

from handoff import DEFAULT_DESIGN, check_handoff, sha256

ROOT = Path(__file__).resolve().parent


def verify_vector_table(elf):
    data = elf.read_bytes()
    if data[:7] != b"\x7fELF\x01\x01\x01" or struct.unpack_from("<H", data, 18)[0] != 40:
        raise ValueError("Expected a 32-bit little-endian ARM ELF")
    entry, program_headers = struct.unpack_from("<II", data, 24)
    header_size, header_count = struct.unpack_from("<HH", data, 42)
    for index in range(header_count):
        kind, offset, virtual, _, size = struct.unpack_from(
            "<IIIII", data, program_headers + index * header_size
        )
        if kind == 1 and virtual == 0x08000000 and size >= 8:
            stack, reset = struct.unpack_from("<II", data, offset)
            if stack != 0x20005800 or entry != reset or reset & 1 == 0:
                raise ValueError("STM32 vector table stack/Thumb reset is inconsistent")
            if not 0x08000000 < reset < 0x08020000:
                raise ValueError("STM32 reset vector is outside target flash")
            return {"stack": hex(stack), "thumb_reset": hex(reset)}
    raise ValueError("No vector table at 0x08000000")


def build(args):
    design = args.design.resolve()
    report = check_handoff(design, args.gerber)
    out = args.out.resolve() if args.out else ROOT / "build" / args.target
    out.mkdir(parents=True, exist_ok=True)
    manifest = out / "result.json"
    manifest.unlink(missing_ok=True)

    zig = args.zig
    cc = [zig, "cc"]
    cflags = ["-std=c11", "-Wall", "-Wextra", "-Werror", "-O2"]
    includes = ["-I", str(ROOT / "src"), "-I", str(design)]
    core = ROOT / "src" / "boost.c"
    report["compiler"] = subprocess.check_output([zig, "version"], text=True).strip()

    if args.target == "host":
        executable = out / ("test_boost.exe" if os.name == "nt" else "test_boost")
        subprocess.run([
            *cc, *cflags, "-UNDEBUG", *includes, core, ROOT / "tests" / "test_boost.c",
            "-o", executable,
        ], check=True, cwd=out)
        test_log = subprocess.check_output([executable], text=True, cwd=out)
        print(test_log, end="")
        report["host_result"] = test_log.splitlines()
        artifacts = [executable, out / "averaged.csv"]
    else:
        device = args.cmsis_device.resolve()
        templates = device / "Source" / "Templates"
        startup = templates / "gcc" / "startup_stm32g431xx.s"
        system = templates / "system_stm32g4xx.c"
        core_headers = args.cmsis_core.resolve()
        for required in (startup, system, device / "Include" / "stm32g431xx.h",
                         core_headers / "core_cm4.h"):
            if not required.is_file():
                raise ValueError(f"Missing CMSIS input: {required}")
        elf = out / "boost_preview.elf"
        image = out / "boost_preview.hex"
        target_flags = [
            "-target", "thumb-freestanding-eabihf", "-mcpu=cortex_m4",
            "-ffreestanding", "-ffunction-sections", "-fdata-sections",
            "-Wno-unused-command-line-argument",  # Shared driver invocation includes assembly.
            "-DSTM32G431xx", "-I", str(device / "Include"), "-I", str(core_headers),
        ]
        subprocess.run([
            *cc, *cflags, *target_flags, *includes, core, ROOT / "stm32" / "preview.c",
            system, startup, "-nostdlib", "-Wl,--gc-sections", "-Wl,-e,Reset_Handler",
            "-T", ROOT / "stm32" / "flash.ld", "-o", elf,
        ], check=True, cwd=out)
        report["vector_table"] = verify_vector_table(elf)
        subprocess.run([zig, "objcopy", "-O", "hex", elf, image], check=True)
        report["arm_result"] = "linked isolated preview; power output inhibited"
        artifacts = [elf, image]

    report["artifacts_sha256"] = {path.name: sha256(path) for path in artifacts}
    manifest.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"Result: {manifest}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("target", choices=("host", "stm32"))
    parser.add_argument("--design", type=Path, default=DEFAULT_DESIGN)
    parser.add_argument("--gerber", type=Path, help="Optional KiCad X2 ZIP to compare with A")
    parser.add_argument("--out", type=Path)
    parser.add_argument("--zig", default="zig")
    parser.add_argument("--cmsis-core", type=Path, help="CMSIS/Core/Include directory")
    parser.add_argument("--cmsis-device", type=Path, help="ST cmsis-device-g4 checkout")
    args = parser.parse_args()
    if args.target == "stm32" and (not args.cmsis_core or not args.cmsis_device):
        parser.error("stm32 requires --cmsis-core and --cmsis-device")
    if Path(args.zig).is_file() or Path(args.zig).parent != Path("."):
        args.zig = str(Path(args.zig).resolve())
    try:
        build(args)
    except (OSError, BadZipFile, ValueError, TypeError, KeyError, ZeroDivisionError, struct.error,
            subprocess.CalledProcessError) as error:
        parser.exit(1, f"D build failed: {error}\n")


if __name__ == "__main__":
    main()
