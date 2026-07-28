# Third-party components

This repository bundles the following, unmodified, so it builds out of the box:

- **libtesla** (`overlay/lib/libtesla/include/tesla.hpp`) — the overlay UI
  library. Copyright (C) WerWolv. GPL-2.0-or-later.
  https://github.com/WerWolv/libtesla
- **stb_truetype** (`overlay/lib/libtesla/include/stb_truetype.h`) — font
  rasteriser used by libtesla. Public domain (or MIT at your option) by Sean
  Barrett. https://github.com/nothings/stb

Each file retains its original license header. This project as a whole is
GPL-2.0-or-later (see `LICENSE`), which is compatible with both.

No Nintendo firmware, keys, or code are included. The `common/gcoc_patch.h`
search pattern is a short byte signature used only to locate the patch site, in
the same manner as other Horizon patchers.
