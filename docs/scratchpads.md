# Scratchpads

A scratchpad ("pad") is a set of windows you can hide and summon with one
key. Windows in a pad are minimised and hidden from the taskbar and the window
switcher; summoning the pad brings them to the output under the pointer, on
that output's current virtual desktop.

There is always a pad called `default`. You can configure more named pads,
and have applications go into a pad automatically when they open.

## Shortcuts

All scratchpad actions are unbound by default. Bind them in
Kinetic Settings → Keybinds (component `kineticwe`). The four actions below
act on the `default` pad.

### Suggested bindings

| Action | Suggested key |
|---|---|
| Move Window to Scratchpad | `Meta+Shift+Space` |
| Toggle Scratchpad | `Meta+Tab` |
| Cycle Scratchpad Windows | `Meta+Ctrl+Tab` |
| Restore Window from Scratchpad | `Meta+Ctrl+Shift+Space` |

- `Meta+Shift+Space` is the default for "Tiling Promote To Master"; rebind
  that first (e.g. to `Meta+Ctrl+Space`).
- The Task Switcher settings page lists `Meta+Tab` as a default for
  "Walk Through Windows", so resetting that page to defaults can take the key
  from Toggle Scratchpad.

For each named pad two extra actions appear, also unbound:
"Toggle Scratchpad: <name>" and "Move Window to Scratchpad: <name>".

## Named pads

Named pads are configured in `~/.config/kineticwe/kineticwe.kwe` (the
compositor runs with `XDG_CONFIG_HOME=~/.config/kineticwe`), one group per pad.
System-wide defaults can also live in `/etc/xdg/kineticwe.kwe`; the user file
overrides them.

```ini
[Scratchpad][Pad term]
MatchAppId=org.kde.konsole;foot

[Scratchpad][Pad notes]
MatchAppId=obsidian
```

- The pad name is the text after `Pad `. It must not be empty or `default`.
- `MatchAppId` is a `;`-separated list. A window opened afterwards goes
  into the pad if a token equals (exactly, ignoring case) its app id /
  desktop file name (without `.desktop`), its resource class or its resource
  name. If several pads match, the first by name wins.
- An app matched by `MatchAppId` opens hidden in its pad; press the pad's
  toggle shortcut to see it.
- Changes apply immediately when written via Kinetic Settings or
  `kwriteconfig6 --notify` (repeat `--group` for nested groups):

  ```sh
  kwriteconfig6 --file ~/.config/kineticwe/kineticwe.kwe \
      --group Scratchpad --group "Pad term" --key MatchAppId "kitty" --notify
  ```

  `--notify` only reaches the compositor if both use the same file, which the
  absolute `--file` path above ensures. After hand-editing the file, or if a
  change was not picked up, reload the configuration:

  ```sh
  qdbus6 org.kde.KWin /KWin reconfigure
  # or, without qdbus6:
  busctl --user call org.kde.KWin /KWin org.kde.KWin reconfigure
  ```

- Removing a pad group restores that pad's windows.
- A window you restore from a pad is never auto-admitted again while it stays
  open.

## D-Bus

Service `org.kde.KWin`, object `/Scratchpad`, interface
`org.kde.KWin.Scratchpad`. An empty name means `default`.

```sh
qdbus6 org.kde.KWin /Scratchpad toggle default
qdbus6 org.kde.KWin /Scratchpad moveActiveToPad term
qdbus6 org.kde.KWin /Scratchpad cycle default
qdbus6 org.kde.KWin /Scratchpad removeActive
qdbus6 org.kde.KWin /Scratchpad list
qdbus6 org.kde.KWin /Scratchpad members default
```

Without `qdbus6`, use `busctl`:

```sh
busctl --user call org.kde.KWin /Scratchpad org.kde.KWin.Scratchpad toggle s default
busctl --user call org.kde.KWin /Scratchpad org.kde.KWin.Scratchpad moveActiveToPad s term
busctl --user call org.kde.KWin /Scratchpad org.kde.KWin.Scratchpad cycle s default
busctl --user call org.kde.KWin /Scratchpad org.kde.KWin.Scratchpad removeActive
busctl --user call org.kde.KWin /Scratchpad org.kde.KWin.Scratchpad list
busctl --user call org.kde.KWin /Scratchpad org.kde.KWin.Scratchpad members s default
```

`members` returns the window captions.

## Behaviour

- A pad is shown on the output under the pointer, on that output's current
  desktop.
- Toggle hides the pad only if it is shown *here*; if it is shown on another
  output or desktop, toggle brings it here instead.
- Windows float while in a pad. When restored they re-join tiling at the end
  of the layout order.
- Maximised windows are unmaximised in the pad and re-maximised on restore.
  Fullscreen is not restored.
- Dialogs follow their parent window in and out of the pad.
- Cycle shows the pad; pressing it again while shown hides the current window
  and shows the next one, so once used the pad shows one window at a time.
- Activating a hidden pad window (e.g. clicking its notification) summons the
  pad.

## Known limitations

- Unminimising a pad window directly (scripts, the PlasmaWindow protocol)
  bypasses the pad.
- Window rules that set skip-taskbar/skip-switcher may override the pad's
  settings when the rules are re-evaluated.
- On X11, activation of a newly opened dialog of a hidden pad window is not
  specially handled.
- Pad state is not persisted. On Wayland clients exit with the compositor,
  so there is nothing to restore.
- Restored tiled windows go to the end of the layout order, not their old
  position.
