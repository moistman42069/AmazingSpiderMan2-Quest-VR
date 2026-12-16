# Making a release (maintainers)

The launcher's updater reads this repository's **latest release**, so a release must have exactly this shape:

| What | Value |
| --- | --- |
| Tag | `vX.Y.Z`, the same as `VERSION` |
| Asset | `TASM2QuestVR-X.Y.Z.apk`, exactly that name, at most 2 GiB |
| Digest | GitHub's own `sha256` digest of the asset (it makes it itself on upload) |
| Signature | the same signing key as every build before it, or the headset refuses the update |

1. `VERSION`, and a new first entry `X.Y.Z: ...` in `assets/whats_new.txt`.
2. Every PC test: `python -I tools/test_<name>.py`, then `tools/hook_check.py`, `tools/shader_check.py`,
   `tools/port_shader_check.py`.
3. `python -I tools/build.py`. It verifies the APK and prints its SHA-256.
4. `docs/release-notes/X.Y.Z.md`, and `python -I scripts/gen_docs.py` for the generated guides.
5. Test the APK on a headset. Read its log.
6. Make the release, with the notes and the SHA-256 in its text.

Never commit the signing key, its password, an APK, or anything of the game.
