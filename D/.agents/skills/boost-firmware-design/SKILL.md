---
name: boost-firmware-design
description: Design and verify module D firmware for the course STM32-controlled asynchronous CC/CV Boost converter. Use for A/B handoff checks, STM32G431 firmware work, controller simulations and board bring-up evidence.
---

# Boost firmware design

1. Read [the D README](../../../README.md) and the selected A revision. Run `D/handoff.py` from the repository root. Keep the A header generated. When KiCad Gerber X2 is supplied, pass its ZIP with `--gerber` to compare the labeled U1 pads. Use the B schematic and interface table to verify the fitted parts, signal polarity, range, and protection. Record which evidence is available.
2. Keep the regulation and state machine in `D/src/` and the STM32 peripheral code in `D/stm32/`. Run the C host regression against the same upstream constants used for the target. Keep calibration separate from nominal scaling. Treat a missing or saturated frame, hardware break or unsafe voltage/current as specified by the state machine, and require a separate enable after a fault reset.
3. Measure timing and recheck the loop assumptions before changing PWM/ADC phasing, control rate or filtering on an active board. TIM1 RCR does not divide ADC compare triggers. Verify independent threshold references, active polarity, break latch, reset, and power-off behavior before proposing an active power build. Keep Gerber pad matches, simulated break logic and measured hardware break behavior separate.
4. Run the documented host and STM32 builds. Cite output manifests, the averaged trace and any actual hardware logs. Report build, simulation and hardware results individually. Use the existing isolated preview if board evidence is incomplete. Provide the exact missing versioned artifact or measurement when an active build cannot be released.
