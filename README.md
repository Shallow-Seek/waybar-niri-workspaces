# waybar-niri-workspaces

A compact [niri](https://github.com/YaLTeR/niri) workspaces widget for
[Waybar](https://github.com/Alexays/Waybar) that shows the apps open in each
workspace.

![Workspaces with app icons, a count badge and a monitor separator](screenshot.png)

- One icon per app, with a count badge when it has several windows in the workspace
- One underline per workspace, highlighted for the focused one
- A thin line between monitors
- Empty workspaces are hidden, except the one you are on

Click an icon to focus the app, and click again to move on to its next window.
Click elsewhere on a workspace to switch to it.

## Compared with the built-in widget

Waybar's own `niri/workspaces` can also show app icons, with its
`workspace-taskbar` option. The differences:

| | Built-in `niri/workspaces` | This module |
|---|---|---|
| Same app opened several times | One icon per window | One icon with a count |
| Clicking an icon | Focuses that window | Focuses the app, then cycles through its windows |
| Between monitors | Nothing | A separator |
| Empty workspaces | Shown, or all hidden | Hidden, except the one you are on |

The built-in widget has more options, such as sorting, workspace names and
custom labels.

## Install

Needs a C compiler, `make`, `pkg-config`, GTK 3 and json-glib. On Arch:

```sh
sudo pacman -S --needed base-devel gtk3 json-glib
make install
```

This installs `niri-workspaces.so` to `~/.config/waybar/modules/niri-workspaces/`.

Add the module to your Waybar config, using the full path:

```jsonc
"modules-right": ["cffi/niri-workspaces"],

"cffi/niri-workspaces": {
  "module_path": "/home/you/.config/waybar/modules/niri-workspaces/niri-workspaces.so",
  "icon-size": 18,
  "all-outputs": true
}
```

Then copy the rules from [style.css](style.css) into your Waybar `style.css`,
and restart Waybar.

After updating the module, restart Waybar fully. Reloading it with `SIGUSR2`
keeps the old version in memory.

## Options

| Option | Default | Description |
|---|---|---|
| `module_path` | required | Path to `niri-workspaces.so` |
| `icon-size` | `18` | Icon size in pixels |
| `all-outputs` | `false` | Show workspaces from every monitor, not just the bar's own |

## Styling

| Selector | Matches |
|---|---|
| `#workspaces button` | A workspace. Classes: `focused`, `active`, `urgent`, `empty` |
| `#workspaces button > box` | The row of icons in a workspace |
| `#workspaces .niri-taskbar-btn` | An app icon. Class: `focused` |
| `#workspaces .count` | The count badge |
| `#workspaces .monitor-separator` | The line between monitors |

## Compatibility

Tested with Waybar 0.16.0 and niri 26.04. It uses version 2 of Waybar's CFFI
interface.

## License

[MIT](LICENSE). The CFFI declarations come from Waybar, also MIT licensed.
