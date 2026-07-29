# Reverse engineering notes

> **First hardware result (FW 22.1.0): the broad patch did not work.** The
> sysmodule attached to `usb`, located the site below, wrote the 1000 Hz clamp,
> and verified it — the patched address' offset (`0x30c0c`) matched this document's
> independent RE of 22.1.0 exactly. But once the adapter re-enumerates at the
> faster rate, **Horizon's USB/HID stack drops it** (no inputs; gone from Settings
> → Controllers) until a full power-cycle. The adapter runs at 1000 Hz fine on
> Linux and the xHCI interval encoding here is correct.
>
> The second-pass patch removes confounding interactions from that test: it
> identifies `usb` through `pm:info` instead of debug-attaching to candidate
> processes (including potentially `hid`), never opens `usb:hs`, and changes
> only interval 6 (stock 8 ms) endpoints instead of globally clamping every
> slower periodic endpoint. This revision retained working controller inputs in
> its first hardware test. Because that alone could still be placebo, v0.1.7 adds
> an explicit live endpoint-context verifier.

## Runtime endpoint verification

After applying a rate and replugging the adapter, the overlay's **Verify after
replug** action briefly debug-attaches only to `usb` and scans readable memory
that is marked `MemAttr_IsDeviceMapped`. It looks for adjacent xHCI endpoint
contexts at both legal context sizes (32 and 64 bytes):

- interrupt IN, endpoint type 7, maximum packet size 37 (`0x81`);
- interrupt OUT, endpoint type 3, maximum packet size 5 (`0x02`);
- both in Running state with the same interval.

Those endpoint directions and packet sizes match the official adapter and the
Linux reference driver's targeted endpoints. Requiring the adjacent pair and
restricting the scan to DMA-visible mappings greatly reduces false matches.

The result deliberately says **target programmed**, not “measured polling
rate.” It proves a matching xHCI context carries the selected service interval.
It cannot prove `hid` keeps transfer requests queued continuously or count
completed IN transactions. Mixed stock/target candidates are reported as
inconclusive rather than guessing, since stale DMA contexts may remain visible.

Static analysis of Horizon's `usb` and `hid` sysmodules to find where a USB
endpoint's polling interval is decided. Everything below was derived from a
firmware dump with the tools in `tools/`.

Firmware examined (pattern stability across majors — signature is byte-identical
on all three):

| set | SDK |
|---|---|
| 22.1.0 | `22.2.0.0` |
| 20.5.4 | `20.5.4.0` |
| 16.0.3 | `16.2.0.0` |

Title IDs: `usb` = `0100000000000006`, `hid` = `0100000000000013`.

## Reproducing

```powershell
python tools\nca.py list <nca_dir>
python tools\nca.py dump <nca_dir> 0100000000000006 out\usb
python tools\nso.py  flat out\usb\main out\usb.bin
aarch64-none-elf-objdump -D -b binary -m aarch64 --stop-address=<text_end> out\usb.bin > usb.asm
python tools\scan.py out\usb.bin <hex_pattern>
```

`nca.py` takes `--keys` (or the `PROD_KEYS` env var) pointing at your own
`prod.keys`. `nso.py flat` lays segments out at their memory offsets, so
addresses in the disassembly are module-relative runtime addresses — which is
what a patch has to be expressed against.

## Q1 answered: `hid` claims the adapter

`hid` `.rodata` holds a table of recognised USB devices, 8 bytes per entry:

```
idVendor(u16)  idProduct_min(u16)  idProduct_max(u16)  type(u16)
```

At `0x1a38d0` in the 20.5.4 build:

```
7e 05 | 1e 20 | 1e 20 | 1c 00
7e 05 | 1f 20 | 1f 20 | 1d 00
7e 05 | 37 03 | 37 03 | 0d 00     <- 057e:0337, the GameCube adapter
7e 05 | 0e 30 | 0e 30 | 12 00
```

So `hid` recognises and acquires the adapter. That settles Q1 without hardware:
no homebrew process can own it, and every route to a higher polling rate goes
through patching a sysmodule. gcprobe section 2 should confirm this at runtime.

## The patch site

`usb` builds the xHCI Endpoint Context for each endpoint in a function at
`0x32a4c` (20.5.4). The relevant tail:

