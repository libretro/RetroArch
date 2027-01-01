AGENTS.md

## Project

RetroArch is primarily written in C89. Preserve the existing language and style of the file being edited.

- New C code must be C89-compatible unless the surrounding code explicitly requires otherwise.
- Write MSVC C code in the C89 subset and keep it valid as both C and C++. Verify that it builds with `BUILD_CXX=1` (the `CXX_BUILD=1` build path).
- Do not introduce C99/C11 features into C89 code.
- Existing files written in C++, Objective-C, or another language should remain in that language.
- Follow the conventions of surrounding code rather than introducing a new style.
- Prefer the smallest change that completely solves the task.
- Preserve existing architecture

Read CODING-GUIDELINES before changing code: brace style, declarations,
stack budgets and the never-block rule for the main thread are there.
Subdirectories with rules of their own carry their own AGENTS.md.
`tools/compile_commands.py`, after ./configure, writes compile_commands.json
for clangd and other code navigation.

## Build dependencies

Normal RetroArch builds must not require Python. In particular, do not add
Python dependencies for shader generation, embedding or validation. Commit
the precompiled shader assets and the C headers needed to embed them, and
compile those committed files directly.
Keep regeneration and asset validation in explicit developer tools and CI;
never run them implicitly from ordinary Make or MSBuild targets. Do not fix
a missing Python error by adding Python as a normal build dependency.

## Copies

Remove a copy wherever one can be removed, on every change: look for one
each time a data path is written or touched, not only when asked.

- Hand data over by borrow or lend. Have the producer write into the memory
  the consumer reads (driver frame memory, a ring's write span, a device
  buffer), or have the consumer read the producer's memory in place.
- Give a borrow a stated owner and lifetime, and retire it through the rings,
  atomics and fences above, never a lock or a wait.
- A lend is an offer: it can be declined, so the copy stays as its fallback.
- Keep a copy only where nothing else can work (the owner frees or rewrites
  the memory before the reader is done, or uncached memory would be read
  back).

## Real time

RetroArch is a soft real-time system. The main, video and audio paths
must stay within a frame's budget, and a lock, a sleep or a blocking wait
on them shows up as jitter, audio underruns or extra frames of latency -
which run-ahead, hard sync and the low-latency modes cannot absorb.

The primitives allowed are the ones the concurrency actually needs:

- SPSC rings for a producer-consumer handoff (core to video, the audio
  callbacks and the like).
- Atomics for flags and simple shared state.
- Eventcounts for a wait that neither spins nor puts a sleep in front of
  the caller.

Spinlocks and busy-waiting are out: they burn power, hurt the caches and
invert priorities. Needing to block means the design is wrong; reshape it
around lends and borrows, slots allocated ahead and progress that never
waits, as the Copies section does for data. Pacing follows the same rule:
frames are timed by the audio clock or the display's vsync, never by
wall-clock sleeps, so nothing drifts and no latency is added.

## Threads

- Nothing may block: no sleeping, busy-waiting, wait-for-idle or round-trip
  waits, least of all in the threaded video wrapper and the audio pipeline.
  A design that needs to block is shaped wrong.
- Do not add locks. Use retro_atomic.h, the SPSC rings (retro_spsc.h,
  retro_waitable_spsc.h) and retro_eventcount.h.
- Guard threaded code with HAVE_THREADS, and check it with a full
  `./configure --disable-threads` build that links, not a single TU.
- No logging inside pacing or sync paths.

## Clocks

No wall clocks and no spinning, as far as there is any way to avoid them.
Each exception must be the only way, and say why in a comment.

- Do not read the clock (`cpu_features_get_time_usec()`) on a per-frame or
  real-time path. A frame has one reading, taken by `video_driver_frame()`
  and carried in `video_frame_info_t::frame_time`; whatever draws or hands
  over that frame takes "now" from it, moved on by a mark where it needs
  a later instant. A runloop iteration likewise has one reading,
  `runloop_state_t::iter_time`, and `RUNLOOP_NOW()` moves it on.
- Time a span with `CPU_FEATURES_MARK()` at each end and
  `CPU_FEATURES_MARK_TO_USEC()` of the difference, not with two clock
  reads: a mark is the perf counter where that is a register read, the
  clock where it is not.
