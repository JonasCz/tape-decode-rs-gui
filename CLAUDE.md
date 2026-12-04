# tape-decode-rs-gui — development rules

- **Work directly on `main`.** Commit and push to `main`; do not create or push
  session branches (`claude/...`, `ccr-...`) or open pull requests unless the
  user asks. `.claude/hooks/session-start.sh` switches cloud sessions to `main`.
- The design is `docs/PLAN.md`; divergences from upstream are logged in
  `docs/UPSTREAM.md` (plan §3.2, §9). Upstreams under `third_party/` are pinned
  submodules and are never edited in place; copied/patched files carry a
  provenance header and `// LOCAL:` markers.
- Never commit sample captures (`*.flac`, `*.wav`, raw slices) or build output.
- Build: `scripts/build.sh` (CMake + Ninja + Corrosion). GUI checks run headless
  under `xvfb-run` using the app's scripted mode (see `docs/building.md`).