```
32af8:  stp  xzr, xzr, [x22, #48]     ; zero the 64-byte endpoint context
32afc:  stp  xzr, xzr, [x22, #32]
32b00:  stp  xzr, xzr, [x22, #16]
32b04:  stp  xzr, xzr, [x22]
32b08:  ldr  w11, [x22]               ; DWORD0
32b0c:  and  w11, w11, #0xfffffff8
32b10:  orr  w11, w11, #0x1
32b14:  str  w11, [x22]
32b18:  ldrb w11, [x19, #6]           ; endpoint's interval, xHCI-encoded
32b1c:  ldr  w12, [x22]
32b20:  bfi  w12, w11, #16, #8        ; DWORD0 bits 16..23 = Interval
32b24:  str  w12, [x22]
```

That this is Endpoint Context DWORD0 is not a guess — the instructions
immediately after write the neighbouring fields at their spec offsets:
`bfi #8, #2` (Mult), `bfi #10, #5` (MaxPStreams), `orr #0x8000` (LSA).

xHCI encodes Interval as an exponent: period = 2^Interval × 125 µs. So:

| Interval | period | rate |
|---|---|---|
| 3 | 1 ms | 1000 Hz |
| 4 | 2 ms | 500 Hz |
| 5 | 4 ms | 250 Hz |
| 6 | 8 ms | 125 Hz ← the adapter's stock `bInterval=8` |

`[x19, #6]` is the already-encoded exponent, not the raw `bInterval` — it is
`bfi`'d in with no conversion, and a 4-bit field is unpacked into it at
`0x14020` from a packed endpoint structure.

### Cross-version stability

The same 32-byte window appears **byte-identical** in both firmware sets, at
different addresses:

| firmware | address |
|---|---|
| 20.5.4 | `0x00032b08` |
| 16.0.3 | `0x000311ac` |

```
cb0240b9 6b711d12 6b010032 cb0200b9 6b1a4039 cc0240b9 6c1d1033 cc0200b9
```

**One hit in each image** — the pattern is unique, so a scanner cannot mispatch.
Identical across four firmware majors is a good sign for a pattern-based
patcher, though it is not a guarantee about future versions.

## The second-pass targeted patch

Replace the 32-byte window with a conditional substitution:
`if (interval == 6) interval = TARGET`.

```asm
ldrb w12, [x19, #6]
cmp  w12, #6              ; adapter's stock 8 ms xHCI exponent
mov  w11, #TARGET
csel w12, w11, w12, eq    ; leave every other interval unchanged
mov  w11, #1              ; original code also produces DWORD0 = 1 here
bfi  w11, w12, #16, #8
str  w11, [x22]
nop
```

Eight instructions replacing eight, so no code cave and no relocation. Encodings
were produced by `aarch64-none-elf-as`, not by hand:

| TARGET | rate | patched bytes |
|---|---|---|
| 3 | 1000 Hz | `6c1a40399f1900716b0080526c018c1a2b0080528b1d1033cb0200b91f2003d5` |
| 4 | 500 Hz | `6c1a40399f1900718b0080526c018c1a2b0080528b1d1033cb0200b91f2003d5` |
| 5 | 250 Hz | `6c1a40399f190071ab0080526c018c1a2b0080528b1d1033cb0200b91f2003d5` |

At 125 Hz or when disabled, the patcher restores the original 32 bytes exactly;
it does not install a TARGET=6 substitution.

## What is still unproven

Nothing below is settled by static analysis, and the first two could sink the
project:

1. **Does `hid` consume reports on completion, or on its own timer?** If it
   polls its own 8 ms clock, a faster bus changes nothing. Not yet investigated
   in `hid`'s disassembly; measurable directly with gcprobe section 6.
2. **Does the adapter tolerate 1 ms?** The Linux module's README warns about
   stutter and suggests 500 Hz as a fallback, on the same hardware.
3. **The substitution is not VID/PID-scoped.** Any endpoint whose encoded
   interval is exactly 6 is changed, not just `057e:0337`. Other intervals,
   including slower USB audio endpoints, are now left unchanged. A true device
   check still needs a code cave and a path from this endpoint structure to its
   parent device.
4. **`[x19, #6]` is read, not written, here.** The patch assumes the value is
   the final xHCI exponent. Strongly evidenced, not proven by execution.
5. **Whether re-opening an endpoint reconfigures it.** The patch takes effect
   when an endpoint is configured, so it needs the adapter replugged after
   patching. Whether that is sufficient, or a full device reset is needed, is
   untested.

## Suggested order of work

1. Run gcprobe. Confirm Q1, get the adapter's real `bInterval`, and answer
   whether `usb` honours a client-supplied one via section 6.
2. Apply 125 Hz/disabled and confirm it finds the site while leaving the adapter
   working; this now restores the exact stock instructions.
3. Enable 500 Hz, replug the adapter, and confirm native input and rumble still
   work before attempting 1000 Hz.
