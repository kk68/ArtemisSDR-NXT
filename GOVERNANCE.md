# ArtemisSDR-NXT Governance

ArtemisSDR-NXT has a single maintainer, **K0KOZ**, who decides what is merged,
what is released, and the project's direction, including its visual design.

## How changes are made

- Changes arrive as pull requests against `main` and are reviewed by the
  maintainer before merging.
- Larger changes (new dependencies, architecture or UX changes, new radio
  backends) should start as an issue describing the idea, so the approach can
  be agreed before code is written.
- Every commit must be signed, and every change must follow
  [CONSTITUTION.md](CONSTITUTION.md) and the conventions in [AGENTS.md](AGENTS.md).

## AI contributors

AI agents may fix bugs with a clear root cause, protocol-compliance problems
and build breaks on their own. They must not, without the maintainer's
approval, change visual design, UX behaviour, architecture, feature scope or
default values. Details are in [AGENTS.md](AGENTS.md), "Autonomous Agent
Boundaries".

## Relationship to AetherSDR

ArtemisSDR-NXT is derived from AetherSDR (GPL v3). Fixes may be brought over
from upstream AetherSDR when useful, following
[docs/sunsdr/UPSTREAM_INTEGRATION.md](docs/sunsdr/UPSTREAM_INTEGRATION.md).
The AetherSDR project has no role in, and gives no support for, ArtemisSDR-NXT.

## Licence

GPL v3 ([LICENSE](LICENSE)). Every distributed build is accompanied by its
source.
