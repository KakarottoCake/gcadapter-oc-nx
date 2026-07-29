# Does overclocking the adapter actually help on Switch?

> **Updated hardware status.** The original broad patch made Horizon drop the
> adapter, but the ownership-safe second pass retained working inputs. Working
> inputs alone do not establish a faster rate. v0.1.7 can verify that a matching
> live-looking xHCI endpoint context is programmed for the selected interval;
> sustained transaction timing still requires an inline USB analyzer. The
> reasoning below explains why any benefit would be jitter rather than a dramatic
> reduction in average latency.

You asked for measured facts instead of my reading of a disassembly. Here they
are. There are two versions of this document's conclusion because I got it half
wrong the first time and corrected it after looking at the Lossless Adapter, as
you suggested — the correction matters, so I left the reasoning visible.

**The refined answer: yes, it helps, but for a different reason than on PC.** The
benefit is not lower *average* latency — the console's 60 Hz frame cadence caps
that. The benefit is lower latency *volatility* (jitter), and for that, 1000 Hz
is exactly the right target. This is the same thing the Input Integrity Lossless
Adapter sells, achieved in hardware; overclocking gives official-adapter owners a
software version of it.

Short version: on PC, USB polling latency is the whole latency budget, so
125→1000 Hz drops average lag. On Switch, average lag is frame-bound and barely
moves — but frame-relative *consistency* improves, and the official adapter is
the best hardware to do it on.

## What the measurements say

**1. The Switch reads controllers roughly once per frame (~16.66 ms).** Multiple
sources describe the console's input read as tied to its 60 Hz frame loop, "about
every 16 ms," not to the USB polling rate. So the pipeline downstream of USB runs
at 60 Hz no matter how fast the bus polls.

**2. On Switch, the stock GameCube adapter already ties the best controllers.**
HandHeldLegend — the people who measure this for a living and sell 1000 Hz Switch
controllers — publish a native-Switch latency table:

| controller (native Switch) | latency |
|---|---|
| ProGCC (their 1000 Hz controller) | 6 frames |
| **GameCube adapter (stock 125 Hz)** | **6 frames** |
| Switch Pro Controller | 7–8 frames |

The stock adapter at 125 Hz already matches their 1000 Hz controller at 6 frames.
There is no room below 6 frames to reclaim by polling faster, because 6 frames is
the console's floor, not the adapter's.

**3. Their own recommendation is ~120 Hz, not 1000 Hz.** They point out that
polling at ~8.33 ms (about half a frame) already gives a fresh sample to ~99% of
frames, and that faster than that buys consistency, not latency. The adapter's
stock 8 ms (125 Hz) is almost exactly that number. Nintendo, in effect, already
tuned the adapter to the console's cadence.

## The honest latency math

An input happens at a random moment. Time until the USB layer next samples it:

| rate | avg wait | worst case |
|---|---|---|
| 125 Hz (8 ms) | 4 ms | 8 ms |
| 250 Hz (4 ms) | 2 ms | 4 ms |
| 1000 Hz (1 ms) | 0.5 ms | 1 ms |

So overclocking removes at most ~3.5 ms average / ~7 ms worst-case of USB wait.
That then feeds a 16.66 ms frame read. Most of the time both the fast and slow
poll land in the same frame and the player feels nothing. In the tail — an input
that at 8 ms would just miss a frame boundary — the faster poll can pull it into
the earlier frame, saving one whole frame. So the realistic benefit is:

- **average latency:** a few ms, usually invisible against a 16.66 ms frame.
- **worst-case / consistency:** a modest reduction in "just missed the frame"
  events. Real, but small, and it is exactly the effect that already saturates
  around 250 Hz because two-plus samples per frame is enough.

My first draft stopped here and concluded "250 Hz is enough." That was wrong, and
the Lossless Adapter is what shows why.

## The correction: volatility, and why 1000 Hz is right after all