- Do not spin on the clock, or on anything else: no loop that polls a
  time, a flag or a counter until it changes. Wait on the event that
  ends the wait (a fence, a vblank, the device's notification, an
  eventcount); a clock deadline is only a watchdog on that wait.
- Do not pace on a timer where the hardware gives a signal to pace on.

RetroArch contains deliberately complex, cross-file systems. Do not simplify, consolidate, refactor, or redesign an existing subsystem merely because its structure appears unnecessarily complicated.

Complexity may exist for compatibility, platform, driver, or architectural reasons.

When implementing a feature, find an existing feature with similar behavior and follow its implementation pattern. The current source tree takes precedence over historical examples.

Do not make unrelated cleanup or refactoring changes.

## Portability

Code that builds with GCC or Clang on Linux can still break MSVC, UWP,
griffin or old-SDK builds that you never ran. Check for these when
writing the code:

- Do not use a name that a Windows SDK header defines as a macro for a
  variable, parameter, field or function. `rpcndr.h`, which windows.h,
  D3D, DXGI, EGL and UWP headers all pull in, has `#define small char`
  and `#define hyper __int64`. `windef.h` defines `near`, `far`, `IN`,
  `OUT` and `OPTIONAL` as nothing, `objbase.h` defines `interface` as
  `struct`, and windows.h defines `min` and `max` as function-like
  macros. mingw-w64 guards some of these defines, so a mingw build is
  no proof. `tools/win_macro_names_check.py` covers `small`, `hyper`,
  `near` and `far`. To check a file by hand, compile it with
  `-Dsmall=char -Dhyper=__int64 -Dnear= -Dfar=`.
- Reserve Qt's `slots`, `signals` and `emit` in headers reachable from
  the Qt companion, including transitive C headers. Macros expand even
  after `.` and `->`. Use descriptive names such as `notice_entries`
  and update every consumer, including test harnesses. Never undefine
  Qt keywords or change include order to hide a collision.
  Before pushing shared header changes, run `sh tools/qt_keyword_check.sh`
  from the repository root with a C++ compiler. This checks the companion
  include chain without Qt. Also compile `ui_qt.cpp` and `ui_qt_widgets.cpp`
  in a Qt-enabled build when available. Report any skipped checks.
- The griffin builds (MSVC, UWP and most consoles) compile almost every
  .c file as one translation unit through `griffin/griffin.c`. So
  file-scope `static` names must be unique across all the files griffin
  joins, not just within one file. A header that defines data (shader
  source strings and the like) needs an include guard, and a name of its
  own if a sibling header for another backend defines similar data.
  Check by running `x86_64-w64-mingw32-gcc -fsyntax-only` on
  griffin.c with the build's defines, before and after the change,
  and compare the two error lists.
- Shared GL code does not spell framebuffer-object names directly.
  macOS SDKs before 10.12 (the PPC build) have only the `_EXT` names,
  and PSGL has the `_OES` names. Use the per-SDK macros the way gl2.c
  and gl_common.c do.
- A platform you cannot build still gets compiled. Force the
  platform's branch of the `#if` on and compile it on Linux, and say
  in the commit that it was checked only that way.
- Some samples read a shipping file as text and build it from a copy in
  a temporary directory. The Metal sample does this with
  `Shaders.metal`, for example. Before adding an `#include` to such a
  file, run `tools/ci_local.py which` on it and run the samples it
  lists.

- For Windows driver changes, match the guards on state, calls and
  cleanup to the implementation included by Griffin. A Windows version
  check alone can enable desktop APIs on UWP or Xbox. Check UWP imports
  against the shipped library and declare the exact SDK return type and
  calling convention when app headers omit a prototype.
- Build and link the affected UWP Release x64 solution before pushing.
  Include ANGLE when its path changes. Treat C4013, C4047 and C4018 as
  failures, including signed conditional expressions compared with
  unsigned values. Report missing workloads and any substitute checks.

### Legacy compilers and optimization safety

- Preserve the fallback paths for GCC 2.x and Visual C++ 2005 (VC8).
  Gate compiler-specific attributes, intrinsics and pragmas on verified
  support. Nest feature probes such as `__has_attribute(...)` inside a
  separate guard so older preprocessors never parse an unknown operator.
  Keep a portable implementation for compilers without the optimization.
- Treat new warnings as regressions. Check signedness after integer
  promotion, const qualifiers at API boundaries, initialization and
  unused helpers in builds where features are off. Fix the cause without
  globally disabling diagnostics or discarding const from read-only data.
