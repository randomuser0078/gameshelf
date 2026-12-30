# Cheats

Game Shelf has a cheats menu for four games. It is off until you switch it on for a game, and it only works with the
game version its table was made for (with any other version the Cheats page says the game has no table for its version).

| Game | Version the table is for |
|---|---|
| The Legend of Zelda: Ocarina of Time (Switch 2) | update 1.1.1 |
| Pokémon Legends: Z-A | 2.0.2 |
| Mario Kart World | the update whose main build id starts with 9E244438 |
| Mario Tennis Fever | the build whose id starts with 250A510A |

## Switching it on

1. Close the game.
2. Open the game's settings file: in the Game Shelf folder (**Options → Folders → Open Game Shelf folder**),
   `Games/<the game's name>/Settings/<name>.ini`.
3. Add the line `cheats=1` (or change `cheats=0` to `cheats=1`) and save.
4. Start the game from Game Shelf. The pause menu (**Esc**, or the controller's **Home** button) now has a **Cheats** row.

`cheats=0` takes the row away again. Cheats you left on are remembered per game.

## Your save

Cheats change the game as it runs, and the game then saves what they changed: rupees, items, caught Pokémon and
unlocks stay in the save after the cheat is off. So:

- Before the first cheat is used in a game, Game Shelf keeps a copy of the save as it was: the **No-cheats snapshot**,
  first in the game's **Saves** list. It is never removed, and restoring it brings back the save from before cheats.
- The first time you turn a cheat on, the menu asks ("First cheat in this game") and offers to go back and save first.
- Rows marked permanent (the unlocks) cannot be undone by switching them off.

## What each game has

**The Legend of Zelda: Ocarina of Time**

- Immortal, Infinite Magic, Infinite Rupees, Infinite Ammo.
- One-Hit Kills (built from a study of the game's code; tell us if an enemy survives).
- Get Item: pick any item, piece of equipment, song or dungeon key from a list and have it put in the inventory.
  Story items show up but do not move the story.

**Pokémon Legends: Z-A**

- Spawn Wild Pokémon: pick one of the 364 species the game places in the world; fresh wild spawns are that species.
- Shiny Wild Pokémon: every fresh wild spawn is shiny.
- Weak Wild Pokémon (Lv. 1): wild Pokémon are level 1 and go down in a hit or two (they also give little EXP).
- EXP Multiplier, No Move Cooldowns, Always Catch, Infinite Money.
- Get Item: pick an item and receive the most the bag holds. Items marked "(story)" are handed out and taken back by
  the game at fixed points: getting one early may confuse a quest.

**Mario Kart World**

- Unlock all characters and vehicles (permanent; done at the game's next start, with a backup of the save file first).
- Special Cup and Mirror Mode (permanent).
- Always 20 Coins.

**Mario Tennis Fever**

- Infinite Fever Shots, and Opponent has no Fever Shots.
- Unlock everything, or by group: Characters, Fever Rackets, Courts, Computer levels (Expert, Pro, Ace). Permanent.

## Good to know

- Cheats are for playing alone. Games here cannot go online at all, so nothing leaves your PC.
- A cheat can upset a game in ways nobody has seen yet. If something looks wrong, turn the cheat off, and if the save
  is affected, restore the No-cheats snapshot or an earlier save from **Saves**.
- Other games, and other versions of these four, have no table. The format is described at the top of
  `runtime/cheats.c` and the tables are `profiles/<title id>/cheats.tsv`.
