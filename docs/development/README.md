# Development Documentation

## Getting Started

- **[VSCode Setup](./vscode-setup.md)** - IDE configuration, extensions, and auto-deploy
- **[Shader Workflow](./shader-workflow.md)** - Fast shader iteration and deployment
- **[Nsight Perf](./nsight-perf.md)** - GPU hardware counters per render pass (Developer Tools, `NVPERF_SUPPORT`)

## Subsystems

- **[Scene Settings Framework](./scene-settings-framework.md)** - Interior/time-of-day/weather/location setting overrides, the generated catalog, and what the port left out

## Feature Internals

-   **[Neural Rendering](./neural-rendering.md)** - DLSS NGX feature 18: source layout, placement modes, colour domain
-   **[Hair Strands](./hair-strands.md)** - Mesh-to-strand hair: pipeline, conversion algorithm, LOD, style file format, unverified assumptions
-   **[Maintainability Model](./maintainability.md)** - Bottle as the maintenance baseline, provenance vs policy, and the `upstreams.yaml` / `feature-provenance.yaml` / `maintenance-policy.yaml` records
-   **[Removed Features](./removed-features.md)** - What the 2026-09-26 simplification removed, and where to restore it from
-   **[Upstream Port Tracking (archived)](./history/upstream-port-tracking-2026-09.md)** - Historical port investigations; not authoritative

## Quick Links

### Common Tasks

- **Fast shader deployment:** `cmake --build build/ALL --target COPY_SHADERS`
- **Full build with deployment:** `.\BuildRelease.bat ALL-WITH-AUTO-DEPLOYMENT`
- **Validate shader permutations:** `hlslkit-compile` (see `.claude/CLAUDE.md` "Shader validation")
- **Create a worktree with submodules + local preset:** `pwsh ./tools/new-worktree.ps1 -Name my-branch`
- **Install optional git alias:** `pwsh ./tools/install-worktree-alias.ps1`

### Build Presets

- `ALL` - Standard build (no auto-deployment)
- `ALL-WITH-AUTO-DEPLOYMENT` - Build + deploy to game directory
- `Dev` - Optimized DLL + AIO folder (`BuildDev.bat`)
- `Dev-Fast` - Fastest iteration: Ninja, /Od, DLL only (`BuildDevFast.bat`)

See `CMakePresets.json` for all available presets.

## Worktrees

Use `tools/new-worktree.ps1` when creating a new worktree for development. The script:

- Creates the worktree under a sibling `<repo>.worktrees/` directory by default
- Reuses an existing local branch or creates a new one from `HEAD`
- Runs `git submodule update --init --recursive` in the new worktree
- Copies `CMakeUserPresets.json` from the main checkout if it exists there
- Does not overwrite an existing `CMakeUserPresets.json` unless `-ForcePresetCopy` is passed

Examples:

- `pwsh ./tools/new-worktree.ps1 -Name reproj_fixes`
- `pwsh ./tools/new-worktree.ps1 -Name shader-debug -StartPoint dev`
- `pwsh ./tools/new-worktree.ps1 -Name clean-build -NoSubmodules`

If you want a Git-native command, install the optional repo-local alias:

- `pwsh ./tools/install-worktree-alias.ps1`
- Then use `git new-worktree reproj_fixes`

The alias is installed into local Git config by default, so it does not affect other users unless they opt in.

## Build Targets

| Target            | Builds DLL | Copies Shaders | Use Case               |
| ----------------- | ---------- | -------------- | ---------------------- |
| `COPY_SHADERS`    | ❌         | ✅             | Fast shader iteration  |
| `DEPLOY_ALL`      | ✅         | ✅             | Full deployment (auto) |
| `prepare_shaders` | ❌         | ✅ (AIO only)  | CI shader validation   |

## Contributing

When adding new features or documentation, please keep development docs organized under `docs/development/`.
