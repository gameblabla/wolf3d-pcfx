# Wolfenstein 3D PC-FX

This is a port of Wolfenstein 3D for the NEC PC-FX.
It is based upon WOLF4SDL codebase and renders its graphics to KING BG0.
To save on performance, it does the following trick :
- Render it sideways to be more cache friendly and being able to leverage the KING IO's autoincrementation
- Then have KING (on BG0) rotate it back to normal

This trick alone saved 3 fps, but the rest also has a lot more of tight v810 assembly.
The average framerate hovers around 28-32

Claude was used extensively to help with the development of it :
Without it, it would have run at more like 10 fps without cuts to rendering resolution (128x240)
or mirroring the top and bottom of walls or drop the bpp to 4bpp.
I did consider those still to get 60 fps but i wanted the game to still play more like its DOS counterpart.

Saving is supported as well albeit only to internal save storage,
i did not add FX-BMP support like i did for DOOM PC-FX (yet).

Unlike Doom, this supports the full game (albeit i only played the first levels or so).

Credits to Paul Daniel for lending some more compute to this project to further optimize its speed.