- Bound element counts before multiplying by element size. Include headers,
  padding and terminators in the object-size limit (PTRDIFF_MAX on GCC).
  Checking only for size_t wraparound can still permit oversized malloc
  calls. Check borrowed buffers and heap fallbacks together. Compile the
  affected release configuration with optimization and allocation-size
  warnings enabled, including MinGW for Windows changes.
- VC8 Griffin treats C4018 and C4090 as errors. Match both branches of a
  conditional loop bound to the counter type. For a mutable callback
  context that walks read-only data, pass a cursor struct instead of
  converting a pointer to a pointer-to-const to void *. MinGW and Clang
  can accept both mistakes.
- Before pushing C, C++, header, include fragment or Griffin build changes,
  run `python3 tools/msvc2005_types_check.py --griffin` on Linux or WSL
  with Clang and i686 MinGW installed. Enable the repository pre-commit
  hook. A passing hook can still print `VC8 Griffin scan skipped`, especially
  on Windows. In that case run the full command above in WSL on the exact
  tree being pushed. Check again after rebasing over C or header changes.
  A skipped scan or a scan that reports errors leaves this check open.
  Report missing tools. A normal MinGW build alone cannot verify VC8.
- VC8 C4090 also applies when a mutable array of read-only pointers
  (`const char **`) is passed to `void *`. Check allocation macros,
  callbacks, sorting, clearing and cleanup, including error paths. Keep
  a mutable allocation owner separate from the read-only view, wrap
  borrowed pointers in a struct, or clear pointer elements individually.
  For example, follow `menu_playlist_group_slot_t` in
  `menu/menu_displaylist.c` for a table of borrowed strings. Each mutable
  slot holds a `const char *key`. Pass the slot array to `free`, `realloc`
  or `memset`. Never cast away qualifiers to silence C4090. Before
  committing, check every use of the table, including growth, first-batch
  reset, cancellation, retirement, allocation failure and final cleanup.
  Preserve pointee constness and keep C4090 enabled. The Griffin scan
  uses the Windows 2005 make target and checks implicit conversions
  across the translation unit. It cannot cover all VC8 diagnostics.
  For new failures, reproduce the error before the fix and demonstrate
  the regression check passes afterwards. Extend coverage if it missed
  the failure and check the native GitLab job after pushing.
- For shared headers, identify all consuming translation units and check
  the affected C, C++ (including Qt) and Griffin configurations. Compile
  optimized release objects as well as running syntax checks. Debug and
  syntax-only builds skip optimizer paths that can fail in release builds.
- For VC8 C1001, try simplifying the affected code first. If a workaround
  is needed, guard it with `defined(_MSC_VER) && _MSC_VER == 1400`, limit
  `#pragma optimize("", off)` to the affected function and restore the
  command-line options immediately afterwards with `#pragma optimize("", on)`.
  Document the failing compiler and build flags beside the workaround.
- Add a regression check where practical. After pushing, check the affected
  GitHub Actions and GitLab jobs on a revision containing the fix. For VC8,
  check `build-retroarch-windows-msvc05-i686` on GitLab. Report missing
  toolchains and pending or cancelled jobs. Confirm a platform-specific
  fix only after the affected toolchain passes.

## File layout

- Includes go at the top of a file, right after the initial copyright
  text, before any code, definition or declaration. A conditional
  include keeps its `#if` there too.
- When merging files into one translation unit, move each merged
  file's includes up into that top block and drop the duplicates.
  Do not leave them in the middle of the file where the merged code
  starts.
- File-scope variables (static or global) and struct, union and enum
  definitions come directly after the includes, before any function.
  A merged translation unit gathers them there too, from every file
  it joins.

## Comments

Keep comments as short as possible.

- Prefer no comment when the code is self-explanatory.
- When a comment is necessary, prefer a few words or a few lines at most.
- Explain why something is non-obvious, rather than describing what obvious code does.
- Do not add comments merely because code was changed.
- Do not describe the previous implementation or behavior unless that historical context is necessary to understand the current code.
- Do not use comments as miniature documentation or change logs.
- Prefer clear names and straightforward code over explanatory comments.

Comments should describe information that will remain useful after the current change is forgotten.

## Commit messages

Keep commit messages concise and focused.