The number that matters competitively is not average latency, it is **volatility**
— how much the latency of the *same* input varies frame to frame. That is what
makes a game feel inconsistent, and it is the entire premise of the Lossless
Adapter. From SSBM_Arte's overclocking doc (the reference `gcadapter-oc-kmod`
itself cites) and Input Integrity's write-ups:

- The volatility-free ideal is polling at an exact multiple of the 60 Hz frame
  loop — **120 Hz is perfect** for 60 Hz. Every frame then reads a sample of
  identical age. No jitter.
- **You cannot hit 120 Hz through USB.** `bInterval` is whole milliseconds:
  8 ms = 125 Hz, not 120. So the stock adapter's 125 Hz does *not* evenly divide
  the 16.67 ms frame; the poll phase drifts against the frame boundary ("polling
  drift"), and the per-frame sample age wobbles by up to a full 8 ms.
- Since you can't lock to frame, "polling as fast as possible is the second-best
  option to keep latency volatility low." At 1000 Hz the worst-case sample age is
  1 ms instead of 8 ms, so the frame-to-frame wobble shrinks ~8×.

That is the same mechanism the Lossless Adapter uses — native 1000 Hz to keep the
sample the console reads always <1 ms old — and Arte specifically notes the
**official Wii U adapter has low latency volatility**, i.e. it has a good internal
sampling loop and is the *best* adapter to overclock (better than Mayflash).

So 1000 Hz is not "a number for the config screen." It is meaningfully better than
250 Hz for the one axis that competitive players care about, because the residual
volatility scales with the poll period: 1 ms of wobble at 1000 Hz vs 4 ms at
250 Hz. 1000 Hz is the correct default; the official adapter is the ideal
hardware; the honest framing is "consistency," not "less lag."

## What this does and does not change

- **Feasibility is unchanged.** The patch site is found, verified, and stable
  across firmware ([patches.md](patches.md)). If built, it will raise the rate.
- **The value proposition is real but specific.** It is a *consistency* win, not
  an average-latency win. Someone expecting the PC "Melee felt like console"
  drop in lag will not feel that; someone bothered by frame-to-frame input
  inconsistency will. That second person is most of the competitive audience.
- **The best default is 1000 Hz**, framed honestly as reduced latency volatility
  (the Lossless-Adapter benefit), with lower rates available for anyone who hits
  hardware trouble.

## Caveats on the measurements

- HandHeldLegend's table is their methodology; I could not independently verify
  frame counts, and "6 frames" is their figure.
- I found no source that dumps `hid`'s internal npad update cadence directly.
  The "~once per frame" figure is consistent across community latency testing but
  is not from a firmware trace. gcprobe cannot measure this either — it sees the
  USB layer, not the game's npad read — so confirming it would need an
  end-to-end camera latency test on hardware.
- None of this is contradicted by the disassembly; it is downstream of the code
  we found, in the part of `hid` that publishes npad state.

## Remaining uncertainty: the adapter's internal loop

One thing still unmeasured. 1000 Hz USB polling only delivers <1 ms-fresh samples
if the adapter *internally* samples the GC controllers at least that fast. If its
firmware loop is slower (say 2–4 ms), the host gets duplicate reports and the
volatility floor is set by the internal loop, not the bus. Arte's remark that the
official adapter has "low latency volatility" suggests its loop is fast, which is
why it's the recommended adapter — but the exact internal rate is not something I
could find documented, and gcprobe can partly probe it (duplicate-report rate at
1000 Hz) though not perfectly. This caps how good the result can be; it does not
change the direction.

## Bottom line

Technically: buildable, patch in hand. Practically: on Switch this is a **latency
*consistency*** improvement — the same benefit the Input Integrity Lossless
Adapter delivers in hardware, given to official-adapter owners in software — not
an average-latency drop. 1000 Hz is the right target for that, and the official
adapter is the ideal hardware for it. The correct framing in the README is
"reduce input jitter / match the Lossless Adapter's consistency," and on that
framing the project is worth building.
