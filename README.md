# gcadapter-oc-nx

**An experimental, narrowly-scoped attempt to overclock the official GameCube
adapter on a hacked Switch without taking ownership away from Horizon.**

This project set out to raise the USB polling rate of the official Wii U / Switch
GameCube adapter (model WUP-028, `057e:0337`) from its stock 125 Hz up to 1000 Hz
on Nintendo Switch consoles running
[Atmosphère](https://github.com/Atmosphere-NX/Atmosphere), the same idea as the
Linux tool [gcadapter-oc-kmod](https://github.com/hannesmann/gcadapter-oc-kmod).

> ## ⚠️ Experimental — programmed rate can now be checked
> The original broad patch failed on real hardware (firmware 22.1.0): after the
> adapter re-enumerated, controllers stopped responding and it disappeared from
> **Settings → Controllers** until a full power-cycle.
>
> This revision removes two possible causes. It no longer debug-attaches to `hid`
> or any unrelated process while looking for `usb`, and it no longer opens
> `usb:hs` or registers an adapter observer. It changes only endpoints whose
> original xHCI interval is exactly 8 ms, and disabling restores Nintendo's
> original instructions byte-for-byte. The second-pass build has now retained
> working controller inputs on hardware, but that alone did not prove the new
> interval reached the live endpoint. This revision adds an explicit endpoint
> verifier. It still ships disabled; start with **500 Hz**.

## How to check that it is not placebo

1. Select **500 Hz** and enable the patch.
2. Unplug and reconnect the adapter's black/data USB connector.
3. Confirm controller inputs still work.
4. Open the overlay and choose **Verify after replug**.
5. Read **Endpoint context**:

   - **500 Hz** (or your selected rate) means the matching live-looking xHCI
     endpoint-context pair is programmed with that interval.
   - **125 Hz** means the adapter is still configured at stock speed; replug it
     and verify again.
   - **mixed candidates** is inconclusive, usually because both current and
     stale DMA contexts are visible.
   - **adapter context not found** means the verifier could not identify the
     adapter; it does not prove either rate.

The verifier matches the official adapter's adjacent interrupt-IN and
interrupt-OUT xHCI contexts by endpoint type and their distinctive 37-byte and
5-byte maximum packet sizes. It scans only memory that Horizon's `usb` process
has mapped to the controller. It never opens or acquires the USB interface.

This proves the **host controller was programmed for the selected service
interval**. It does not count completed USB transactions, so the strictest proof
of a sustained 500/1000 Hz transfer rate still requires an inline USB protocol
analyzer. A high-speed-camera input-latency test is weaker because the Switch's
60 Hz frame cadence can mask a 1–7 ms polling difference.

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
- **Verification now has two levels.** The overlay can verify the live-looking
  xHCI endpoint context is programmed for the target. Counting completed bus
  transactions remains unavailable while native `hid` owns the adapter, so an
  inline USB analyzer is still the final authority. See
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
`/config/sys-gcoc/config.ini`, or the overlay), be prepared for the adapter to
drop. If it does, **disable it and fully power-cycle the console**; a re-apply +
replug was not enough to recover from the original broad patch's failure.
The second-pass ownership-safe patch has retained working inputs on one hardware
test. Use **Verify after replug** before treating the selected rate as programmed.

### Firmware / RE notes

The 32-byte patch signature is byte-identical across firmware **16.0.3, 20.5.4,
and 22.1.0** — Nintendo has not touched that code in six versions — so the patcher
locates the site reliably. The unresolved question is whether Horizon keeps
transfers queued continuously at the newly programmed interval.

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
