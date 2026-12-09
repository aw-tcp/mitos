# mitos

A small scriptable Wayland compositor built on wlroots. Its windows lie side by
side like the warp threads of a loom, *mitos* in ancient Greek. It has no
configuration file and no built-in language. It serves its state and its
commands as files, so any program, in any language, can read and control it.

## Build and install

Needs wlroots 0.20, wayland-server, xkbcommon, libinput and fuse3. X11
programs also need xcb and Xwayland; to build without them, from a clean
tree (`make clean`):

    make XWAYLAND= XLIBS=

Otherwise:

    make
    make install

`install` honours `DESTDIR` and `PREFIX`. It installs the binary, a session
file for display managers, and the example init as `/etc/mitos/init` unless
that file exists.

## Running

Display managers list mitos as a session. From a virtual terminal, run:

    dbus-run-session mitos

Inside another Wayland session, mitos opens in a window. It prints the name of
its Wayland socket and logs to standard error. The `quit` command, SIGINT,
SIGTERM and SIGHUP end it; Ctrl+Alt+F1 to F12 switch virtual terminals.

## Configuration

After start-up mitos runs the executable `~/.config/mitos/init`, or
`/etc/mitos/init` if there is none. The init configures mitos by writing
commands to `$MITOS_DIR/ctl`, so it can be written in any language.

- Run it again to reload. A binding for the same keys replaces the old one.
- Only at start-up does mitos pass it the argument `start`. Start the programs
  of the session there, so a reload does not start them again.
- If it fails, mitos says so on its standard error.

A minimal init:

    #!/bin/sh
    cd "$MITOS_DIR" || exit 1
    echo 'gaps 8 8' > ctl
    echo 'bind Super+Shift+Return spawn foot' > ctl
    for t in 1 2 3; do echo "bind Super+$t view-tag $t" > ctl; done
    [ "$1" = start ] && echo 'spawn waybar' > ctl

The `init` in this repository is mine: my personal configuration, the one I
use every day, left here as an example. It is a POSIX shell script that binds
and starts the programs of my setup (havoc, librewolf, waybar, fnott, grim,
cliphist, my wallpaper) and sets the mode of my monitor, DP-1. Copy it to
`~/.config/mitos/init` and adapt it to yours.

Portals and other D-Bus services need the session; export it from the init:

    dbus-update-activation-environment WAYLAND_DISPLAY XDG_CURRENT_DESKTOP=mitos

## Control files

mitos mounts its control files at `$XDG_RUNTIME_DIR/mitos-$WAYLAND_DISPLAY` and
gives their path to the programs it starts as `MITOS_DIR`.

    ctl              write commands; read the configuration, as commands
    window           link to the focused window: output's selected one
    output           link to the selected output
    events           one line for each change
    outputs/NAME/    one directory per output
      ctl            write commands; read "name value" for each file
      geometry       x y width height, in layout coordinates
      scale
      window         link to its selected window
      tags           the tags it shows, e.g. "1 3"
    windows/ID/      one directory per window; ids are never reused
      ctl            write commands; read "name value" for each file
      title
      app_id         for X11 windows, the class
      pid            the client's process; for X11, _NET_WM_PID
      output         the name of its output
      tags           its tags; empty while it is hidden
      geometry       x y width height, borders included
      state          some of: floating fullscreen maximized hidden

Reading:

- A file shows what it held when it was opened. Files hold one line; a ctl
  holds one line per item.
- Each output remembers its selected window, shown on it; going back to an
  output focuses that window again. When the selected window leaves the view
  (another tag shown, or it was hidden, closed or moved), the window shown
  there that was selected last takes its place: going back to a tag focuses
  its column again. `outputs/NAME/window` is missing while the
  output shows no window, and `window` also while a launcher holds the
  keyboard. The output's ctl shows the id as `window ID`.

Writing:

- A write holds whole lines, one command each. The first bad command fails the
  write with EINVAL; the commands before it stay applied.
- The commands of one write are applied together: no frame is drawn between
  them.
- The file chooses the target: a window's ctl acts on that window and its
  output, an output's ctl on that output, the root ctl on `window` and
  `output`.

Events: each open of `events` receives the changes made after it, as `add`,
`mod` or `del` followed by the path that changed. Open it before reading the
tree. A reader that falls behind gets EOVERFLOW from its next read and should
read the tree again.

    add windows/4
    mod windows/4/title
    mod window
    mod outputs/DP-1/tags
    del windows/4

