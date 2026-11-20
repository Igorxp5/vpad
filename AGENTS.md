# AGENTS.md

Operational instructions for any agent working in this repository. These rules
are mandatory unless the user explicitly overrides them for a task.

## Read order before doing work

1. `docs/PLAN.md` — current milestone and next step.
2. `docs/ARCHITECTURE.md` — design, modules, interfaces and conventions.
3. `docs/RESEARCH.md` — evidence for Linux input, uinput, udev, Cemu, PCSX2 and
   Steam behavior.

Do not start implementing a feature without identifying which milestone it
belongs to and what the next unfinished step is.

## Source of truth

- Prefer `docs/RESEARCH.md` over web searches for questions about udev, uinput,
  evdev, Cemu, PCSX2, Steam, SDL and force feedback.
- If `RESEARCH.md` is silent or appears wrong, consult the upstream references
  listed at its end, then update `RESEARCH.md` in the same change.
- Do not invent kernel or SDL behavior. If something cannot be verified, say so
  and mark it as an assumption in the docs.

## Testing requirements

- Every feature must include tests for the **successful path** and for at least
  one **error-handling path** (invalid input, missing permission, failed
  syscall, malformed config, absent device, etc.).
- Before every commit, run the full test suite:
  ```sh
  make test WERROR=1
  ```
  The commit must not happen if it fails.
- Hardware-dependent tests must skip with a clear message, not fail, when
  `/dev/uinput`, a controller, or a tool is unavailable.
- When adding a new module, add its unit test file in `tests/` and register it in
  the test harness.
- Prefer deterministic tests with fake file descriptors, fakes for syscalls, or
  in-memory fixtures over tests that depend on the host's physical devices.
- SDL-level verification uses the in-repo headless `vpad-sdl3-probe`
  (`make probe`), linked to the system SDL3 library. Do not add SDL as a git
  submodule and do not use GUI/interactive SDL test tools; tests must not need
  a desktop session.
- Probe-based tests treat exit code `77` as "environment unavailable" and skip,
  not fail.

## Build rules

- Language: C17, no C++.
- Compiler: **GCC 12 or newer** (any GCC reporting major version >= 12;
  clang is rejected). Override with `make CC=/path/to/gcc-16`.
- Build system: GNU `make` only.
- The Makefile must fail early with a clear message if the compiler is not
  GCC major version 12 or newer.
- Keep the build warning-clean under
  `-Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wstrict-prototypes`.
- CI equivalent is `make test WERROR=1`.

## Code conventions

- Follow `docs/ARCHITECTURE.md` §13.
- One public header per module; no implementation details in headers.
- No global mutable state outside the daemon context.
- Check every syscall and handle errors; no silent failures.
- No heap allocation in the event hot path.
- Use fixed-width integer types and explicit casts.
- Keep mapping tables data-driven and in config, not hard-coded per device.
- Log actionable messages: what failed, which device, which file and line.

## Scope discipline

- Implement against the current milestone in `docs/PLAN.md`; do not
  silently pull future-milestone work into the current change.
- Do not add a kernel module. The architecture is userspace `uinput` unless the
  user explicitly reopens that decision. Reopened 2026-11-20 (user direction)
  for exactly one exception: the M5 persistent virtual-device kernel sink
  (`docs/PLAN.md` M5, `docs/RESEARCH.md` §7.3). No other kernel module work is
  authorized.
- Do not offset the virtual product ID; unique slot identity comes from name and
  version.
- Do not edit Steam's undocumented configuration files.
- Do not require root for normal operation; use group access and udev rules.

## Documentation duties

- Update `docs/PLAN.md` when a milestone or task completes, including the
  progress log.
- Update `docs/ARCHITECTURE.md` when an interface, module, config key, file
  layout or behavior changes.
- Update `docs/RESEARCH.md` when new platform facts are discovered.
- Keep documentation free of claims that are not implemented or explicitly
  marked as future work.

## Commit protocol

Before committing:

1. `make test WERROR=1` passes.
2. `git status` and `git diff` were reviewed; no build artifacts, editor files,
   or secrets are staged.
3. Docs and plans reflect the change.
4. Commit message follows the Conventional Commits standard described below.

Do not commit unless the user asked for a commit or the task explicitly includes
one.

### Conventional Commits

All commit messages must use the Conventional Commits format:

```text
<type>[optional scope]: <description>
```

Examples:

```text
feat: something added
feat(feature-1): something new added
fix(config): reject duplicate slot definitions
docs: document force feedback bridging
test(mapping): cover inverted axes and deadzones
```

Rules:

- `type` is required and lowercase. Use `feat` for new behavior, `fix` for bug
  fixes, `docs` for documentation, `test` for tests, `build` for the Makefile or
  toolchain, `refactor` for behavior-preserving code changes, `chore` for
  maintenance, `perf` for performance, and `ci` for pipeline changes.
- `scope` is optional, lowercase, and names the module, milestone or feature,
  for example `feat(slot): add first-free policy`.
- `description` is imperative, lowercase, and has no trailing period.
- Use the body to explain why and to reference the milestone
  (`Milestone: M2`) when relevant.
- Use `!` before the colon and a `BREAKING CHANGE:` footer for breaking changes,
  for example `feat(config)!: change slot key format`.
- One logical change per commit; do not mix unrelated types.

## When unsure

Ask the user about product decisions (slot semantics, defaults, config schema).
Do not ask about routine implementation details that the architecture already
decides. Record any new product decision in `docs/PLAN.md` and
`docs/ARCHITECTURE.md`.
