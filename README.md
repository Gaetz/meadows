# Meadows

A custom C++20 / Vulkan engine and the game it is made for: a **first-person,
semi-realistic, open-world RPG whose world is generated** — terrain, water,
forests, villages, houses, dungeons and people, from one seed.

- **One seed, one world**, the same on Windows, Linux and macOS.
- **Everything is data.** What the generators make and what a person writes are
  the same thing: reflected records in `.toml` plugins, resolved field by field,
  last writer wins. A save is one more layer.
- **Every tool writes plugins.** Any generated map or dungeon can be taken over
  by hand and shipped as a mod.
- **The simulation runs headless**, and a large test suite with it.

## Documentation

| For | Read |
|---|---|
| Players and modders | [`userdoc/README.md`](userdoc/README.md) |
| Where the project is going | [`docs/MEADOWS-PLAN.md`](docs/MEADOWS-PLAN.md) |
| How the engine is put together | [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) |
| Rules of the house, and which document covers what | [`CLAUDE.md`](CLAUDE.md) |
| Finished journals | [`docs/archive/`](docs/archive/README.md) |

## Building

CMake ≥ 3.26 and a C++20 compiler (MSVC 2022, clang or gcc). Dependencies are
pinned and fetched at configure time.

```
cmake -S . -B build
cmake --build build
./build/tests/meadows-tests -tse=slow    # the fast half of the tests
./build/game/true-adventurer
```

Developed on a MacBook Air M1 and on a PC (RTX 4070, Windows and Linux).
Generation is slow in Debug: play and test in Release.
