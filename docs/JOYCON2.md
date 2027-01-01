# Switch 2 Joy-Cons

Game Shelf can use Switch 2 Joy-Cons (Joy-Con 2) over Bluetooth on Linux: as a pair or one each, with motion, HD rumble
(each Joy-Con its own side) and the real mouse sensor. It is new and has been tested on one PC, so it is off until you
switch it on. Switch 1 Joy-Cons and other controllers need none of this: they work as before.

## What you need

- A PC with Bluetooth LE (any adapter from the last ten years).
- Linux with BlueZ. Not on Windows yet.

## 1. Set the PC's Bluetooth timing (once)

A Joy-Con 2 sends its state every 7.5 ms, and BlueZ asks for a slower link unless told otherwise. Without this step the
Joy-Cons connect, but their input arrives late and in bursts.

Add these lines to `/etc/bluetooth/main.conf` (as root), under the `[LE]` heading (add the heading if it is not there):

```
[LE]
MinConnectionInterval=6
MaxConnectionInterval=6
```

Then restart Bluetooth: `sudo systemctl restart bluetooth`. Other Bluetooth devices keep working as they did.

## 2. Switch it on for a game

1. Close the game.
2. Open the game's switches file: in the Game Shelf folder (**Options → Folders → Open Game Shelf folder**),
   `Games/<the game's name>/Settings/<name>.env` (make the file if there is none).
3. Add these two lines and save:

```
SWR_JOY2_BLE=1
SWR_JOY2_BOND=1
```

`SWR_JOY2_BOND=1` pairs the Joy-Con with this PC the first time, so that afterwards a press of a button connects it.
This replaces the Joy-Con's pairing with your console: to use it on the console again, pair it there as you would a new
controller. Leave the line out to keep the console's pairing, and hold **Sync** each time instead.

## 3. Connect

- The first time: on the home screen choose **Add controller** and hold the small **Sync** button on each Joy-Con until
  its lights run. Game Shelf lists the Joy-Cons it has seen.
- After that: press any button on the Joy-Con.
- **Combine Joy-Cons** and **Separate Joy-Cons** (pause menu, Players) work as for Switch 1 Joy-Cons: two as one
  controller, or one each for two players. A game mode that takes pairs only asks you to combine them.

## What works

| | |
|---|---|
| Buttons and sticks | yes, as a pair and one each (held sideways) |
| Motion | yes |
| HD rumble | yes, each Joy-Con its own side. `rumble_hd` (percent) in the pause menu's tuning changes its strength |
| Mouse sensor | yes: player 1's right Joy-Con (the left one if it is held alone), in games that use it |
| Battery level | not yet |
| The C button | not yet |
| Switch 2 Pro Controller | not yet |

## Good to know

- Bluetooth headphones on the same radio cost input: with sound streaming to them, up to about a quarter of the
  Joy-Cons' reports were lost in our measurements. Wired sound or a second Bluetooth adapter avoids it.
- Switch Sports Resort's Skateboarding is made for the Joy-Con 2's mouse sensor. With a Joy-Con 2 it plays as on the
  console. With any other controller Game Shelf plays it another way (pull the right stick down to push off, hold R to
  jump, tilt to turn, hold ZR to brake) and shows this when the sport starts.
- If a Joy-Con does not connect, hold **Sync** again with Game Shelf in front, and look at the game's log for lines
  that start with `joy2:`.
