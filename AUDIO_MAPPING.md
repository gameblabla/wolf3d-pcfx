# 3DO Wolfenstein 3D Audio Mapping (for Wolf-PCFX CD-DA / SFX port)

Working notes reverse-engineered from the 3DO disc rip (`../Music/Song*.wav`,
`../Sound/Sound*.aiff`) plus user listening. Not all entries are confirmed —
see confidence markers.

## CD-DA Music (Song*.wav)

Disc has exactly 9 tracks (Song132 and Song137 never existed — confirmed via
VGMPF, https://www.vgmpf.com/Wiki/index.php/Wolfenstein_3D_(3DO)).

### Playback model: indexed playlist, not per-episode switching

The Mac port (Wolf3D for Macintosh) does not select music by episode logic —
it reads a fixed-position playlist resource `rSongList` and indexes it
directly by level:

```
SongList[0]        -> title screen / menu   (StartSong(SongListPtr[0]))
SongList[1]        -> stats screen          (StartSong(SongListPtr[1]))
SongList[mapon + 2] -> gameplay, called as   StartSong(SongListPtr[gamestate.mapon + 2])
```

Every map has its own playlist slot; slots are free to repeat the same track
any number of times in any pattern — there is no special-cased "episode" or
"last level" concept in the code, that's just an emergent pattern from
repeated slot values.

**The 3DO almost certainly uses the same scheme.** Both the Mac port and the
3DO port were done by the same developer (Rebecca Heineman / Logicware)
reusing the same codebase — the Mac's `rSongList` is a resource-fork lookup
table, and the 3DO equivalent is presumably a CD-DA track-number array
indexed the same way (`mapon + 2`), just resolving to a physical track
number instead of a WAV resource ID. The "changes on the last level of an
episode" pattern the user observed is exactly what you'd see from a handful
of consecutive repeated slots followed by one differing slot (the boss
floor) — it isn't evidence against this model, it's consistent with it.

Assuming the classic Wolf3D layout (6 episodes x 10 maps: floors 1-8 regular,
floor 9 = boss, floor 10 = secret; `mapon` 0-9 per episode block, so
`SongList` index = block start + floor-index, block start = 2 + 10*episode):

| Episode | mapon block | SongList floors 1-8 (idx) | SongList boss (idx) | SongList secret (idx) |
|---------|-------------|----------------------------|----------------------|--------------------------|
| 1 | 0-9   | Song131 (idx 2-9)   | **unconfirmed** (idx 10) | **unconfirmed** (idx 11) |
| 2 | 10-19 | Song128 (idx 12-19) | **unconfirmed** (idx 20) | **unconfirmed** (idx 21) |
| 3 | 20-29 | Song138 (idx 22-29) | Song130 (idx 30)    | **unconfirmed** (idx 31) |
| 4 | 30-39 | Song135 (idx 32-39) | Song131 (idx 40)    | **unconfirmed** (idx 41) |
| 5 | 40-49 | Song135 (idx 42-49) | Song135 (idx 50)    | **unconfirmed** (idx 51) |
| 6 | 50-59 | Song128 (idx 52-59) | Song136 (idx 60)    | **unconfirmed** (idx 61) |

`SongList[0]` = Song134 (title), `SongList[1]` = Song138 (stats/victory).

**Still open:**
- Episode 1 and 2's boss-floor slots — do they differ from the regular
  track, or hold steady like episode 5 does? Song129 and Song133 are the
  only two tracks not yet placed anywhere in the table, so they're the
  prime candidates for these unconfirmed boss-floor slots (and/or the
  secret-floor slots across all six episodes, which are unconfirmed
  everywhere — nobody's completed a secret level yet to check).
- Whether "last level" as reported really means the boss floor (index 8
  in the block) as assumed above, rather than literally the highest
  `mapon` in the episode (which would be the secret floor, index 9) — worth
  double-checking against which floor number you were actually on when the
  track changed.

## Sound Effects (Sound*.aiff)

42 files total. **Fully identified by ear (user), confirmed, supersedes all
earlier partial/duration-guess mappings below:**

| File     | Symbol          | Meaning                                              |
|----------|-----------------|-------------------------------------------------------|
| Sound1   | SND_THROWSWITCH | End-level/elevator switch                             |
| Sound2   | SND_GETKEY      | Key pickup                                             |
| Sound3   | SND_BONUS       | Treasure/score chime                                   |
| Sound4   | SND_OPENDOOR    | Sliding door opening                                   |
| Sound5   | SND_DOGBARK     | Dog attack/bite bark                                   |
| Sound6   | SND_DOGDIE      | Dog death                                              |
| Sound7   | SND_ESEE        | Guard alert: "Achtung!"                                |
| Sound8   | SND_ESEE2       | Guard alert: "Halt!"                                   |
| Sound9   | SND_EDIE        | Normal enemy death voice 1                             |
| Sound10  | SND_EDIE2       | Normal enemy death voice 2                             |
| Sound11  | SND_BODYFALL    | Body hitting the floor                                 |
| Sound12  | SND_PAIN        | Enemy pain sound                                       |
| Sound13  | SND_GETAMMO     | Ammo/ordinary weapon pickup                            |
| Sound14  | SND_KNIFE       | Knife attack/contact                                   |
| Sound15  | SND_GUNSHT      | Pistol shot                                            |
| Sound16  | SND_MGUN        | Machine-gun fire                                       |
| Sound17  | SND_CHAIN       | Chaingun fire                                          |
| Sound18  | SND_FTHROW      | Flamethrower                                           |
| Sound19  | SND_ROCKET      | Rocket/needle launcher                                 |
| Sound20  | SND_PWALL       | Pushwall starts                                        |
| Sound21  | SND_PWALL2      | Pushwall stops                                         |
| Sound22  | SND_GUTEN       | Boss alert: "Guten Tag!"                               |
| Sound23  | SND_SHIT        | Mecha-Hitler alert/armor break: "Scheiße!"             |
| Sound24  | SND_HEAL        | Food/health pickup                                     |
| Sound25  | SND_THUMBSUP    | Heavy-weapon pickup/player approval                    |
| Sound26  | SND_EXTRA       | One-up orb: full heal and extra life; "All right!"     |
| Sound27  | SND_OUCH1       | Player hurt voice 1                                    |
| Sound28  | SND_OUCH2       | Player hurt voice 2                                    |
| Sound29  | SND_PDIE        | Player death                                            |
| Sound30  | SND_HITWALL     | Trying to use an ordinary wall                         |
| Sound31  | SND_KNIFEMISS   | Knife miss                                              |
| Sound32  | SND_BIGGUN      | Boss gunfire                                            |
| Sound33  | SND_COMEHERE    | Death Knight: "Come here!"                              |
| Sound34  | SND_ESEE3       | Guard alert voice variant 3                             |
| Sound35  | SND_ESEE4       | Guard alert voice variant 4                             |
| Sound36  | SND_OK          | Start-game confirmation                                 |
| Sound37  | SND_MENU        | New-game/menu sound                                     |
| Sound38  | SND_HITLERSEE   | Hitler sighting voice                                   |
| Sound39  | SND_SHITHEAD    | Dr. Schabbs sighting voice                              |
| Sound40  | SND_BOOM        | Explosion                                               |
| Sound41  | SND_LOCKEDDOOR  | Locked door                                             |
| Sound42  | SND_MECHSTEP    | Mecha-Hitler mechanical step                            |

Note: this corrects earlier guesses in this doc's history — e.g. Sound8/9/10/11
were previously mis-tagged as guard alert/death pairs by duration-clustering
before the user identified them by ear as SND_ESEE2/EDIE/EDIE2/BODYFALL. The
lesson stands: duration/byte-size match does not reliably predict semantic
content for this asset set.

Duration reference (seconds, ffprobe) for all 42 files, kept for context on
the earlier (now superseded) clustering guesses:

```
Sound1  1.021678   Sound2  0.835918   Sound3  0.278639   Sound4  2.136236
Sound5  1.393197   Sound6  2.229116   Sound7  0.835918   Sound8  0.650159
Sound9  0.743039   Sound10 0.928798   Sound11 0.557279   Sound12 0.464399
Sound13 0.650159   Sound14 0.650159   Sound15 0.557279   Sound16 0.743039
Sound17 1.021678   Sound18 0.743039   Sound19 0.650159   Sound20 3.993832
Sound21 1.207438   Sound22 1.393197   Sound23 0.650159   Sound24 1.207438
Sound25 1.300317   Sound26 1.300317   Sound27 1.021678   Sound28 1.578957
Sound29 2.693515   Sound30 0.650159   Sound31 0.278639   Sound32 0.557279
Sound33 1.671837   Sound34 0.464399   Sound35 1.021678   Sound36 0.743039
Sound37 1.021678   Sound38 1.578957   Sound39 1.393197   Sound40 0.928798
Sound41 0.835918   Sound42 0.928798
```

(Sound20, the longest entry at 3.99s, turned out to be SND_PWALL —
pushwall-starts — not a fanfare as guessed earlier.)
