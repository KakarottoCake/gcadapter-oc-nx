# gcadapter-oc-nx — Plan

Overclock the official Wii U / Switch GameCube adapter (WUP-028, `057e:0337`) on a
Switch running Atmosphère, from the stock 8 ms (125 Hz) polling to 1 ms (1000 Hz),
applied automatically at boot and on hot-plug, configurable from an Ultrahand/Tesla
overlay.

> **Value note (2026-07-27).** The benefit on Switch is a *consistency* win, not
> an average-latency win ([docs/does-it-help.md](docs/does-it-help.md)). The
> console reads input on its ~60 Hz frame cadence, so average lag is frame-bound,
> but overclocking cuts latency **volatility** — the same benefit the Input
> Integrity Lossless Adapter provides in hardware. For that, 1000 Hz is the
> correct target (worst-case sample age 1 ms vs 8 ms), and the official adapter
> is the ideal hardware. This is a defensible reason to build; framing must be
> "reduce input jitter," not "less lag."

> **Status (2026-07-27, later).** All three components now build and package:
> `sys-gcoc.nsp` (patcher sysmodule), `gcoc-overlay.ovl` (Tesla/Ultrahand), and
> `gcprobe.nro`, assembled into `dist/gcadapter-oc-nx.zip`. The patch logic is
> verified on PC against real firmware (16.0.3 and 20.5.4) via `host-test/`. What
> remains is hardware validation — nothing has run on a console yet. Remaining
> known limitation: the clamp is global, not yet scoped to the adapter's VID/PID
> (task tracked). Original Phase-0 note follows for history.

> **Status (2026-07-27).** Phase 0 is built and building clean (`dist/gcprobe.nro`);
> everything after it is blocked until it has been run on hardware. Section 2 has
> been corrected since the first draft: the "no memory patching needed" outcome I
> originally described is not reachable, because `hid` owns the adapter and is the
> process that opens the endpoint. Every route now goes through patching a
> Nintendo sysmodule, which needs firmware RE that cannot be done from this tree.
> See "Revised feasibility" below.

---

## 1. What the reference projects actually do

`hannesmann/gcadapter-oc-kmod` (and the DKMS fork `KyleGospo/gcadapter_oc-dkms`) do
exactly one thing: when the adapter enumerates, they rewrite `bInterval` in the
**interrupt IN endpoint descriptor** before the host controller programs its endpoint
context. The adapter ships `bInterval = 8` (8 ms → 125 Hz); the module clamps it to 1
(1 ms → 1000 Hz), with 2/4 as safer fallbacks. Everything else — report format, driver,
device — is untouched. The rate is a module parameter, live-adjustable via sysfs.

The Switch story is the same problem with a different owner of that descriptor:

| | Linux | Switch (Horizon) |
|---|---|---|
| USB host stack | kernel `usbcore` + xHCI | `usb` sysmodule, TID `0100000000000006` |
| Adapter driver | `hid-nintendo` / `gcadapter` | `hid` sysmodule, TID `0100000000000013` |
| Where `bInterval` is consumed | `usb_submit_urb` / ep ctx | `usb` sysmodule when it builds the xHCI endpoint context |
| Hook point | kernel module | **runtime memory patch of a system process** |

The Switch's 8 ms cap that people quote is not a console-level hardware limit — it is
the adapter's own `bInterval` being honoured, same as on Linux. That is what makes this
plausible at all.

## 2. Where the interval lives on Horizon (the crux)

Clients talk to the USB stack over `usb:hs`. The relevant call is:

```c
Result usbHsIfOpenUsbEp(UsbHsClientIfSession* s, u16 maxUrbCount, u32 maxXferSize,
                        struct usb_endpoint_descriptor* desc);
```

The **whole 7-byte endpoint descriptor, `bInterval` included**, is passed over IPC to
the `usb` sysmodule. switchbrew notes that the descriptor "must match USB-sysmodule
state," but only documents type/address/`wMaxPacketSize` as *matched* fields — it does
not say which field is *used* to program the endpoint. So there are two candidate
sources of truth, and which one wins decides the whole design:

- **(A)** `usb` sysmodule uses its own cached descriptor from enumeration → patch the
  enumeration/endpoint-config path in `usb`.
- **(B)** `usb` sysmodule uses the client-supplied `bInterval` from `OpenUsbEp` → patch
  `hid` where it builds that descriptor (smaller, more surgical, easier to scope to one
  VID/PID).

**Phase 0 exists purely to answer this**, before any product code is written.

There is also a second, independent unknown: even with the bus polling at 1 ms, `hid`
must actually *consume on transfer completion* rather than on an 8 ms internal timer.
If `hid` is timer-driven, the bus rate change buys nothing and the project stops at
Phase 0 with a documented negative result. My expectation is that it is
completion-driven (submit URB → wait on event → process → resubmit, the normal
`usbHsEpPostBufferAsync` pattern), but it is an assumption until measured.

### Revised feasibility

Two things sharpened after building the probe and checking the prior art.

