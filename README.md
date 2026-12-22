# LibreSprite-ALE

ALE lacks emulation. An extension runtime for LibreSprite that runs `.aseprite-extension` packages through Lua 5.4 and the stock QuickJS engine.

![Magic Pencil outline with identical settings, Aseprite left, LibreSprite-ALE right](parity.png)

## install

Open the `.aseprite-extension` file with File > Open, or unzip it into `~/.config/libresprite/extensions/`.

## build

```sh
mkdir build && cd build
cmake .. -G Ninja
ninja libresprite
```

Clone with submodules. Third party code ships in tree, including Lua 5.4, so no system lua is needed.

## status

| extension | state |
| :--- | :--- |
| Magic Pencil 2.0.5 | works |
| Center Image 2.2.0 | works |
| Particle Effect Generator 1.2.1 | works |
| Aseprite 95 Theme 2.2 | works |

## scope

Behavior compatible reimplementation for running extensions. No Aseprite code is included. Stays under GPLv2 like upstream.

## credits

Aseprite by David Capello. LibreSprite for the open fork and the QuickJS base. Magic Pencil by Kacper Woźniak, the extension everything is tested against.