Examples:

    cd "$MITOS_DIR"
    cat window/title                    # the focused window's title
    echo 'view-tag 2' > output/ctl      # show tag 2 on the selected output
    echo close > windows/4/ctl          # close window 4
    grep -l floating windows/*/state    # the floating windows
    cat ctl                             # the whole configuration
    while read -r op path; do           # follow the focus
        [ "$path" = window ] && cat window/title
    done < events

The mount goes away when mitos exits, even if it is killed. If one is left
after a crash, remove it:

    fusermount3 -u "$XDG_RUNTIME_DIR/mitos-wayland-1"

## Commands

A command is one line of words. Every ctl accepts every command, and so does
`bind`; a command whose window or output is missing does nothing.

Settings:

    gaps INNER OUTER                pixels, up to 1000
    border inner|outer W #RRGGBB #RRGGBB
                                    width up to 100; focused, then unfocused
    focus-follows-mouse 0|1
    mouse-modifier MODS|none        held, the left button moves a window and
                                    the right one resizes it
    keyboard layout= variant= options= repeat-rate= repeat-delay=
    pointer tap= natural-scroll= left-handed= middle-emulation= dwt= accel=
    cursor THEME SIZE               xcursor theme; size 8 to 256

Bindings and programs:

    bind KEYS COMMAND               e.g. bind Super+Shift+Return spawn foot
    unbind KEYS
    spawn COMMAND                   run with sh -c
    scratchpad NAME APP_ID COMMAND  see Windows
    quit

On an output:

    view-tag N                      show tag N, from 1 to 9
    toggle-view N                   show or hide tag N as well
    focus-next | focus-prev         focus the column to the right or left
    focus-output-next | focus-output-prev
                                    select the next or previous output and
                                    focus a window there, or none
    toggle-scratchpad NAME
    mode WxH[@HZ] | scale S | position X Y | power 0|1

On a window:

    focus                           focus it; on an output's ctl, select it
    close
    toggle-floating | toggle-fullscreen
    toggle-maximized                make its column as wide as the output;
                                    see Windows
    move-next | move-prev           trade places with the column to the
                                    right or left
    column-width R                  0.1 to 1 of the width; +R or -R changes it
    move-to-tag N | toggle-tag N
    move-to-output NAME | move-to-output-next | move-to-output-prev

Details:

- KEYS are modifiers (`Super`, `Ctrl`, `Alt`, `Shift`) and an xkb key name,
  joined by `+`: `Super+Shift+Return`. Caps Lock and Num Lock do not count.
  With Shift held, the unshifted name works too: `Super+Shift+1`.
- `keyboard` and `pointer` change only the settings they name. To switch
  layouts, clear the variant too: `keyboard layout=us variant=`. `pointer`
  settings are 0 or 1, except `accel`, from -1 to 1.
- `cursor` also sets `XCURSOR_THEME` and `XCURSOR_SIZE` for the programs
  started afterwards. Running programs keep their cursor unless they use the
  cursor-shape protocol.
- Once one output has a `position`, give every output one.

## Windows

- The strip. As in niri, each window of an output is a column of a strip
  that may be wider than the screen; the view scrolls just enough to show the
  focused column. A new window opens right after the focused one, and a
  column is `column-width` of the screen, half at first. `focus-next` and
  `focus-prev` stop at the ends of the strip; columns out of view count, and
  floating windows keep their place in the same order.
- Floating. Dialogs and fixed-size windows float, and so does any window after
  `toggle-floating` or a drag with the `mouse-modifier`.
- Fullscreen and maximized. A fullscreen window covers its output, bars
  included, and hides the other windows there, except its dialogs and the
  scratchpads. A maximized window keeps the gaps, its borders and the bars
  instead: its column becomes as wide as the output and stays in the strip,
  as niri's maximize-column. Choosing a `column-width` ends it.
- Tags. Each window has some of the tags 1 to 9, and each output shows some
  of them. Bars that list workspaces, such as waybar's `ext/workspaces`, show
  the tags of each output; clicking one shows it.
- Scratchpads. A scratchpad is a window that one key summons and dismisses, as
  in xmonad:

      echo 'scratchpad term scratch foot --app-id scratch' > ctl
      echo 'bind Super+grave toggle-scratchpad term' > ctl

  While the scratchpad has no window, `toggle-scratchpad` runs the command;
  the window with that app_id that maps afterwards floats, centered, and
  becomes the scratchpad. Once it has one, the toggle hides it, or brings it
  to the selected output. Give it an app_id of its own.

## Source

    mitos.h       types shared by the modules, and their functions
    main.c        start-up and shut-down
    output.c      outputs
    window.c      xdg-shell and X11 windows
    layout.c      the strip, tags and focus
    scratchpad.c  scratchpads
    workspace.c   the tags, as workspaces for bars
    layer.c       layer-shell surfaces
    lock.c        session lock and idle inhibition
    input.c       keyboards, pointers and the cursor
    command.c     the commands of the ctl files and the bindings
    control.c     the control files

## License

ISC; see `LICENSE`.