- Explain what changed and why.
- Prefer a short subject line and a brief body when additional context is useful.
- Do not enumerate every changed file or implementation detail.
- Do not describe intermediate attempts, discarded approaches, or the development process.
- Do not explain the previous implementation unless it is necessary to understand the change.
- Keep the complete commit message below approximately 600 words.
- A commit message is not a changelog or development diary.

## Menu changes

Adding or modifying a menu option commonly requires changes in several parts of the codebase.

Do not assume that a menu option can be implemented by modifying only the file where it is displayed.

### Setting descriptors and display lists

For a `MENU_ENUM_LABEL_*` row paired with `PARSE_ONLY_*` in
`menu/menu_displaylist.c`, keep the corresponding setting identifier
visible in `menu/menu_setting.c` or `settings/settings_def_*.h`.
`tools/displaylist_setting_check.py` reads source text before macro
expansion. Pass the full label (for example,
`MENU_ENUM_LABEL_CHEAT_SEARCH_LT`) to a descriptor macro instead of
assembling it from a prefix and `LT` with `##`. A complete settings
key such as `CHEAT_SEARCH_LT` also works in a settings definition.

After changing these rows or macros, run
`python3 tools/displaylist_setting_check.py` from the repository root.
When adding or changing the check, run it on the current merged tree
as well as running `--selftest`. The self-test uses synthetic rows
and cannot catch a mismatch with existing descriptors.

### Before adding a menu option:

- Find an existing menu option with similar behavior.
- Trace its complete implementation through the menu, settings, configuration, and message systems.
- Identify every part of that pattern that applies to the new option.
- Implement the new option consistently across all required layers.
- Do not modify unrelated menu code.

#### Useful reference commits:

- 6e9aa66aea2b2b3d0687585e41bac658ac9ae252 — SMB timeout/context settings exposed as menu options.
- 434f41b935232325ed13024786653f9dfef49643 — CRT menu additions.
- 23170b82ec58c2b283a7132b85fa73e18050a5ae — MIDI device dropdown menu items.
05faba73e3fed69a5e118df2cc28d31309089243 — menu implementation example.

These are reference implementations, not fixed lists of files to modify. The required files depend on the feature.

## Shader and video backend changes

Shader functionality frequently crosses shared shader code and multiple video backends.

### When adding or modifying shader functionality:

- Find an existing shader feature with similar behavior.
- Trace the feature through the shared shader infrastructure.
- Identify every applicable shader implementation and video backend.
- Keep backend implementations consistent where the feature is supported.
- Do not update only the backend currently being tested if the feature is expected to work elsewhere.
- Check platform/backend-specific differences rather than blindly duplicating code.

#### Useful reference commits:

- da5ecaa45a862e51783eca1280f46fbfb7984ede — OriginalAspect and OriginalAspectRot uniforms.
- 2a56a827e8a97a3838a9d455f1dca442c0ffbb07 — frametime/original-FPS shader uniforms.
- 37cfa4857d064464754e800bad89ce69e81230fe — sensor shader uniforms across multiple shader and video/input backends.

These commits demonstrate the breadth of changes that may be required. They are examples of implementation patterns, not instructions to reproduce their exact file lists.

## Desktop companion UI

The desktop companion has three frontends: Qt (`ui/drivers/ui_qt*`),
Win32 (`ui/drivers/ui_win32_companion.c`) and Cocoa
(`ui/drivers/ui_cocoa_companion.m`). The companion itself is the shared
C code in `ui/companion/`; the frontends only draw it.

- Put the logic in `ui/companion/`, where every frontend uses it: state,
  layout, sorting, filtering, the saved rows, thumbnails, and what each
  action does. A frontend turns that state into native widgets, and
  native events into calls on it.
- Keep the Qt code as small and dense as possible. When working in it,
  move the logic it holds into `ui/companion/` and delete the Qt copy.
- Do not design a feature around Qt and port it later. Write the shared
  C part first, then a thin layer in each frontend.
