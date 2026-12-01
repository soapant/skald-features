# Contributing

This repo holds my own features for Skald, plus community contributions.
Skald's API is unstable, so expect things to change.

## What I accept

- **Bug fixes** to existing features
- **Compatibility updates** when Skald's API changes (I'll do most of these myself)
- **New features.** I might look at them, but there are no promises or
  timeline. It depends on my time and on whether the feature fits.

## Language

Features can be written in C or Lua. Lua support isn't stable yet, so for now
write features in **C**. This will change.

## Rules for changes

1. **Public API only.** Use `skapi.h` and don't use core internals. They are
   reachable today, but that will be blocked later, and code that depends on
   them will break.
2. **One feature per folder:** the source (`.c` or `.lua`) manifest is generated automatically.
3. **Clean shutdown.** Join threads, free memory, and release resources in
   `SKALD_FEATURE_SHUTDOWN`.
4. **No surprises.** No telemetry and no hardcoded personal paths. Network
   access is only OK if the feature needs it and its README says what it
   connects to and why. I check this when reviewing.
5. **Match the existing style** and keep changes small and single-purpose.

By contributing, you agree your code is licensed under this repo's MIT License.