**Q3 does not unlock a patch-free path.** Even if `usb` honours a client-supplied
`bInterval`, the client for the GameCube adapter is `hid`, not us. Making `hid`
pass a different value means patching `hid`. So Q3 no longer decides *whether*
there is a patch — it decides *which binary* to patch:

- honoured → patch `hid` where it builds the descriptor for `OpenUsbEp`. Small,
  scopeable to one VID/PID.
- not honoured → patch `usb` where it caches descriptors at enumeration. Larger,
  and hits every USB device unless made VID/PID-aware.

The patch-free outcome needs Q1 to come back *available*, which native Smash
Ultimate support says it will not.

**sys-con is evidence for Q1.** It supports Xbox 360/One, DualShock 3/4 — a list
of exactly the controllers Horizon does *not* support natively — and its author
notes generic HID controllers are "a limitation of the firmware." That is the
signature of `hid` claiming everything it recognises, the GameCube adapter
included, and leaving the rest. Section 5 of the probe measures whether that
claim can be raced on hotplug; section 6 answers Q3 against a device `hid`
ignores, so Q3 is answerable even though the adapter itself is unavailable.

**What this means for the schedule.** Phases 1–4 all sit behind ARM64 reverse
engineering of a Nintendo sysmodule on current firmware: dumping it, finding the
descriptor/endpoint-configuration site, and deriving a wildcard byte pattern
stable across firmware versions. That requires a console, a firmware dump and a
disassembler. It is not blocked on design, and it is not something the source
tree can bootstrap.

### Why not the obvious alternatives

- **usb:hs MITM sysmodule (rewrite `bInterval` in flight).** Cleanest design, doesn't
  work: `hid` opens its `usb:hs` session during early boot, long before a third-party
  sysmodule in `/atmosphere/contents` starts at boot2. `sm` MITM only intercepts *new*
  sessions. Would require forking Atmosphère's `ams_mitm` — off the table for a
  drop-in plugin.
- **Own driver like sys-con (claim the adapter, poll it ourselves, inject via
  `hiddbg` HDLS).** Loses native integration (Smash's GC support, rumble, per-port
  mapping) *and* doesn't even solve the problem — the endpoint interval is still
  programmed by `usb`, so our transfers would still complete every 8 ms.
- **Static IPS patch of the `usb`/`hid` NSO.** Works and is trivial, but is per-build-ID
  (breaks every firmware update) and can't be toggled without a reboot. Kept as a
  **fallback output format**, not the primary.

## 3. Architecture

Three components, mirroring the sys-patch + overlay model that Switch users already
understand:

```
sys-gcoc/          sysmodule: pattern-scan + runtime patch, hot-plug watcher, IPC service
gcoc-overlay/      .ovl overlay (libtesla / libultrahand): status + live rate control
ultrahand-package/ package.ini: no-code Ultrahand entries for users who only want toggles
```

### 3.1 `sys-gcoc` (the driver)

Runtime patching, exactly the sys-patch technique — no file modification, survives
firmware updates when the pattern still matches:

1. `pmdmntGetProcessId(0x0100000000000006 or ...13)` → `svcDebugActiveProcess`
2. walk the code region, pattern-scan for the interval/descriptor site
3. `svcWriteDebugProcessMemory` the patch
4. `svcCloseHandle` (detach — never hold a debug handle on a live sysmodule)

Unlike sys-patch it does **not** exit after boot; it stays resident (~16 KiB) so the
overlay can re-patch at a different rate on demand.

Hot-plug: `usbHsCreateInterfaceAvailableEvent` with a filter on
`idVendor=0x057E, idProduct=0x0337` gives us a signal without claiming the interface,
so we can (a) re-assert the patch if it was reverted and (b) drive overlay status.
This is what makes "just works when you plug it in" true rather than boot-only.

Scoping: patch keyed on the adapter's VID/PID where the RE allows it. A global
"clamp every interrupt-IN endpoint" mode would be far easier but would OC every USB
input device on the console and eat bus bandwidth — if it turns out to be the only
achievable patch, it ships **off by default** behind an explicit config flag.

### 3.2 Overlay

An `.ovl` built against libtesla loads in both Tesla and Ultrahand, so one binary
covers both audiences. Shows: adapter connected y/n, current effective rate, patch
state (patched / pattern-not-found / unsupported firmware), and a rate selector.
Talks to `sys-gcoc` over a small custom IPC service (`gcoc:svc`) — get status, set
rate, re-apply, revert.

### 3.3 Config

`/config/sys-gcoc/config.ini`, generated on first boot:

```ini
[general]
enabled=1
rate=1000        ; 1000 | 500 | 250 | 125  (bInterval 1 | 2 | 4 | 8)
apply_on_boot=1
apply_on_hotplug=1

[advanced]
all_interrupt_devices=0   ; unsafe fallback, off by default
logging=0
```

Only powers of two are offered on purpose: xHCI encodes full-speed interrupt intervals
as `2^(Interval-3)` frames, so 1/2/4/8 ms are the only reachable values. A free-form
Hz box would be a lie.

## 4. Phases