- Qt must build on Qt 5.2, the oldest that configure accepts, and in
  the long run on Qt 4.x. Do not use Qt API newer than 5.2 when an
  older call does the job, and check against the 5.2 headers (Ubuntu
  14.04's qtbase5-dev has the 5.2.1 headers and moc). Guard with
  `QT_VERSION` only where older Qt has no equivalent, and keep the
  older branch working rather than empty.
- New code in the Qt files is C89-shaped: no lambdas, `auto` or other
  C++11 features, so it also builds with the compilers Qt 4 targets.

## Historical commits

Historical commits may be used to understand established implementation patterns.

- Treat examples as references, not specifications.
- Prefer the current source tree when it differs from an historical commit.
- Do not copy historical changes mechanically.
- Do not reproduce obsolete workarounds merely because they appear in an old commit.
- Inspect surrounding current code before applying a historical pattern.

## Before every commit

Run CI's tree-wide checks before committing; most broken CI runs come
from commits that skipped them.

- Once per clone: `git config core.hooksPath tools/hooks`. The
  pre-commit hook then runs `tools/precommit.sh` on the staged files:
  the Windows SDK macro names, overlapping copies, the Vulkan and D3D12
  wait, submit and teardown rules, the msg_hash and sublabel tables,
  the settings table, sample object directories and workflow paths.
  Each is the check its workflow runs.
- A failing hook means CI would fail. Fix the cause; do not commit with
  `--no-verify`, and do not change a checker or its allow list to let
  the commit through.
- The hook ends by listing the CI jobs the staged files reach
  (`tools/ci_local.py which`). Run each of them with
  `tools/ci_local.py run` before pushing, as the next section says.
- Without the hook, run `sh tools/precommit.sh <changed files>` by hand.

## Regression tests

Regression tests must build on both Windows and Linux.

- Do not use POSIX-only or Win32-only headers or APIs in test code without a working path for the other platform; prefer libretro-common facilities.
- Check that the test builds with a Linux toolchain and with mingw-w64 (MSYS2 MINGW64 or a cross-compiler) before submitting.

If a change touches code already covered by the GitHub CI workflow regression tests (`.github/workflows/`), run those tests locally and make sure they still pass before presenting the change.

- `tools/ci_local.py which <changed files>` lists the jobs that name them (through a sample's Makefile or a tools/ script too), the full-tree builds and the tree-wide checks.
- `tools/ci_local.py run <workflow> --job <job>` runs that job's own steps, with its configure line, flags, matrix and environment. `--dry-run` prints them, `--clean-copy` runs on a fresh worktree of HEAD plus your changes, and container jobs run in their image through docker or podman.
- Do not present a change while any of those tests fail.
- A workflow construct `ci_local.py` cannot read fails `tools/ci_local.py selftest`, which CI runs; extend the script in the same change.
- A job's Ubuntu packages go in its `APT_PKGS` and are installed once, through `.github/workflows/scripts/apt-install.sh` and its cache steps; `tools/ci_apt_check.py` fails any other `apt-get` in a runner job.

### Flaky or slow tests

- A test that fails now and then, or takes long enough to hold up the work, is fixed, not rerun: stop retrying it and make it deterministic and fast (a virtual or injected clock in place of real sleeps, a handshake in place of a timed wait, smaller fixtures), in its own commit with the reason in the message.

### Adding or changing a regression test

- Show the test failing without the fix and passing with it. A test never seen to fail proves nothing.
- Put a new step in the job that already runs its area: `tools/ci_local.py which` on a neighbouring sample names it. Within a job, steps run in order, so a step goes after any step whose output it uses. A step that takes more than a couple of minutes gets a job of its own instead of lengthening a shared one; jobs run side by side.
- A new directory under `samples/` or `libretro-common/samples/` is claimed by a workflow step in the same commit, or the unclaimed-samples job builds it on its own.
- After adding or changing a workflow step, or making one sample use another's files, run `tools/ci_paths.py` and commit the paths filters it rewrites. CI runs `tools/ci_paths.py --check` and fails on a stale filter.
- Harnesses list their sources by hand. When a change makes a shipping file call a function defined in another file, run `tools/ci_local.py which` on the calling file and build every harness it lists. Each one that links the caller needs the callee's source, or a stand-in that does what the real function does, added in the same change.

The runner image moves under the tree: Ubuntu releases bring new Mesa, Wine, ffmpeg, compilers, mingw-w64 headers and validation layers. Test what the code does, not what the current image happens to do:

- Find tools by name on the `PATH`. When a package moves one, fix it once in `apt-install.sh`, not in each step.
- Match a Vulkan validation message by its ID, which the driver's log line carries as `[ VUID-... ]`, never by its wording.
- A fixture made with an external tool (ffmpeg and the like) builds the property under test explicitly, so the tool cannot choose it. For example, give the encoder frames of its own length so timestamps reach it unchanged. Where you can, have the generator check the property, so a tool that changes fails there with a clear message rather than as a wrong result in the test.
- System headers can change dialect: newer SPA headers declare variables in `for` loops, and mingw-w64 13 hides APIs newer than the `_WIN32_WINNT` a build targets. Resolve newer Windows APIs at runtime; do not depend on what an SDK happens to declare.
- Start an X server with `xvfb-run -a`, or on a display number no other step of the job uses.
- With threads, assert only states that cannot have moved on yet: a load queued on a worker may already be finished when the next line runs.
- For GL2 and GLSL changes, use the shared framebuffer wrappers in
  gfx/common/gl2_framebuffer.h. The PowerPC build uses the macOS 10.5 SDK
  and needs EXT framebuffer names and ARB float formats. Check both the
  driver and shader as separate translation units against legacy headers.
  Keep desktop macOS guards separate from iOS and GLES.
- Keep stack frames within 2 KiB in libretro-common and 4 KiB elsewhere,
  including samples and test fixtures. Run the affected target with CI's
  optimization level, sanitizers and frame warnings enabled. ASan redzones
  and inlined helpers can exceed the limit even at `-O2`. Check callers
  when changing a shared struct or inline helper. Reuse caller scratch,
  split large frames or move large fixtures off the stack. Do not raise
  the limit or suppress the warning.

## Never commit build output

Nothing built is ever committed: no executables, objects, libraries,
archives, generated images or captures. This includes every sample and
tool harness built under samples/, libretro-common/samples/ and tools/.

Committed shader bytecode and its C embedding headers are the intentional
exception described under Build dependencies.

- Stage files by name (`git add path/file.c`), never a directory or
  `git add -A`, so a build that ran after a `make clean` cannot slip in.
- Before every commit run `git status --short` and check that each
  staged path is source, a Makefile, a script or documentation.
- A new harness whose executable name the `.gitignore` patterns do not
  cover (`*_test`, `*_test_*`) gets its own ignore line in the same
  commit that adds the harness.

## Scope of changes

Keep changes focused.

### Do not:

- reformat unrelated code;
- rename unrelated symbols;
- modernize C89 code;
- replace established patterns with preferred patterns;
- refactor neighboring code without a direct need;
- add documentation or comments solely to explain the current change;
- make speculative improvements.

If a task requires a broad change, make the breadth necessary for the feature rather than artificially minimizing the number of files changed.

A change touching many files is not inherently a problem in RetroArch. Missing a required layer of an established multi-file system is a problem.

## CI regression impact

Before delivering a change, run `tools/ci_local.py which` for every changed
source and inspect the matching workflow run steps. Build and run the affected
regressions with their workflow flags and auxiliary targets, including strict
C89, sanitizers, cross compilation and GPU validation where applicable.
A sample's default target is not a substitute for its workflow's commands.

- For libretro-common scratch buffers and inlined helpers, measure the
  optimized callers with `python3 tools/stack_budget.py` on Linux and
  both MinGW widths. Check vector tails and chunk boundaries when resizing.
- Classify every new sample executable, including secondary Makefile
  targets, in RUN_TARGETS or NORUN_TARGETS. Run it under the same flags
  as CI for runnable targets. Link isolated share drivers after changing
  cloud callbacks.
- For Metal shader changes, run the AIR verifier and compare native
  rendering with emitted Metal source on a Mac. Include zero-width
  bitfields and matrix operations when touching those emitters. Report
  native validation separately from LLVM verification.
- For bit-exact audio, test split and whole buffers with and without FMA
  on capable hardware. Compare filter state as well as output samples.
- In threaded graphics tests, drain queued work before resetting or
  reading worker counters. Count completed draws for texture reuse tests.
  Keep synchronization in the harness and preserve the original thresholds.
- For legacy ports, check math calls against the target C library and
  size pointer copies from the object being copied. Compile affected
  shared code with Clang's `-Werror=sizeof-pointer-memaccess`.

Changes to a shared structure, function or ownership contract also require
updating every source-extracting fixture and isolated backend harness that
consumes it. Search those consumers explicitly. Report platform or dependency
checks that could not run; do not describe a subset as all CI passing.
