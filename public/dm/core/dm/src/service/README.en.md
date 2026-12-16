# DM Framework Common Services Layer (`public/core/dm/src/service/`)

> **Language**: [中文](README.md) | **English**

This directory holds **framework-level common services** (such as `gather.c` for generic N:1 fan-in aggregation, and future shared scheduling/timer/state primitives).

## Layer Boundaries

- **Scheduling model**: runs on the main event loop (`dm_default_loop()`) by default, offloading to background worker threads only for explicitly blocking or CPU-bound work.
- **Allowed dependencies**: directly calls lower layers (`infra/` and `adapter/`) without redundant pass-through wrappers.
- **Forbidden dependencies**: must never `#include` the communication layer (`link/`, `<dm/link.h>`), scenario layer (`scenario/`), plugin layer (`plug/`), or application layer (`src/`). Enforced automatically by `T-LAYER-01` (`python3 build.py check`).
- **Minimalism**: follows the 99/1 cost rule — do not create placeholder `.c` files until a genuinely shared framework service is needed.
