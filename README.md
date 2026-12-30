# PumpkinSkills

A skill tree mod for **Pumpkin Days** (Pumpkin Online), made for [PumpkinLoader](https://github.com/surgamingoninsulin/PumpkinLoader).

You earn XP by selling, harvesting and planting. Each full XP bar gives a skill point, and you spend skill points in the skill tree to unlock crops and recipes. Locked items can't be bought, planted or crafted, but you can always sell them.

| | |
|---|---|
| Mod version | 0.2.0 |
| PumpkinLoader | 0.7.2 or newer |
| Pumpkin Days | 1.0.6 |

## Install

**Easy:** open `PumpkinLoader.exe` → **GET MODS** → pick **PumpkinSkills** → install.

**By hand:** download the zip from [Releases](../../releases) and unpack it into
`<game>\PumpkinOnline\Binaries\Win64\PumpkinLoader\Mods\PumpkinSkills\`
(the folder must hold `PumpkinSkills.dll`, `mod.json`, `skills.ini`, `skills.json` and the `art` folder).

## How to play

- An XP bar at the bottom of the screen shows your progress to the next skill point.
- **F2** opens or closes the skill tree. **Esc** closes it too.
- In the tree, click a blue skill to unlock it with a skill point. **Q/E** or the **arrow keys** scroll.
- A new save starts with 3 skill points, so you can pick your first crops. Potatoes (the tutorial crop) are never locked.
- If an NPC gives you an item as a gift, that one item unlocks for free.

**XP (defaults):** 1 XP per 10 coins you earn by selling, 2 XP per crop harvested, 1 XP per planting.
The first point needs 100 XP, and each point after that needs 10% more.

Console commands (PumpkinLoader console):

| Command | What it does |
|---|---|
| `skills` | List all skills (`*` = unlocked) |
| `unlock <skill>` | Unlock a skill with a skill point |
| `skillxp <n>` | Add XP (for testing) |
| `skilldump` | Write `items.txt` and `tree.txt` into the mod folder |

## Settings

**`skills.ini`:** the menu key (`SkillMenu`, default F2), the XP bar size and position, and the game textures the menu uses.

**`skills.json`:** the tree itself: XP rates, `XpPerPoint`, `XpGrowth`, `StartPoints`, the `Free` items, and your own skills.
Every seed that no skill covers gets a skill of its own (`AutoSeedNodes`), sorted into the tabs Vegetables, Fruit Trees, Flowers, Herbs and Hybrids.
After you load a save, `items.txt` in the mod folder lists every item name you can use.

## Build from source

You need CMake 3.20+, Visual Studio (MSVC x64) and a copy of [PumpkinLoader](https://github.com/surgamingoninsulin/PumpkinLoader) for the headers.

```bat
cmake -B build -A x64
cmake --build build --config Release
```

GitHub Actions builds the mod and its release zip.

## License

GPL-3.0, see [LICENSE](LICENSE). Fan-made; not affiliated with the Pumpkin Days developers.
