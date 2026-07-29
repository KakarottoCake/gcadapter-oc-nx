# gcadapter-oc-nx

**An experimental, narrowly-scoped attempt to overclock the official GameCube
adapter on a hacked Switch without taking ownership away from Horizon.**

This project set out to raise the USB polling rate of the official Wii U / Switch
GameCube adapter (model WUP-028, `057e:0337`) from its stock 125 Hz up to 1000 Hz
on Nintendo Switch consoles running
[Atmosphère](https://github.com/Atmosphere-NX/Atmosphere), the same idea as the
Linux tool [gcadapter-oc-kmod](https://github.com/hannesmann/gcadapter-oc-kmod).

> ## ⚠️ Experimental second pass — hardware validation required
> The original broad patch failed on real hardware (firmware 22.1.0): after the
> adapter re-enumerated, controllers stopped responding and it disappeared from
> **Settings → Controllers** until a full power-cycle.
>
> This revision removes two possible causes. It no longer debug-attaches to `hid`
> or any unrelated process while looking for `usb`, and it no longer opens
> `usb:hs` or registers an adapter observer. It changes only endpoints whose
> original xHCI interval is exactly 8 ms, and disabling restores Nintendo's
> original instructions byte-for-byte. This revision has not yet been tested on
> a console, so it still ships disabled. Start with **500 Hz**, then replug the
> adapter. Be prepared to disable it and fully power-cycle if the adapter drops.

---

## What changed after the first hardware test

- **Only `usb` is paused.** Process IDs are mapped to program IDs through
  `pm:info`; the patcher debug-attaches only to Nintendo's `usb` process. The
  previous code attached to processes one-by-one and could briefly pause `hid`,
  which owns and drives the adapter.
- **No competing USB client.** The resident module does not initialize `usb:hs`,
  query the adapter, register hot-plug filters, or acquire its interface. Native
  `hid` remains its only owner.
- **The timing change is narrower.** The first patch clamped every slower
  periodic endpoint on the system. The new patch substitutes the target only
  when the original interval is 8 ms. That still is not a true VID/PID check,
  but it leaves endpoints at every other interval untouched.
- **Disabled now means stock.** Selecting 125 Hz or disabling the feature writes
  the exact original 32 code bytes back. The old “125 Hz” setting left a
  global 125 Hz clamp installed.
- **The adapter and encoding remain plausible.** The same adapter runs at
  1000 Hz on Linux, and full-speed xHCI interval 3 legally represents 1 ms.
- **Even if a rate had worked, we couldn't have proven it helped.** Because `hid`
  exclusively owns the adapter, nothing in userspace can time the real transfers,
  so the actual poll rate (and any jitter improvement) is unmeasurable on-console.
  The upside was always going to be unverifiable — and on Switch the ~60 Hz frame
  cadence dominates input latency anyway. See
  [docs/does-it-help.md](docs/does-it-help.md).

The earlier failure does not prove which of the removed interactions was
responsible, and it is still possible that Horizon simply cannot sustain the
higher rate. Treat 500 / 250 / 1000 Hz as hardware experiments, not verified
features.

## What it was supposed to do (for context)

Even if it had worked, the goal was **smoother, more consistent inputs (less
jitter), not lower average latency** — the same thing expensive "lossless"
adapters sell. It was never going to make your controller feel dramatically
faster. [docs/does-it-help.md](docs/does-it-help.md) has the full reasoning.

---

## For contributors and the technically curious

The code is a self-contained example of **runtime-patching a Horizon system
module** and of the surrounding firmware-RE workflow.

### How it works

The `hid` system module exclusively claims the GameCube adapter (its device table
lists `057e:0337`), and a separate `usb` module programs the USB controller's
polling interval. So the only lever is to patch `usb` **in memory at runtime**:

1. enumerate kernel process IDs and use `pm:info` to identify `usb` without
   pausing any candidate process,
2. debug-attach only to `usb`,
3. scan `usb`'s code for the exact spot that writes the endpoint's polling
   interval,
4. verify the bytes, change stock 8 ms intervals to the selected target (or
   restore the original instructions when disabled), and read the bytes back,
5. detach immediately.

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
