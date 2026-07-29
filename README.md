# gcadapter-oc-nx

**An attempt to overclock the official GameCube adapter on a hacked Switch — and
an honest writeup of why it does not work in practice.**

This project set out to raise the USB polling rate of the official Wii U / Switch
GameCube adapter (model WUP-028, `057e:0337`) from its stock 125 Hz up to 1000 Hz
on Nintendo Switch consoles running
[Atmosphère](https://github.com/Atmosphere-NX/Atmosphere), the same idea as the
Linux tool [gcadapter-oc-kmod](https://github.com/hannesmann/gcadapter-oc-kmod).

The tooling works perfectly. The overclock does not.

> ## ❌ Result: this does not work on Switch — do not use it to actually overclock
> On real hardware (firmware 22.1.0), the plugin **correctly applies** the patch —
> and the moment the adapter re-enumerates at the higher rate, **Horizon can no
> longer talk to it.** Controllers stop responding and the adapter disappears from
> **Settings → Controllers**. Recovery requires a **full power-cycle** with the
> plugin disabled. No permanent damage — a USB polling-rate change cannot brick a
> passive device — but the adapter is unusable while it's active.
>
> **It now ships disabled by default.** It is kept online as a documented negative
> result and a reusable Horizon-patching reference, not as something you should run.

---

## What we learned

The interesting part is *where* it fails, because it isn't where you'd guess.

- **The patch itself is correct and verified.** The sysmodule finds the exact
  instruction in the `usb` module that programs the endpoint's polling interval,
  writes the clamp, and reads it back to confirm. On 22.1.0 the patch site was
  even cross-checked against an independent reverse-engineering of that firmware —
  same offset. The machinery is sound.
- **The adapter is not the problem.** The same adapter runs at 1000 Hz happily on
  Linux via gcadapter-oc-kmod. Our xHCI interval encoding is also correct
  (full-speed interrupt: interval 3 = 1 ms = 1000 Hz, which is a legal value).
- **Horizon's USB/HID stack is the problem.** When the adapter's interrupt
  endpoint is reconfigured to poll faster, Horizon can't sustain it — the endpoint
  stalls, `hid` drops the device, and it vanishes. This is a limitation of the
  closed-source Switch USB stack that a memory patch to `usb` cannot fix.
- **Even if a rate had worked, we couldn't have proven it helped.** Because `hid`
  exclusively owns the adapter, nothing in userspace can time the real transfers,
  so the actual poll rate (and any jitter improvement) is unmeasurable on-console.
  The upside was always going to be unverifiable — and on Switch the ~60 Hz frame
  cadence dominates input latency anyway. See
  [docs/does-it-help.md](docs/does-it-help.md).

Milder rates (500 / 250 Hz) were not exhaustively tested: each attempt risks
wedging the USB stack (a full reboot to recover), and any "working" result would
still be unmeasurable. The honest conclusion is that this is not deliverable as a
trustworthy improvement on Switch.

## What it was supposed to do (for context)

Even if it had worked, the goal was **smoother, more consistent inputs (less
jitter), not lower average latency** — the same thing expensive "lossless"
adapters sell. It was never going to make your controller feel dramatically
faster. [docs/does-it-help.md](docs/does-it-help.md) has the full reasoning.

---
---

## For contributors and the technically curious

The code is a working, self-contained example of **runtime-patching a Horizon
system module** and of the surrounding firmware-RE workflow. That part is real and
reusable even though the overclock is a dead end.

### How it works

The `hid` system module exclusively claims the GameCube adapter (its device table
lists `057e:0337`), and a separate `usb` module programs the USB controller's
polling interval. So the only lever is to patch `usb` **in memory at runtime**:

1. enumerate process IDs with `svcGetProcessList` (kernel-sourced, always valid),
   attach to each with `svcDebugActiveProcess`, and identify `usb` by the program
   ID in its debug event — deliberately **not** via `pm:dmnt`, whose per-firmware
   command IDs proved unreliable (see the commit history for the two failure modes
   that drove this),
2. scan `usb`'s code for the exact spot that writes the endpoint's polling
   interval,
3. verify the bytes, write a clamp of `min(interval, target)` — which can only
   ever make a device poll *faster*, never slower — and read it back,
4. detach.

The full reverse-engineering writeup — how the site was found, why it's the right
one, and the on-hardware result — is in [docs/patches.md](docs/patches.md).

### Repository layout

```
common/          gcoc_patch.h — the single source of truth for the patch
sys-gcoc/        the resident patcher system module
overlay/         the Tesla/Ultrahand overlay (bundles libtesla + stb)
probe/           gcprobe — on-console diagnostic (safe, read-only)
host-test/       PC test harness that validates the patch against real firmware
tools/           firmware extraction: NCA → NSO → flat image → pattern scan
docs/            patches.md (RE + the patch + result), does-it-help.md
build.ps1        builds everything into dist\
package.ps1      assembles the SD-card layout and zips it
```

### Building

Requires [devkitPro](https://devkitpro.org/wiki/Getting_Started) with
`switch-dev`. On Windows:

```powershell
.\build.ps1        # -> dist\gcprobe.nro, sys-gcoc.nsp, gcoc-overlay.ovl
.\package.ps1      # -> dist\gcadapter-oc-nx.zip
```

`build.ps1` stages into a temp folder because devkitPro's Makefiles dislike spaces
in paths.

### Verifying the patch without a Switch

Locating the patch site and generating correct machine code is testable on a PC
against a real firmware image:

```bash
cc -std=c11 -I common host-test/test_patch.c -o test_patch
./test_patch path/to/usb.bin
```

It finds the site, confirms it is unique, builds every rate, applies the 1000 Hz
patch to a copy, and re-scans to prove the write landed. `tools/` turns a firmware
dump into that `usb.bin`; you supply your own `prod.keys` (`--keys` or
`PROD_KEYS`). **No firmware or keys are included in this repository, and the tools
never write to your firmware.**

### If you still want to experiment (at your own risk)

It ships **disabled**. If you enable it (`enabled=1` in
`/config/sys-gcoc/config.ini`, or the overlay) and plug in the adapter, expect the
adapter to stop working until you **disable it and fully power-cycle the console**
(a re-apply + replug is *not* enough — the USB stack stays wedged until shutdown).
There is no known rate that is both safe and verified on Switch.

### Firmware / RE notes

The 32-byte patch signature is byte-identical across firmware **16.0.3, 20.5.4,
and 22.1.0** — Nintendo has not touched that code in six versions — so the patcher
locates the site reliably. That was never the blocker; Horizon's refusal to
sustain the faster endpoint is.

### Credits & license

Ported from [gcadapter-oc-kmod](https://github.com/hannesmann/gcadapter-oc-kmod)
and [gcadapter_oc-dkms](https://github.com/KyleGospo/gcadapter_oc-dkms). Runtime
patching in the spirit of [sys-patch](https://github.com/impeeza/sys-patch); USB
probing patterned on [sys-con](https://github.com/cathery/sys-con). Overlay built
on [libtesla](https://github.com/WerWolv/libtesla). The "jitter, not latency"
framing follows SSBM_Arte's overclocking writeup and Input Integrity's Lossless
Adapter.

Licensed under **GPL-2.0-or-later** (see [LICENSE](LICENSE)), matching
gcadapter-oc-kmod and libtesla. No warranty.
