<!--
Read the pinned "How to contribute / open a PR" issue and CONTRIBUTING.md first.
The most valuable contribution right now is TESTING ON REAL HARDWARE and reporting
back - you do not need to send code to help.
-->

## What does this change, and why?



## Type
<!-- put an x in the boxes that apply -->
- [ ] Bug fix
- [ ] New feature
- [ ] Patch / reverse-engineering change (touches `common/gcoc_patch.h`)
- [ ] Docs only
- [ ] Tooling / build

## Checklist
- [ ] I discussed this first if it's non-trivial (linked issue/discussion: #)
- [ ] Any change to *what bytes get patched* goes through `common/gcoc_patch.h`
- [ ] `host-test` passes against a real firmware image (paste the `RESULT PASS`
      output below)
- [ ] It builds (`./build.ps1` or the relevant Makefile — say which)
- [ ] No firmware, `prod.keys`, extracted binaries, or personal identifiers
      (names, emails, machine paths) are included
- [ ] Docs stay honest — unmeasured claims are labelled as such

## host-test output (for patch changes)
```
paste `./test_patch path/to/usb.bin` output here
```

## Tested on hardware?
<!-- Have you run this on a real Switch? Which HOS/Atmosphère version? What happened? -->
