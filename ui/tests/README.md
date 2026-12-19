# UI tests

`shard_ui_runtime_tests` drives the runtime offscreen: pages, navigation, data
binding, size classes and text input, through the same entry points as real
input. It needs neither a desktop nor a GPU.

```powershell
powershell -File scripts/dev.ps1 -Target shard_ui_runtime_tests -Test shard_ui_runtime_tests
```

To look at a page, use `shard --screenshot` (see `docs/UI-RUNTIME.md`).
