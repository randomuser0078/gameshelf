# Known art

Pictures for games Game Shelf already knows, one folder per title id (16 hex digits, upper case):

    <TITLEID>/cover.jpg    box front (1000 x 1620)
    <TITLEID>/shot.jpg     background screenshot (1920 x 1080)
    <TITLEID>/label.*      cartridge label (optional)
    <TITLEID>/info.json    spineTop, spineTitle, accent, description (title is ignored: the package's own name is kept)

When Add Game (the recompiler's tools/addgame.py) puts a game on the shelf, anything the person hasn't set
(empty pictures, the automatic spine text, colour and description) is filled from here. Installed with the package
to /usr/share/gameshelf/known-art; the copy in this repository is used when the package isn't installed.
