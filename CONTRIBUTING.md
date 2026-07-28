# Contributing

Thanks for looking. This project is at the "works on paper, needs real-world
proof" stage, so **the single most valuable contribution is testing on actual
hardware and reporting back** — you do not need to write code to help.

## The fastest ways to help

1. **Run it on a real Switch and report.** Working or broken, both are useful.
   Use the bug report template and include the diagnostics it asks for.
2. **Firmware compatibility.** Tell us your Atmosphère/HOS version and whether
   the overlay shows the patch as `applied` or `unsupported firmware`. This
   builds the compatibility list.
3. **Measurements.** If you have a high-speed camera or a latency rig, a
   stock-vs-1000 Hz comparison would answer questions static analysis can't (see
   the "What we don't know yet" section of the README).

## Reporting bugs

Open an issue using the **Bug report** template. It exists so we can diagnose
remotely — please fill in every field. At minimum we need:

- your Atmosphère and Horizon (HOS) version,
- the overlay's **Status** lines (Patch / Adapter / Active rate),
- `/switch/gcprobe.log` (run the probe from hbmenu),
- `/config/sys-gcoc/log.txt` (set `logging=1` in the config first, then reboot),
- exactly what you did and what happened.

Reports without the logs are very hard to act on and may be closed asking for
them.

## Developing

- Read [docs/patches.md](docs/patches.md) first — it explains the patch and the
  reverse engineering behind it.
- `common/gcoc_patch.h` is the single source of truth for the patch. Anything
  touching *what* gets written belongs there, so the PC test harness and the
  sysmodule stay in lockstep.
- Before proposing a patch change, make it pass the host test against a real
  firmware image:
  ```
  cc -std=c11 -I common host-test/test_patch.c -o test_patch
  ./test_patch path/to/usb.bin
  ```
- Do **not** commit firmware, `prod.keys`, extracted binaries, or anything
  derived from a specific person's console. The `.gitignore` blocks the common
  cases; keep it that way.
- Keep the honesty of the docs. If a claim isn't measured, say so.

## The current top development task

Scope the interval clamp to the adapter's VID/PID (`057e:0337`) instead of
clamping every slow USB endpoint globally. This needs a code cave in `usb` and a
way to reach the device descriptor from the endpoint-config site. Details are in
[docs/patches.md](docs/patches.md) under "What is still unproven".

## Code style

Match the surrounding code. C for the sysmodule/probe, C++ for the overlay,
Python for tools. Comments explain *why*, not *what*. No warranty language stays
in; keep the project's honest tone.
