# pacpaper

The wallpaper for Wayland compositors with `wlr-layer-shell`, and a small window to choose it.

- **pacpaper** draws the wallpaper (on the background layer of each monitor) and does nothing else.
- **pacpaperconf** chooses it: a color, a picture file, or a picture found on wallhaven; filled or centered; for
  every monitor or for one. It looks like the windows of [paccontrol](https://github.com/pedroac/paccontrol).

```
make                  # builds both (needs pacommon: git submodule update --init, or ../pacommon, or PACOMMON=)
make test             # unit tests, no display and no network; make sanitize runs them under ASan and UBSan
make install          # PREFIX=/usr/local, DESTDIR=; keeps a pacpaper.conf that is already there
pacpaper &            # (start it with the session)  then:  pacpaperconf
```

Needs Wayland, pixman, libpng, libjpeg-turbo, libwebp, and for the window cairo, FreeType, xkbcommon and **curl**.

## Settings

`~/.config/pac/pacpaper.conf`, `key = value` ([example](pacpaper.conf), the reference of every option):

```
wallpaper = ~/Pictures/wall.jpg     # or a color: #1e1e2e
mode = fill                         # fill | center
color = #000000                     # around a picture that does not cover the screen
wallpaper.DP-1 = #101820            # the same keys with a monitor's name: that monitor only
```

pacpaper reloads when the file changes (or on `SIGHUP`). pacpaperconf rewrites only the lines it owns, so
your comments stay.

## The window

Made to need no explanation. It shows your wallpaper now, and three ways to change it, one at a time:

- **Colors**: click one. ![Colors picker screenshot](docs/screenshot_color.png)
- **My pictures**: browse your Pictures folder (and the folders in it) and click a picture. How it is shown is
  decided for you: *as large as the screen* fills it; otherwise a picture *with transparency* is put in the middle;
  one that is *large* (60% of the screen each way) and has *nearly the screen's shape* (within 10%) fills it; any
  other, too small, is put in the middle. A picture in the middle gets the average of the colors along its edges
  behind it (`color` in the settings, which you can change by hand). ![My Picture picker screenshot](docs/screenshot_my_picture.png)
- **Pictures online**: the most popular pictures show up as soon as you open it; or type what you would like to see
  (and, if you want, click a color), press Enter, click a picture. Only "general" pictures are searched, and words
  like smoking, sexy and scary are left out (`HAVEN_EXCLUDE` in `src/paper_tunables.h`). It is always filled. It is saved in `~/.local/share/pacpaper/` and set as the wallpaper, with the first
  color that [wallhaven](https://wallhaven.cc) gives for it behind it. The search asks for pictures of your
  screen's size. ![Online Picture picker screenshot](docs/screenshot_online_picture.png)

With several screens, **Which screen?** chooses all of them or one; a choice for all of them replaces what a connected
screen had of its own. A folder with more than 150 entries shows the first ones, folders first (`PAPER_BROWSE_MAX`).
If pacpaper is not running, pacpaperconf starts it. Only one pacpaper runs on a display: another one ends at once.

## What it stores, and what it sends

- Settings: `~/.config/pac/pacpaper.conf`. Pictures chosen on wallhaven: `~/.local/share/pacpaper/`. Small
  previews of the results: `~/.cache/pacpaper/` (delete it whenever you like). `$XDG_RUNTIME_DIR/pacpaper-outputs`
  lists the monitors and their sizes, for the window, and
  `$XDG_RUNTIME_DIR/pacpaper-DISPLAY.lock` tells whether pacpaper is running.
- Color picker: the "Pick another color…" button runs **pacolor** and uses the color it prints (`#rrggbb` or
  `#rrggbbaa`; nothing printed means cancelled). To use another program, set `color_picker = command args` in
  `~/.config/pac/pacpaperconf.conf` (split at spaces, no shell).
- pacpaper uses no network. pacpaperconf runs **curl** (HTTPS only) to wallhaven **only when you open
  "Pictures online"** (the popular pictures), **press Search or click a result**. A search sends the words you typed and
  the size and color asked for; then the small previews, or the picture you clicked, are fetched.
- pacpaper keeps nothing in memory but the settings: a picture is read, drawn and freed.

## Limits

A picture is refused over 64 MiB or 64 megapixels (`paper_tunables.h`; each limit can be set when building).
Tested on Arch Linux with pacland only. Other compositors are untested. A monitor's scale is followed with
`wp_viewporter`, so a fractional scale is drawn at the monitor's real pixels.

## The service

`make install` also installs a systemd user unit, `pacpaper.service`. Each time `pacpaperconf` sets a wallpaper it
restarts that service if it is running, and otherwise runs `systemctl --user enable --now pacpaper.service`, so the
wallpaper comes back at every login. If the unit is not installed, `pacpaper` is started directly when it is not
already running.
