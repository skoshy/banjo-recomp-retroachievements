# Repository Agent Rules

## Releases & Release Notes

When creating a release for this repository:

1. **Keep the version in sync** across all four locations before tagging:
   - `mod.toml` (`version = "X.Y.Z"`)
   - `include/ra_ipc.h` (`#define RA_MOD_VERSION_STR "X.Y.Z"`)
   - `extlib/src/http_client.cpp` (`BanjoRecompRA/X.Y.Z` fallback User-Agent)
   - `README.md` (`BanjoRecompRA/X.Y.Z` User-Agent examples)
2. **Run and verify a GitHub test build before tagging or releasing**:
   - Commit and push all release changes (including version bumps) to `main` first.
   - Trigger a manual test build of `.github/workflows/build.yml` on GitHub (`gh workflow run build.yml --ref main`, or via the GitHub Actions workflow dispatch API).
   - Wait for the test build run to complete and confirm all jobs (`build-extlib-linux`, `build-extlib-macos`, `build-extlib-windows`, and `package-release`) succeed.
   - Do not create or push the `vX.Y.Z` tag or publish the GitHub release if any job fails; fix the issue, push, and re-run the test build until it passes completely.
3. **Write human-readable release notes**:
   - Every GitHub release must include a concise, bulleted list of changes written in plain language that clearly explains what changed and why it matters to players.
4. **Publish the release with the notes when tagging** (only after the test build succeeds):
   - After pushing the `vX.Y.Z` tag, create the GitHub release with those notes using:
     `gh release create vX.Y.Z --title "Banjo-Kazooie: Recompiled — RetroAchievements vX.Y.Z" --notes "..."`
   - `.github/workflows/build.yml` will automatically attach the platform `.zip` bundles and `SHA256SUMS.txt` to the existing release without overwriting the notes.

## Code Formatting

- Before committing changes to C/C++ files (`.c`, `.h`, `.cpp`, `.hpp`), run `clang-format -i` on the modified files so they match the repository's `.editorconfig` and IDE Format on Save settings.
