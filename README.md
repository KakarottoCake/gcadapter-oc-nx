# gcadapter-oc-nx

**Overclock the official Nintendo GameCube controller adapter on a hacked Switch.**

This is a plugin for Nintendo Switch consoles running
[Atmosphère](https://github.com/Atmosphere-NX/Atmosphere) custom firmware. It
raises the USB polling rate of the official Wii U / Switch GameCube adapter
(the grey-and-black one, model WUP-028) from its default 125 Hz up to 1000 Hz —
the same idea as the popular Linux tool
[gcadapter-oc-kmod](https://github.com/hannesmann/gcadapter-oc-kmod), but for the
Switch itself.

> ### ⚠️ Pre-release — tested in simulation only, not yet on a real console
> The code is complete and the core has been verified against real Switch
> firmware **on a PC**, but **nobody has run it on an actual Switch yet.** It
> might work perfectly, do nothing, or misbehave. If you flash it, you are
> testing it. Please [report what happens](#reporting-a-problem) — that is
> exactly the help this project needs right now.

---

## What does this actually do for me?

Honest answer, because there is a lot of hype around controller polling rates:

- **It will not make your controller feel dramatically faster.** On the Switch,
  the console reads your inputs once per frame (about every 16 ms), and that is
  the bottleneck — not the adapter. The stock adapter is already about as low-lag
  as the best controllers on Switch.
- **It reduces *jitter* (input consistency).** A faster polling rate means the
  console almost always gets an input that is less than 1 ms old instead of up to
  8 ms old, so the tiny timing variation from frame to frame shrinks. This is the
  same benefit expensive "lossless" adapters advertise — and for competitive
  Smash players, consistency is the thing that actually matters.

If you want the full reasoning with sources, see
[docs/does-it-help.md](docs/does-it-help.md). **Short version: install this for
smoother, more consistent inputs — not for a big lag reduction.**

## What you need

- A Switch that already runs Atmosphère CFW (this does not hack your console —
  that part is on you, and there are guides elsewhere).
- The **official** Nintendo/Wii U GameCube adapter (`057e:0337`). Third-party
  Mayflash-style adapters are not supported yet.
- A way to open a Tesla/Ultrahand overlay (the on-screen menu), if you want to
  change settings.

## Install

1. Download the release `.zip` from the
   [Releases page](../../releases).
2. Extract it to the **root of your SD card** (it merges into your existing
   `atmosphere`, `switch`, and `config` folders).
3. **Recommended:** before rebooting, open the Homebrew Menu and run
   **GC Adapter Probe** (`gcprobe`) once. It checks that everything lines up on
   *your* console and writes a log to `/switch/gcprobe.log`. It is read-only and
   safe.
4. Reboot your Switch. The overclock is applied automatically at boot.
5. Plug in your adapter and play. To change the rate or turn it off, open the
   overlay and pick **GC Adapter OC**.

**Changing the rate while the adapter is plugged in?** Unplug and replug the
adapter afterwards so the new rate takes effect.

## Settings

Open the overlay → **GC Adapter OC**. You can:

- turn the overclock on/off,
- pick a rate: **1000 / 500 / 250 / 125 Hz** (1000 is recommended),
- re-apply, and see whether the adapter is detected and the patch is active.

Or edit `/config/sys-gcoc/config.ini` by hand:

```ini
[general]
enabled=1          ; 0 = off (adapter stays at stock 125 Hz)
rate=1000          ; 1000 | 500 | 250 | 125 only
apply_on_boot=1
logging=0          ; 1 = write a log to /config/sys-gcoc/log.txt
```

Those four rates are the only ones physically possible for this adapter, so the
menu won't offer anything else.

## Is this safe / will it ban me?

- It only changes local USB timing. There is no online component.
- Your console is already running custom firmware; this does not change that.
- If a future Switch firmware update changes things so the plugin no longer
  recognises what to patch, it does nothing and your console boots normally — it
  will not write to something it doesn't understand.

Standard homebrew disclaimer applies: it's free software with **no warranty**.
See the pre-release warning above.

---
---

## For contributors and the technically curious

Everything below is for people who want to help, verify, or understand the
internals. **This project especially needs people with real hardware to test.**

### How it works

Horizon (the Switch OS) gives no clean hook for this. The `hid` system module
exclusively claims the GameCube adapter (its internal device table lists
`057e:0337`), and a separate `usb` system module is what programs the USB
controller's polling interval. So the only viable approach is to patch the `usb`
module **in memory at runtime**, the same technique
[sys-patch](https://github.com/impeeza/sys-patch) uses:

1. find the `usb` process, attach with `svcDebugActiveProcess`,
2. scan its code for the exact spot that writes the endpoint's polling interval,
3. verify the bytes, then write a small patch that clamps the interval faster,
4. detach.

The patch replaces the interval with `min(interval, target)`, so it can only
ever make a device poll **faster**, never slower. The full reverse-engineering
write-up — how the site was found and why it's the right one — is in
[docs/patches.md](docs/patches.md).

### Repository layout

```
common/          gcoc_patch.h — the single source of truth for the patch
sys-gcoc/        the resident patcher system module
overlay/         the Tesla/Ultrahand overlay (bundles libtesla + stb)
probe/           gcprobe — on-console diagnostic (safe, read-only)
host-test/       PC test harness that validates the patch against real firmware
tools/           firmware extraction: NCA → NSO → flat image → pattern scan
docs/            patches.md (RE + the patch), does-it-help.md (measured value)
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

`build.ps1` stages into a temp folder because devkitPro's Makefiles dislike
spaces in paths.

### Verifying the patch without a Switch

The risky part — locating the patch site and generating correct machine code —
is testable on a PC against a real firmware image:

```bash
cc -std=c11 -I common host-test/test_patch.c -o test_patch
./test_patch path/to/usb.bin
```

It finds the site, confirms it is unique, builds every rate, applies the 1000 Hz
patch to a copy and re-scans to prove the write landed. It exercises the exact
`common/gcoc_patch.h` the system module ships. `tools/` turns a firmware dump
into that `usb.bin`; you supply your own `prod.keys` (`--keys` or `PROD_KEYS`).
**No firmware or keys are included in this repository, and the tools never write
to your firmware.**

### What we don't know yet — help wanted

These are open questions that need **real hardware** to answer. If you can help
with any, please open an issue or discussion:

1. **Does it actually raise the rate on a console?** The patch is proven correct
   on PC, but has never run live. `gcprobe` output + before/after feel reports
   are gold.
2. **Does `hid` read the adapter on every USB transfer, or on its own timer?**
   If it's a timer, faster USB polling may not help. We could not determine this
   from static analysis. A high-speed-camera latency test (stock vs 1000 Hz)
   would settle it.
3. **Does the official adapter sample its controllers fast enough internally to
   benefit from 1000 Hz?** Duplicate-report measurements from `gcprobe` would
   tell us.
4. **Which firmware versions does the pattern match?** It's confirmed on 16.0.3
   and 20.5.4. Reports (working or "unsupported firmware") on other versions help
   us build a compatibility list.
5. **Scoping the patch.** Right now the clamp is **global** — it speeds up every
   slow USB interrupt/isochronous endpoint, not just the adapter. USB audio is
   the thing to watch. Making it match only `057e:0337` is the main open
   development task (see [docs/patches.md](docs/patches.md)).

### Reporting a problem

Please read [.github/ISSUE_TEMPLATE](.github/ISSUE_TEMPLATE) — the bug template
asks for the specific things we need to diagnose remotely (firmware version,
`gcprobe.log`, the overlay's status line, and the sysmodule log). A report
without those is very hard to act on. See also
[CONTRIBUTING.md](CONTRIBUTING.md).

### Credits & license

Ported from [gcadapter-oc-kmod](https://github.com/hannesmann/gcadapter-oc-kmod)
and [gcadapter_oc-dkms](https://github.com/KyleGospo/gcadapter_oc-dkms). Runtime
patching after [sys-patch](https://github.com/impeeza/sys-patch); USB probing
patterned on [sys-con](https://github.com/cathery/sys-con). Overlay built on
[libtesla](https://github.com/WerWolv/libtesla). The "jitter, not latency"
framing follows SSBM_Arte's overclocking write-up and Input Integrity's Lossless
Adapter.

Licensed under **GPL-2.0-or-later** (see [LICENSE](LICENSE)), matching
gcadapter-oc-kmod and libtesla. No warranty.
