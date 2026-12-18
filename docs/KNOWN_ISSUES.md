# Known issues

Things that are known not to work well yet, with what to do about each. Found something else? Open an
[issue](https://github.com/randomuser0078/gameshelf/issues) (Copy diagnostics on Game Shelf's red bar gives the text to paste).

## Platforms

### Windows is not available yet

Game Shelf is Linux only for now. A Windows version is being worked on.

### Steam Deck and gamescope are untested

The Deck's graphics chip is the same family as the AMD chips that are checked, but nobody has run Game Shelf on a Deck or
inside gamescope yet, and adding a game needs a C compiler, which SteamOS does not have. Expect it not to work out of the box.

### The AppImage needs FUSE

It needs the `fusermount3` program (package `fuse3`), which most desktops install by default; the older `libfuse2` is not
needed. Without it the AppImage stops with "No suitable fusermount binary found": install `fuse3`, start the AppImage with
`--appimage-extract-and-run`, or use the tar.gz download.

## Memory

### A 16 GB PC: choose Save memory

With **Load everything up front**, a large game can need more memory than a 16 GB PC has free. Choose **Save memory** in the
first-run setup or in **Options → Graphics → Memory use**; the picture is the same, and the first visit to an area can pause
about half a second longer.

### Ocarina of Time and Mario Kart World on an integrated chip need 24 GB

An integrated chip's video memory is taken from the PC's memory, so these two games need a 24 GB PC there. Game Shelf says
so in their case.

### Adding a game needs memory too

Compiling a game's code takes several GB. On a PC with little free memory Game Shelf compiles with fewer workers at once:
the add takes longer, but fits. Close other large programs while a game is added.

## Controllers

### 8BitDo Pro 3 on its 2.4 GHz dongle keeps reconnecting in X (XInput) mode

On Linux the dongle disconnects and comes back every 30 to 60 seconds when the controller's mode switch is on **X**. The dongle
shows extra keyboard and mouse interfaces in that mode that Linux's USB input driver times out on, and the receiver resets.

**What to do:** put the controller's switch on **S** (Switch mode); the dongle is stable there. For motion controls pair the
controller over Bluetooth instead: the dongle does not pass motion on in either mode. A receiver firmware update from 8BitDo
may fix X mode; nothing in Game Shelf can.

### Joy-Cons over Bluetooth drop out or lose motion now and then

A Joy-Con can disconnect for a moment, or its motion can stutter, mostly the right one. The cause is on the Bluetooth side
(the PC's adapter putting the link into a power-saving mode, a weak signal, or a low battery), not in the game.

**What to do:** keep the Joy-Cons close to the PC and charged. If one was used on a console since it was paired, pair it
again (Game Shelf: Add controller, hold the Joy-Con's sync button, Pair). On Linux, turning off the adapter's sniff mode for
new connections helps: `sudo hciconfig hci0 lp RSWITCH` (until the next restart).

### A controller is connected but Game Shelf says Linux has no driver for it

Some controllers need a kernel driver your distribution may not ship. Add controller says so when it sees one. Try the
controller's other modes (many have a Switch or an Xbox mode) or a cable.

## Graphics

### Intel graphics is not supported yet

Games can freeze while preparing their graphics on Intel chips. On a PC that also has an NVIDIA or AMD chip, Game Shelf
never picks the Intel one by itself. On an Intel-only PC the setup check warns before you add a game.

### Stutter the first time you visit a place

The first time an area is shown, its graphics are built for your graphics card; a short note says so in the game. Visits
after that are smooth. The same happens for a few minutes after a graphics driver update.

### The graphics card stopped responding

If the driver reports that the graphics card was lost, the game closes with a message instead of freezing. Start it again;
if it happens at the same place, update the graphics driver and send the diagnostics.

### Parts of the scenery are missing on older chips

Chips without mesh shaders (NVIDIA before RTX 20 / GTX 16, AMD before RX 6000) skip the draws that need them: leaves, grass
and some effects in Ocarina of Time, for example. The first-run check says when a chip lacks them.

### Nintendo Switch Sports Resort is slow on integrated chips

On the Radeon 890M it runs at about 37 FPS; on a dedicated graphics card at 60.

## Games

### Online play does not work

Games can only reach your own PC. Online modes stay at their connection screen or say there is no connection.

### Only the games in the compatibility table are checked

Other games may run, may need fixes, or may not start. Each new game so far has needed some.
