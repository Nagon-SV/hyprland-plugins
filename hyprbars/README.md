# hyprbars (patched fork)

A patched fork of [hyprbars](https://github.com/hyprwm/hyprland-plugins/tree/main/hyprbars)
from [hyprwm/hyprland-plugins](https://github.com/hyprwm/hyprland-plugins), based on
upstream commit `2e03a09` (the pin for Hyprland 0.57.x).

It adds extra styling and window-decoration features on top of the upstream
plugin:

- `hover_bg_color` / `hover_fg_color` — button background and glyph color while
  hovered;
- `radius` / `hover_radius` — corner radius of the button background (default
  is a full circle), per button;
- `icon_size` — button glyph size;
- per-bar button glyph cache: hovering a button in one window no longer affects
  buttons in other windows;
- `bar_icon_enabled` / `bar_icon_size` — application icon shown at the left of
  the bar, resolved from desktop files / icon themes, with a fallback icon;
- `hyprbars:icon` window rule — per-window icon (absolute path or icon name);
- correct rendering with `renderModif` (used by overview plugins such as
  hyprtasking): title bar color, rounding and damage are preserved in overview;
- `hl.plugin.hyprbars.api_version()` — returns `3` for this patched build.

## Building

Requires Hyprland 0.57.x development headers and the dependencies listed in
`CMakeLists.txt` (`pkg-config`, `hyprland`, `libdrm`, `libinput`, `libudev`,
`pixman-1`, `wayland-server`, `xkbcommon`).

```bash
git clone https://github.com/Nagon-SV/hyprland-plugins.git
cd hyprland-plugins
make -C hyprbars
# or: cmake -S hyprbars -B hyprbars/build -DCMAKE_BUILD_TYPE=Release && cmake --build hyprbars/build
```

Load the resulting `hyprbars/hyprbars.so` from your Hyprland config, for example:

```lua
hl.plugin.load("/path/to/hyprland-plugins/hyprbars/hyprbars.so")
```

A rebuild is needed after every Hyprland update, because plugins use internal
Hyprland headers.

## Config

All config options are in `plugin:hyprbars`:

```lua
hl.config({
    plugin = {
        hyprbars = {
            bar_height = 30,
            bar_color = "rgb(202020)",
            bar_text_font = "Sans",
            bar_text_size = 12,
            bar_text_weight = "bold",
            bar_text_align = "left",
            bar_icon_enabled = true,
            bar_icon_size = 16,
            bar_padding = 8,
            on_double_click = "",
        },
    },
})
```

| property | type | description | default |
| --- | --- | --- | --- |
| `enabled` | bool | whether to enable the bars | `true` |
| `bar_color` | color | bar's background color | |
| `bar_height` | int | bar's height | `15` |
| `bar_blur` | bool | whether to blur the bar. Also requires the global blur to be enabled. | `false` |
| `col.text` | color | bar's title text color | |
| `bar_title_enabled` | bool | whether to render the title | `true` |
| `bar_text_size` | int | bar's title text font size | `10` |
| `bar_text_weight` | font weight | bar's title text weight. Named (`thin`, `light`, `normal`, `medium`, `semibold`, `bold`, `ultrabold`, `heavy`, ...) or integer 100-1000 | `400` |
| `bar_text_font` | str | bar's title text font | `Sans` |
| `bar_text_align` | left, center | bar's title text alignment | `center` |
| `bar_buttons_alignment` | right, left | bar's buttons alignment | `right` |
| `bar_part_of_window` | bool | whether the bar is a part of the main window (if it is, stuff like shadows render around it) | |
| `bar_precedence_over_border` | bool | whether the bar should have a higher priority than the border (border will be around the bar) | |
| `bar_padding` | int | left / right edge padding | `7` |
| `bar_button_padding` | int | padding between the buttons | `5` |
| `bar_icon_enabled` | bool | whether to show the application icon in the bar | `true` |
| `bar_icon_size` | int | application icon size | `16` |
| `icon_on_hover` | bool | whether the icons show on mouse hovering over the buttons | `false` |
| `buttons_on_hover` | bool | whether the buttons are only drawn while the cursor is over the bar | `false` |
| `inactive_button_color` | color | buttons bg color when window isn't focused | |
| `on_double_click` | str | command to run on double click of the bar (not on a button) | |

## Buttons

In Lua config, use `hl.plugin.hyprbars.add_button`:

```lua
hl.plugin.hyprbars.add_button({
    bg_color = "rgb(404040)",
    fg_color = "rgb(ffffff)",
    hover_bg_color = "rgb(ff4040)",
    hover_fg_color = "rgb(000000)",
    size = 20,
    icon_size = 12,
    radius = -1,
    hover_radius = -1,
    icon = "X",
    action = "hyprctl dispatch 'hl.dsp.window.close()'",
})
```

Button keys:

| key | type | description |
| --- | --- | --- |
| `bg_color` | color | background color |
| `fg_color` | color | glyph color |
| `hover_bg_color` | color | background color while hovered (optional) |
| `hover_fg_color` | color | glyph color while hovered (optional) |
| `size` | number | button size |
| `icon_size` | number | glyph size (default `0.62 * size`) |
| `radius` | number | corner radius of the background, `-1` = full circle (default `-1`) |
| `hover_radius` | number | corner radius while hovered, `-1` = full circle (default `-1`) |
| `icon` | str | glyph / icon text |
| `action` | str | command to run on click |

`hl.plugin.hyprbars.set_title` shows a title of your choosing in a window's bar
in place of the window's own. It takes a window or a window selector, and the
title; leaving the title out shows the window's own title again:

```bash
hyprctl eval 'hl.plugin.hyprbars.set_title("address:0x55d1a2b3c4d0", "Notes")'
hyprctl eval 'hl.plugin.hyprbars.set_title("address:0x55d1a2b3c4d0")'
```

## Window rules

Hyprbars supports the following _dynamic_ [window rules](https://wiki.hypr.land/Configuring/Window-Rules/):

- `hyprbars:no_bar` — disables the bar on matching windows;
- `hyprbars:bar_color` — sets the bar background color on matching windows;
- `hyprbars:title_color` — sets the bar title color on matching windows;
- `hyprbars:icon` — sets a custom icon for matching windows (absolute path or
  icon name from the icon theme).

Example:

```lua
hl.window_rule({
    name = "myClass-red-bars",
    match = { class = "^(myClass)$" },
    ["hyprbars:bar_color"] = "rgb(ff0000)",
    ["hyprbars:icon"] = "/path/to/icon.svg",
})
```

## License

BSD 3-Clause License, same as upstream hyprland-plugins. See the repository
`LICENSE` file.
