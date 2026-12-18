# VCS runtime log audit — 2026-12-18

Test target: GTA Vice City Stories 20th Anniversary Edition x64.
Branch: `Molidum` (the only working branch; do not create branches).

## Confirmed from the supplied runtime logs

### Bootstrap and manager startup

- The bootstrap target validates and its IAT hooks install.
- The native frontend table validates.
- The extended menu table/backend becomes ready and `Loader::StartupMenuVcs` returns.
- The state-text lookup hook installs and receives valid pointers to UTF-16LE strings.
- The observed text bytes decode as `Main Menu`, `START GAME`, `OPTIONS`, and `QUIT GAME`.
- The diagnostic `ansi_text='M'` / `'S'` / `'O'` / `'Q'` is an ANSI-preview artifact. It is not evidence that the game strings contain only one character.
- The logged keys include `FEM_MM`, `FEP_STG`, `FEP_OPT`, and `FEP_QUI`. The custom-entry lookup does not resolve them. This is a menu integration question, explicitly deferred until the end of the port.

### Plugin and filesystem startup

- `vcs.std.vcsasi 0.1` starts and reports the native x64 module handler plus x86 bridge ABI v1.
- `vcs.std.vcsfs 0.5` starts and reports the loose-file, IMG V1, and GTA DAT overlay hooks.
- Mod Loader discovers the supplied Proper Shaders resources and the Proper Vehicle Damage ASI.
- The log records installation attempts for data/resource files, then reports normal Mod Loader startup.
- Discovery and an `Installing file` log entry prove neither successful in-process plugin execution nor that the game consumed a redirected resource.

### x86 plugin result

- `ProperShaders.asi` and `Proper Vehicle Damage.asi` are both rejected by the current x86 bridge because they do not implement its VCS bridge ABI or fail bridge initialization.
- Proper Vehicle Damage is understood to be a multi-game GTA III/VC/SA plugin (and possibly GTA III as well), not assumed to be SA-only. That legacy game coverage does not establish compatibility with the VCS 20th Anniversary x64 executable.
- Do not add a filename-specific exception. The bridge needs a real, documented compatibility mechanism and must fail closed for unsupported modules.

## Engineering decisions

1. Do not change menu string conversion or the native text renderer based on this log. The returned strings are valid UTF-16LE.
2. Keep menu work deferred until the end, as previously agreed.
3. Continue porting the original upstream Mod Loader responsibilities rather than replacing them with a parallel implementation.
4. The current `std.vcsfs` archive cache is not the upstream native streaming backend. It does not yet register new resources in VCS streaming tables or map them to native streaming/model indices.
5. Do not enable the statically observed `models/txd.dir` / `models/txd.img` pair until the actual target files and their format have been inspected.
6. Do not add VCS streaming hooks, structure offsets, or guessed IMG layouts without evidence from the exact target executable and matching archive files.

## Next implementation gate

Continue the original `std.stream` source-to-port audit and the read-only VCS archive evidence phase. Before native streaming changes, obtain/verify the actual target archive directory and image pairs, their record format, archive identity, native registration path, streaming read path, and stock fallback behavior. Until those are established, retain the current cache adapter as a clearly limited fallback and do not claim full streaming compatibility.
