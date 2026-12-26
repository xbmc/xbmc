# Make Python a first-class add-on language with pybind11

**Status:** Proposed

**Author:** sundermann

**Affected areas:** Python add-ons, script execution, shutdown, builds and packaging

**Related PRs:** [Earlier discussion](https://github.com/xbmc/xbmc/pull/28454),
[direct SWIG bindings](https://github.com/xbmc/xbmc/pull/28958)

**Forum thread:** None yet

## Summary

The goal is to make Python a first-class language for Kodi add-ons.
SWIG's support for many languages offers Kodi little benefit when we
still have to patch generated code to get Python subclassing right.
Replacing SWIG with pybind11 lets us integrate more closely with Python
and give each subinterpreter its own global interpreter lock (GIL).
Running add-ons in parallel can shorten startup and help skins with
many widgets populate the home screen sooner.
We propose enabling this by default in v23 Alpha, with an opt-out for
add-ons that need the shared GIL.

## Why

### Startup and home screen performance

At startup, several Python services can initialize while the skin
requests content for its home screen widgets. Kodi's SWIG bindings
require a shared GIL, so only one of those scripts can execute Python
bytecode at a time.

With independent GILs, those scripts can run on different CPU cores.
For example, one plug-in can prepare movie recommendations while
another builds a list of episodes to watch next. We expect the biggest
gains when several scripts spend much of their time processing data
in Python.

### Supporting Python add-ons

The [original design](https://github.com/xbmc/xbmc/pull/28454#issuecomment-5251557684)
allowed for several scripting languages. Python is the only one Kodi
registers. Supporting another scripting language would mean packaging
a second runtime, maintaining two sets of tests and documentation,
and splitting the community's work on shared add-on libraries.

Kodi can still support other languages through binary add-ons.
Languages such as Rust can produce native libraries that implement
[Kodi's C ABI](../../xbmc/addons/kodi-dev-kit/include/kodi/c-api/addon_base.h).
Kodi can load these add-ons without embedding another scripting runtime.

A C++ signature alone doesn't describe what Python callers expect.
Switching to direct SWIG bindings broke YouTube playback when
[`with xbmcvfs.File(...)` failed on exit](https://github.com/xbmc/xbmc/issues/29263).
Up Next couldn't [update a counter on its own `xbmc.Player` subclass](https://github.com/xbmc/xbmc/issues/30764).
Kodi fixed both regressions. The [second fix](https://github.com/xbmc/xbmc/pull/30767)
requires CMake to rewrite the C++ that SWIG generates.

Kodi runs several Python interpreters at once. Sharing types between
them caused [unrelated classes to pick up Kodi methods](https://github.com/xbmc/xbmc/issues/29309).
The [workaround](https://github.com/xbmc/xbmc/pull/29315) relies on
another rewrite verified only with SWIG 4.5.0 and 4.5.1. More recent
reports show [dialog subclasses retaining whole
modules](https://github.com/xbmc/xbmc/issues/30869) and [reference cycles
that Python cannot collect](https://github.com/xbmc/xbmc/issues/31193).

## What it touches

The change covers `xbmc`, `xbmcaddon`, `xbmcdrm`, `xbmcgui`, `xbmcplugin`,
`xbmcvfs` and the optional `xbmcwsgi`.
The runtime changes affect scripts, plug-ins, services, context menus,
WSGI and shutdown. Build changes cover CMake, `tools/depends`, CI and
SDK packaging. Python, add-on and platform maintainers have yet to be
notified.

## What breaks

- **Builds.** Most platforms can use [Kodi's depends build](../../tools/depends/README.md),
  which already provides [CPython 3.15.2](../../tools/depends/target/python3/PYTHON3-VERSION).
  Builds using system Python need GIL-enabled [CPython 3.13](https://www.python.org/downloads/release/python-3130/)
  (released in October 2024) or newer with development headers.
  CMake fetches the pybind11 3.1.0 headers. Packagers can drop SWIG.
- **Add-ons.** The binding switch alone requires no change to imports or
  `xbmc.python` dependencies. Daemon threads work in both GIL modes.
  With a separate GIL, CPython rejects incompatible native extensions
  and disallows `fork` and `exec`. Affected add-ons can request the shared GIL.
- **Shutdown.** Services should stop their daemon threads on abort. Kodi
  waits for all Python threads to exit before destroying the subinterpreter.
  If a worker misses the five-second shutdown deadline,
  Kodi exits without normal cleanup to avoid tearing down services the
  script is still using. Kodi saves settings first and honors pending
  power-off or reboot requests.

No changes are planned to the binary add-on ABI, skins, remotes or user data.

## Open questions

1. Is there a concrete use case for a second scripting language that
   justifies keeping the language-neutral infrastructure?
2. Which add-ons or Python modules besides `script.module.pil` need
   the shared GIL?

## Proposal

Bind the existing C++ API in `xbmc/interfaces/legacy` with pybind11.
Each module defines its Python names, arguments, defaults and ownership
rules in C++. For example, the `xbmcvfs.File` binding accepts the three
arguments Python passes to `__exit__` and calls `close()`. Keep the SDK's
`.pyi` stubs in the tree and update them alongside the bindings.

Replace the language handler registry with a single CPython runtime.
Each worker owns its invoker. The same worker thread creates, runs and
tears down the subinterpreter. Each interpreter gets its own Kodi types
and callback queues. Player events return to the Python thread that
registered the callback. On quit, Kodi stops accepting scripts, requests
cancellation and keeps processing messages so scripts can close dialogs.

Use [pybind11's subinterpreter support](https://pybind11.readthedocs.io/en/stable/advanced/embedding.html#embedding-sub-interpreters)
to give each eligible add-on its own GIL. Shared C++ state needs its
own synchronization.

pybind11 also supports [free-threaded CPython](https://pybind11.readthedocs.io/en/stable/advanced/misc.html#free-threading-support).
Allowing parallel execution *within* one interpreter would need a
separate thread-safety review and is outside this proposal.

### Why opt out in v23 Alpha?

We expect the vast majority of add-ons to work unchanged. An opt-in
would require every compatible add-on to ship an update to benefit
from parallel execution. Enabling independent GILs by default during
v23 Alpha gives authors time to test their add-ons and dependencies,
fix incompatibilities or request the shared GIL before the stable release.

Kodi keeps the shared GIL on CPython 3.13, on WebAssembly and for
scripts run without an add-on. Add-ons can opt out with
`<requires-shared-gil>true</requires-shared-gil>` under
`xbmc.addon.metadata` in `addon.xml`. Kodi checks enabled Python module
dependencies recursively, so marking `script.module.pil` covers indirect
users too.

Kodi chooses the GIL mode before starting a worker and reuses only
workers with the same mode. Retrying a script after a failed import
could repeat side effects, so Kodi reports the error and runs the
script only once.

## Options and trade-offs

- **Keep SWIG.** Kodi's SWIG bindings require all subinterpreters to
  share one GIL, so add-ons cannot run Python bytecode in parallel.
  We retain automatic wrapper and stub generation.
  Upstream has addressed [shared types](https://github.com/swig/swig/issues/3567)
  and [reference cycles](https://github.com/swig/swig/issues/3632).
  Adopting those fixes could retire some workarounds. We'd still own
  Python-specific conversion and subclass rules.
- **Use pybind11.** Each subinterpreter can have its own GIL. We can
  review Python behavior in the binding itself, but we must keep
  bindings and stubs in sync. Supporting subclasses that
  omit `super().__init__()` also relies on pybind11 internals that we
  must check on upgrades.
- **Use nanobind.** It supports [free-threaded Python](https://nanobind.readthedocs.io/en/latest/free_threaded.html).
  Its [lack of support for multiple interpreters](https://nanobind.readthedocs.io/en/latest/porting.html#removed-features)
  rules out both Kodi's existing shared-GIL subinterpreters and the
  proposed per-interpreter GIL.
- **Use the CPython C API directly.** This gives us full control but
  leaves Kodi responsible for reference counting, conversions and
  exception handling across every module.

## Could it be isolated?

Kodi embeds Python and owns script execution, so an add-on cannot
replace this layer. Switch the modules together because they exchange
objects. For example, `xbmcgui.ListItem.getVideoInfoTag()` must return
an `xbmc.InfoTagVideo` from the same interpreter. We can keep the shared
GIL throughout the binding migration and enable parallelism separately.

## Merge plan

1. Capture the SWIG API in stubs and test existing Python behavior.
2. Move invoker ownership to script workers while retaining SWIG.
3. Switch all modules to pybind11 together, update builds and packaging,
   and remove SWIG. Run the same compatibility tests.
4. Move interpreter teardown to workers and test cancellation and quit.
5. Add GIL selection and test both modes across platforms with real
   add-ons and native modules.
6. Enable independent GILs by default during v23 Alpha in a separate PR
   so we can revert that change independently.

Each step should build and run existing add-ons.

## Proof of concept

The [pybind11 branch](https://github.com/sundermann/xbmc/tree/pybind11)
implements the series. Run the following in a Python-enabled build directory.

```sh
cmake --build . --target kodi-test
./kodi-test --gtest_filter='TestPythonBindings.*:TestPythonRuntime*.*:TestScriptInvocationManager.*'
```

All 73 tests passed on macOS with CPython 3.15. They check names against
the stubs and exercise Python behavior, interpreter isolation, daemon
threads, worker reuse and shutdown. To check the two leaks separately,
repeat the scripts in [#30869](https://github.com/xbmc/xbmc/issues/30869) and
[#31193](https://github.com/xbmc/xbmc/issues/31193) and verify that
memory use levels off across runs.

## History

- 2026-12-12 — Initial proposal based on the pybind11 proof of concept.
- 2026-12-21 — Daemon threads no longer require the shared GIL.