**Phase 0 — feasibility (blocking, no product code).**
Homebrew NRO that opens a known interrupt-IN device via `usb:hs` with a forged
`bInterval` and timestamps completions with `armGetSystemTick`. Answers: does the
client-supplied `bInterval` change the actual completion interval (→ design B) or not
(→ design A)? Then a second measurement with the real adapter under stock `hid` to
establish the baseline and confirm `hid` is completion-driven. **Go/no-go gate.**

**Phase 1 — RE.** Locate the patch site in `usb` (or `hid`) on a current firmware,
derive a byte pattern with wildcards that is stable across a few firmware versions
(test at minimum the two or three most recent majors), and write it up in
`docs/patches.md` so the pattern can be re-derived by someone else after a FW update.

**Phase 2 — sysmodule.** Patcher + config + hot-plug watcher + IPC. Ships with a
static-IPS generator as the fallback path for firmwares whose pattern fails.

**Phase 3 — overlay + Ultrahand package.** Status, rate selector, apply/revert.

**Phase 4 — validation & release.** Measured report intervals before/after (tick
timestamps, plus an end-to-end photo/high-FPS-camera latency check if you want a number
worth publishing), 250/500/1000 Hz stability across all four ports with four
controllers, rumble still working, dock and USB-C-hub handheld, Smash Ultimate as the
real-world case. GitHub release with `.zip` that drops into `/atmosphere/` +
`/switch/.overlays/`, README with the same honesty as this plan about firmware
sensitivity.

## 5. Risks

| Risk | Handling |
|---|---|
| `hid` is timer-driven; bus rate doesn't help | Phase 0 gate, before any investment |
| Pattern breaks on new firmware | Fail *safe* and loud: no patch, overlay says "unsupported firmware", console boots normally. Never write to an unverified offset. |
| Patching a live system process | Verify the exact expected bytes at the site before writing; refuse if mismatched. Detach immediately. |
| Adapter can't sustain 1 ms (dropped/duplicate reports) | 500 Hz fallback in config, same as the Linux module's advice |
| Bus bandwidth with 4 controllers + other USB devices | Validate all-4-ports at each rate in Phase 4 |
| Ban risk | Patch is confined to local USB timing, no network component — but the console is already CFW; state it plainly in the README |

## 6. Decisions taken

Settled without needing input, per "judge for yourself":

1. **Target** — latest Atmosphère / HOS, as specified.
2. **Switch 2** — out of scope. Different USB stack; nothing here would carry over.
3. **Third-party adapters** — official `057e:0337` only for v1. Mayflash in Wii U
   mode presents the same VID/PID and comes along free; Mayflash in *PC* mode
   (`0079:1846`) is a different device and is the basis of the pivot below.
4. **Overlay** — libtesla. Loads under both Tesla and Ultrahand, so one binary
   serves both audiences; libultrahand would only theme it for one of them.
5. **Measurement** — gcprobe covers the tick-timestamp side. A 240 fps camera is
   still what makes any published end-to-end latency claim credible.
6. **Build** — `build.ps1` stages to a space-free temp dir, because devkitPro's
   Makefiles cannot handle the spaces in this project's path.

## 7. The RE, and where it landed

This was the blocker; it is now largely done, statically. Using a firmware dump
(two versions, 20.5.4 and 16.0.3, with a `prod.keys` file), `tools/` grew an NCA
reader, an NSO flattener and a pattern scanner, and the `usb` sysmodule was
disassembled with devkitA64's objdump.

Results are in [docs/patches.md](docs/patches.md). In short:

- `hid`'s `.rodata` device table contains `057e:0337`, so **Q1 is answered
  statically**: `hid` claims the adapter and no homebrew process can own it.
- The xHCI Endpoint Context DWORD0 construction in `usb` was located, including
  the exact `ldrb`/`bfi` pair that writes the Interval field.
- The 32-byte window around it is unique in each image and byte-identical
  between 16.0.3 and 20.5.4 — a sound pattern anchor.
- An eight-for-eight instruction clamp patch is specified and assembler-verified.

What remains is no longer reverse engineering, it is verification: the patch is
untested, it is global rather than adapter-scoped, and it is still unknown
whether `hid` consumes reports on completion or on its own timer. Phase 0 is
still the gate.

## 8. Pivot options if the RE is not worth it

**A. Mayflash-style adapter driver (PC mode).** In PC mode a Mayflash adapter
enumerates as `0079:1846`, which Horizon does not recognise — so `hid` leaves it
alone, homebrew can acquire it, and the driver picks its own `bInterval` with no
patching at all. sys-con's architecture, minus the blockers. It would deliver
GameCube controllers on Switch at a *higher* polling rate than the official
adapter can reach natively. It does not help official WUP-028 owners, which is
the catch.

**B. Ship gcprobe as a standalone diagnostic.** Small but real: nobody else has
published measured `usb:hs` interval numbers for Horizon, and it is the tool
anyone attempting the RE would need first.

**C. Hardware.** A device that reports `bInterval=1` gets the fast rate for free,
which is what the ESP32-S3 style adapters do. Outside the scope of a plugin, but
it is the honest answer to "how do I actually get 1000 Hz on a stock console."
