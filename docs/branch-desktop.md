# Branch `desktop`

**What it is.** `cloud` (see [`branch-cloud.md`](branch-cloud.md)) plus the graphical desktop:
our own Wayland compositor (a POSIX process: libwayland-server, `wl_shm`, xdg-shell, CPU
rendering to `/dev/fb0`) and a Windows-like shell on it: taskbar and Start menu, windows with
minimize/maximize/close, edge snapping, an i3-style tiling mode, Alt+Tab, a file manager
(`files`), settings (`settings`: light/dark, accent colour, wallpaper, keyboard layouts,
windows, about), a login screen from boot (`greeter`) and keyboard layouts switchable with
Super+Space. The terminal is `wlterm` (`console/term.c`).

**Build and run.** `make PROFILE=desktop`; `./web.sh x86 -d` serves the desktop at
`http://localhost` through a noVNC page (`tools/web/`); QEMU needs no display of its own.
The test account is `x` / `holamundo` (development only, see below).

**Where the code is.** `apps/compositor/` (`main.c` events and shortcuts, `wm.c` windows,
`render.c`, `shell.c` taskbar and menus, `proto.c` the Wayland protocol), `apps/files`,
`apps/settings`, `apps/greeter`, `apps/wlterm`, and the toolkit in `desktop/` (`gfx`, `theme`,
`ui`). Only the compositor and these programs are changed on this branch; the rest comes from
`cloud` by a merge.

## Critical to repair

1. **No automated test covers the desktop.** It was verified by hand and with screenshots. `make
   test` runs none of the shell, files, settings or greeter, so a change on `cloud` can break
   them silently. Add a QEMU test that starts it, moves the pointer, opens each program and
   compares a screendump (`TODO.md`, item 8, phase 4c).
2. **A known password is in the images.** `desktop/accounts/` adds `x` with the password
   `holamundo` to every desktop image. That is for development. Put it behind
   `DESKTOP_TEST_USER=1` and make the default image ask for an account at the first login. The
   `wasm` branch uses the same account in its demo, which has no authentication at all.
3. **Rendering is naïve.** The whole screen is redrawn when anything changes (no damage
   rectangles, the wallpaper copied every time), on the CPU, at one resolution. It is fine at
   1280x800 and will not be at 4K; the browser build (`wasm`) pays for each frame through a
   server call, so this cost shows there first.
4. **No screen lock, no clipboard, no accessibility.** A login screen exists but nothing locks
   the session, and the compositor has no clipboard or drag and drop (phase 5 of item 8 designs
   them as explicit channels).
5. **VM windows (phase 5) are not started.** The Linux VM has no graphical programs on the
   desktop yet.
6. **Layouts are a short list** (`console/layouts.c`); adding one is a table entry, but input
   methods (CJK and the like) are out of reach of this design.
7. **The wasm build compiles the compositor's sources too** (`apps/compositor/{main,wm,render,
   shell}.c` with `-DWEBDESK`). A change to those files has to keep both builds compiling; the
   `WEBDESK` branches are few and marked.

## Rules

- Shared-code changes go on `cloud`; this branch only touches the desktop.
- Keep each source file under 500 lines (the shell, files and settings are the longest).
- A change to the shell or a program: a screenshot in the commit's message or the test.
