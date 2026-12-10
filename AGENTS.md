# Repository Agent Rules

## Releases & Release Notes

When creating a release for this repository:

1. **Keep the version in sync** across all four locations before tagging:
   - `mod.toml` (`version = "X.Y.Z"`)
   - `include/ra_ipc.h` (`#define RA_MOD_VERSION_STR "X.Y.Z"`)
   - `extlib/src/http_client.cpp` (`BanjoRecompRA/X.Y.Z` fallback User-Agent)
   - `README.md` (`BanjoRecompRA/X.Y.Z` User-Agent examples)
2. **Write human-readable release notes**:
   - Every GitHub release must include a concise, bulleted list of changes written in plain language that clearly explains what changed and why it matters to players.
3. **Publish the release with the notes when tagging**:
   - After pushing the `vX.Y.Z` tag, create the GitHub release with those notes using:
     `gh release create vX.Y.Z --title "Banjo-Kazooie: Recompiled — RetroAchievements vX.Y.Z" --notes "..."`
   - `.github/workflows/build.yml` will automatically attach the platform `.zip` bundles and `SHA256SUMS.txt` to the existing release without overwriting the notes.

## Code Formatting

- Before committing changes to C/C++ files (`.c`, `.h`, `.cpp`, `.hpp`), run `clang-format -i` on the modified files so they match the repository's `.editorconfig` and IDE Format on Save settings.
