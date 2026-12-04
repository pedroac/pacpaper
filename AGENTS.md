# AGENTS.md

See [pacommon/AGENTS.md](pacommon/AGENTS.md): everything there applies here.

- `src/pacpaper.c` is the wallpaper (Wayland, no GUI); `src/pacpaperconf.c` is the window, built on pacommon's
  `gui_win.c`, `gui_kit.c` and `cmdjob.c`, which are compiled from there, not copied.
- `paper.c` (the settings and the rewrite of the settings file), `image.c` (PNG, JPEG, WebP), `render.c` (pixman) and
  `haven.c` (wallhaven's address and answer) need no display: they are what `make test` covers.
- Everything that comes from outside (files, curl's output, wallhaven's answer) is checked before it is used;
  keep it so. The tunables are in `src/paper_tunables.h`.
