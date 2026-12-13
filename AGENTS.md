# TurboWallpaper contributor instructions

## Keep Codex usage low

The maintainer has a limited monthly Codex budget. Use the least expensive approach that reliably completes the request.

- For a trivial task, prefer one small local edit or deterministic command. When delegation saves work, use a single low-cost agent such as GPT-6 Luna with low reasoning effort if available. Give it only the context it needs. If a cheaper model is unavailable, handle the task directly. Avoid parallel agents for routine work.
- Inspect the working tree and reuse existing builds, logs and test results when they still cover the change. Read relevant excerpts, filter verbose output and avoid repeated polling.
- Run focused checks first. Skip builds for prose-only changes. Reserve full suites, long benchmarks, soak tests and hardware matrices for release requirements, explicit requests or a concrete regression. Reuse running jobs and collect their results once.
- Keep updates brief. Report what changed, what passed and what remains unverified. Never imply that an omitted check passed.

## Windows development

- Preserve the installed wallpaper, playback state, startup registration and user preferences. Use an isolated test profile for controller tests.
- Stage specific files. Keep personal media, model downloads, local profiles and test artifacts out of Git.
- Keep optional effects lightweight when disabled. Check pause and resume behavior when changing rendering or audio scheduling.
- Require green Windows CI before merging. Keep releases in preview until their acceptance criteria are met.
