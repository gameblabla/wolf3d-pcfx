//
//      ID Engine
//      ID_SD.c - Sound Manager for Wolfenstein 3D
//      PC-FX port
//
//      Digitized sound is real: VSWAP.WL6's 46 digi sounds, PLUS 11 pickup/
//      treasure sounds the DOS digi set never had (sourced from the 3DO
//      release instead -- see tools/gen_wolf_sfx.py's EXTRA_DIGI_3DO), are
//      baked offline into a single KING ADPCM bank, loaded off the CD into
//      KRAM page 1 at startup, and played by the two hardware ADPCM voices
//      (platform/wolf_sound.c). This file is the engine-facing half: it keeps
//      every Wolf4SDL id_sd.h signature, and maps Wolf's sound model (soundnames
//      -> DigiMap -> digi index, plus the lefttable/righttable stereo position)
//      onto those two voices.
//
//      The DOS sound-device model is gone -- see the comment at the top of
//      id_sd.h for why. There is one sound path and two volumes.
//
//      Sounds with no digitized version simply do not play. The original would
//      have fallen back to an AdLib or PC-speaker rendition of them, but both
//      of those want a synth this machine has no hardware for, and the AUDIOT
//      lumps they read are not shipped on the disc at all. What's left after
//      the 3DO-sourced extras above is mostly menu blips and score tallies.
//
//      Music is Red Book CD-DA -- the 3DO release's soundtrack, baked onto
//      this disc from ../Music/Song*.wav (cdlink's `cddadir`/`cddaheader` in
//      cdlink.txt) -- same trick doom-pcfx uses for its score, since Wolf3D's
//      own AdLib IMF wants a synth this machine doesn't have. See the Music
//      section below for how a level/menu screen resolves to a CD-DA track;
//      the mapping is reverse-engineered in ../AUDIO_MAPPING.md.
//

#include "wl_def.h"
#include "wolf_sound.h"

#define ORIGSAMPLERATE 7042

globalsoundpos channelSoundPos[MIX_CHANNELS];

//      Global variables
        boolean         SoundPositioned;
        int             SfxVolume, MusicVolume;
        int             DigiMap[LASTSOUND];
        int             DigiChannel[LASTSOUND];

        word                    NumDigi;
        digiinfo                *DigiList;

static  boolean                 SD_Started;

//      Stereo position for the NEXT SD_PlaySound, staged by SD_PositionSound
//      (see PlaySoundLocGlobal in wl_game.c). 0 = full volume on that side,
//      rising values attenuate; the engine's lefttable/righttable top out at 8.
static  int             LeftPosition, RightPosition;
static  boolean         nextsoundpos;

//      Which soundnames value each hardware voice is playing, its priority
//      (sd_priority_t, or -1 if idle), and the order the voices were started
//      in. -1 = idle. The order matters for SD_SoundPlaying, which has to
//      answer with the MOST RECENT sound, since some callers compare its
//      result against one specific sound id.
static  int             VoiceSound[WSND_VOICES];
static  int             VoicePriority[WSND_VOICES];
static  unsigned        VoiceSeq[WSND_VOICES];
static  unsigned        VoiceSeqNext;

//      Voice PREFERENCE. KING has exactly two ADPCM voices, so the split has
//      to be chosen rather than inherited: the original's DigiChannel[]
//      classes (0 = player weapons, 1 = boss weapons, -1 = anything else)
//      assume a mixer with room for all three plus overlap.
//
//      The split is by SOURCE: the world's machinery prefers one voice, the
//      things that are alive prefer the other.
//
//        VOICE_OBJECT  guns, doors, pushwalls, pickups, the level-exit switch --
//                      everything the player operates or that the map does.
//        VOICE_ACTOR   every enemy: shouts, sighting lines, attacks, deaths,
//                      the dog, boss weapons and footsteps.
//
//      Keeping these apart is what stops the pairing that happens constantly
//      and used to sound wrong when it collided: shooting a guard truncating
//      the gunshot that caused its death scream, or opening a door on top of
//      a shout swallowing one of the two. Note this deliberately puts BOSS
//      fire on the actor voice rather than with the player's guns -- a boss
//      firing is the boss, and keeping it away from the player's own weapon
//      is what stops the two gunshots that matter most in a boss fight from
//      cancelling each other.
//
//      But it is only a PREFERENCE now, not a hard pin -- see SD_ChooseVoice.
//      A sound whose preferred voice is busy first tries the OTHER voice if
//      that one is idle (two voices covering four-plus simultaneous event
//      types, e.g. a door and an enemy shout, means outright collisions on
//      one voice while the other sits idle are common), and only falls back
//      to evicting something by PRIORITY (sd_priority_t below) once both are
//      busy. That is what stops e.g. a second enemy dying while the first
//      one's death scream and the player's own gunshot are both still
//      decoding from having nowhere to go but silence.
#define VOICE_OBJECT  0
#define VOICE_ACTOR   1

//      Priority class, used only when both voices are busy and a new sound
//      wants one of them (see SD_ChooseVoice). Higher evicts lower; equal
//      priority keeps the original's behaviour (newest cuts oldest). A sound
//      that isn't important enough to evict anything is dropped outright
//      (silently not played) rather than stealing a voice from something
//      that matters more -- e.g. a mundane door close must not truncate an
//      enemy's death scream, but the reverse is fine.
typedef enum
{
    SDPRI_LOW = 0,      // minor feedback: wall bumps, menu/UI blips, ambient loops
    SDPRI_NORMAL,       // most world/actor sound: doors, pickups, barks, sightings
    SDPRI_HIGH,         // weapon fire (player and enemy), taking damage, level exit
    SDPRI_CRITICAL,     // deaths (player, enemy, boss) -- the moments that matter most
} sd_priority_t;

//      Listed positively for the classes worth pulling out of SDPRI_NORMAL;
//      everything else (barks, sightings, pickups, doors, pushwalls, HUD
//      tallies) defaults to NORMAL. Sounds with no digitized version never
//      reach this.
static sd_priority_t PriorityForSound (int sound)
{
    switch (sound)
    {
        case PLAYERDEATHSND:
        case DOGDEATHSND:
        case DEATHSCREAM1SND:
        case DEATHSCREAM2SND:
        case DEATHSCREAM3SND:
        case DEATHSCREAM4SND:
        case DEATHSCREAM5SND:
        case DEATHSCREAM6SND:
        case DEATHSCREAM7SND:
        case DEATHSCREAM8SND:
        case DEATHSCREAM9SND:
        case DONNERSND:            // episode 4 boss die
        case MEINSND:               // episode 6 boss die
        case ROSESND:                // episode 5 boss die
        case GAMEOVERSND:
            return SDPRI_CRITICAL;

        case ATKKNIFESND:
        case ATKPISTOLSND:
        case ATKMACHINEGUNSND:
        case ATKGATLINGSND:
        case FLAMETHROWERSND:
        case MISSILEFIRESND:
        case MISSILEHITSND:
        case BOSSFIRESND:
        case SSFIRESND:
        case NAZIFIRESND:
        case TAKEDAMAGESND:
        case LEVELDONESND:
            return SDPRI_HIGH;

        case NOWAYSND:
        case NOITEMSND:
        case DONOTHINGSND:
        case ESCPRESSEDSND:
        case SELECTWPNSND:
        case SELECTITEMSND:
        case HEARTBEATSND:
        case GOOBSSND:
            return SDPRI_LOW;

        default:
            return SDPRI_NORMAL;
    }
}

static int SD_PlayOnVoice (int voice, word which, int leftpos, int rightpos, sd_priority_t pri);
static int SD_ChooseVoice (int preferred, sd_priority_t pri);

/*
=============================================================================

                        CONTROL FUNCTIONS

=============================================================================
*/

void Delay (int32_t wolfticks)
{
    (void)wolfticks;
    /* No real-time wait on this vsync-locked port; see wl_def.h GetTicks(). */
}

void SD_Startup (void)
{
    int i;

    if (SD_Started)
        return;

    SoundPositioned = false;

    /* Load the ADPCM bank off the CD. A failed read leaves WSND_Ready() false
     * and every call below becomes a no-op, so the game runs silent rather than
     * not at all. Volumes start at full either way -- there is no device to
     * detect and nothing for the player to configure before sound works. */
    WSND_Init ();

    SfxVolume = SD_MAX_VOLUME;
    MusicVolume = SD_MAX_VOLUME;
    WSND_SetMusicVolume (MusicVolume, SD_MAX_VOLUME);

    NumDigi = (word)WSND_Count ();
    DigiList = NULL;

    for (i = 0; i < LASTSOUND; i++)
    {
        DigiMap[i] = -1;
        DigiChannel[i] = -1;
    }
    for (i = 0; i < MIX_CHANNELS; i++)
        channelSoundPos[i].valid = 0;
    for (i = 0; i < WSND_VOICES; i++)
    {
        VoiceSound[i] = -1;
        VoicePriority[i] = -1;
        VoiceSeq[i] = 0;
    }
    VoiceSeqNext = 1;
    LeftPosition = RightPosition = 0;

    SD_Started = true;
}

void SD_Shutdown (void)
{
    if (!SD_Started)
        return;
    WSND_StopAll ();
    SD_Started = false;
}

/*
=============================================================================

                        DIGITIZED SOUND

=============================================================================
*/

//
//      Attenuation (0 = loudest; the engine's lefttable/righttable reach 8) ->
//      KING's 6-bit per-side ADPCM volume register.
//
//      The gain curve is Wolf4SDL's: it hands SDL_mixer a panning value of
//      ((15 - pos) << 4) + 15, i.e. a LINEAR 0..255 amplitude scale, and that is
//      what the original's stereo image was tuned against. Note it never reaches
//      silence -- the tables' worst case of 8 is 127/255, about half volume, not
//      off -- because a sound behind you should be quiet, not absent.
//
//      But KING's register is LOGARITHMIC, 1.5 dB per step (soundbox.c builds
//      its table as 2^(-(63-v)/4), and values <= 0x1B are hard silence). Simply
//      rescaling 0..255 to 0..63 -- which is what this did at first -- reads a
//      linear number as a decibel index: Wolf's "half volume" landed on register
//      31, which is 8 octaves down, and a measured capture came out 940:1
//      between the two sides instead of 2:1. The far side was effectively muted.
//
//      So invert the hardware law instead: v = 63 + 4*log2(gain), rounded, which
//      is a fixed 16-entry table since pos only spans 0..15. The result is a
//      narrow register range because the underlying curve really is gentle --
//      6 dB across the whole table, all of it in the register's top few steps.
//
//      SfxVolume rides on top of the same register, and because the register is
//      logarithmic a volume control is just a subtraction: two steps per notch
//      is 3 dB, so the slider spans 45 dB across its 15 notches. Volume 0 never
//      gets here (SD_PlaySound refuses to start anything) but is floored to a
//      silent register value anyway, so a live voice muted by SD_SetSfxVolume
//      really does go quiet.
//
#define SFX_STEPS_PER_NOTCH 2

static int PositionToVolume (int pos)
{
    static const unsigned char voltab[16] = {
        63, 63, 62, 62, 61, 61, 60, 60, 59, 58, 57, 56, 55, 53, 51, 47
    };
    int v;

    if (SfxVolume <= 0)
        return 0;

    if (pos < 0)  pos = 0;
    if (pos > 15) pos = 15;

    v = voltab[pos] - (SD_MAX_VOLUME - SfxVolume) * SFX_STEPS_PER_NOTCH;
    return (v < 0) ? 0 : v;
}

//
//      Reap voices whose sound has finished, so SD_SoundPlaying and the
//      channelSoundPos tracking don't report stale sounds. Cheap -- two integer
//      compares when nothing has ended.
//
static void SD_ReapVoices (void)
{
    int v;

    for (v = 0; v < WSND_VOICES; v++)
    {
        if (!WSND_Busy (v) && VoicePriority[v] != -1)
        {
            VoiceSound[v] = -1;
            VoicePriority[v] = -1;
            channelSoundPos[v].valid = 0;
        }
    }
}

//
//      Which voice a sound belongs on -- see the VOICE_* comment above for the
//      rule. Keyed on soundnames rather than on the digi index because that is
//      what the classification actually means; the digi numbering is a VSWAP
//      layout detail that differs between Wolf3D and Spear, and every case
//      below would silently point at a different sample under the other one.
//
//      Listed positively (objects) with enemies as the default, because the
//      object set is small, closed and unlikely to grow, whereas every sound
//      added to this game from here is overwhelmingly likely to be a new enemy
//      noise. Sounds with no digitized version never reach this.
//
static int VoiceForSound (int sound)
{
    switch (sound)
    {
        //
        // The player's own weapons.
        //
        case ATKKNIFESND:
        case ATKPISTOLSND:
        case ATKMACHINEGUNSND:
        case ATKGATLINGSND:
        //
        // The map's own machinery, and the player acting on it.
        //
        case OPENDOORSND:
        case CLOSEDOORSND:
        case PUSHWALLSND:
        case LEVELDONESND:
        case NOWAYSND:
        //
        // Feedback about the player rather than about an enemy: being hit,
        // dying, the food/health slurp, and every pickup/treasure sound
        // (keys, ammo, weapons, health, treasure, extra life). These belong
        // with the player's own sounds -- taking damage while a guard is
        // shouting must not silence either, and grabbing a key mid-firefight
        // shouldn't have to fight an enemy bark for the same voice.
        //
        case TAKEDAMAGESND:
        case PLAYERDEATHSND:
        case SLURPIESND:
        case GETKEYSND:
        case GETAMMOSND:
        case GETMACHINESND:
        case GETGATLINGSND:
        case HEALTH1SND:
        case HEALTH2SND:
        case BONUS1SND:
        case BONUS2SND:
        case BONUS3SND:
        case BONUS4SND:
        case BONUS1UPSND:
            return VOICE_OBJECT;

        default:
            return VOICE_ACTOR;
    }
}

int SD_GetChannelForDigi (int which)
{
    /* The fallback for a bare digi index, which carries no soundname to
     * classify. DigiChannel[] is the original's per-sound reservation (0 =
     * player weapons, 1 = boss weapons, -1 = no preference), and its class 0 is
     * exactly the player-weapon subset of VOICE_OBJECT -- so it gives the right
     * answer for the one case it can distinguish, and everything else falls to
     * the actor voice. SD_PlaySound does not go through here; it knows the
     * soundname and uses VoiceForSound. */
    if ((unsigned)which < (unsigned)LASTSOUND && DigiChannel[which] == 0)
        return VOICE_OBJECT;
    return VOICE_ACTOR;
}

//      Pick a voice for a new sound of priority `pri` whose preferred voice is
//      `preferred` (VOICE_OBJECT/VOICE_ACTOR). Order of preference:
//
//        1. `preferred`, if idle.
//        2. the OTHER voice, if idle -- "channel swapping": a sound whose
//           usual home is busy still gets to play, rather than needlessly
//           cutting something, as long as anything at all is free.
//        3. evict whichever of the two busy voices holds the LOWER priority
//           occupant (ties keep the original's behaviour: the older sound,
//           by VoiceSeq, loses), but only if `pri` is high enough to beat it.
//        4. otherwise: -1. The new sound is dropped rather than stealing a
//           voice from something more important than itself.
//
//      SD_ReapVoices is called first so a voice whose sound already finished
//      this frame reads as idle rather than as a stale occupant to evict.
static int SD_ChooseVoice (int preferred, sd_priority_t pri)
{
    int other = preferred ^ 1;
    int victim, victim_pri, other_pri;

    SD_ReapVoices ();

    if (VoicePriority[preferred] == -1)
        return preferred;
    if (VoicePriority[other] == -1)
        return other;

    /* Both busy: evict the lower-priority one; on a tie, the older one
     * (smaller VoiceSeq) -- same "newest cuts oldest" rule the original used
     * unconditionally, now scoped to same-priority collisions only. */
    victim = preferred;
    victim_pri = VoicePriority[preferred];
    other_pri = VoicePriority[other];
    if (other_pri < victim_pri ||
        (other_pri == victim_pri && VoiceSeq[other] < VoiceSeq[preferred]))
    {
        victim = other;
        victim_pri = other_pri;
    }

    if ((int)pri < victim_pri)
        return -1;   /* nothing playing is unimportant enough to cut for this */

    return victim;
}

void SD_PositionSound (int leftvol, int rightvol)
{
    LeftPosition = leftvol;
    RightPosition = rightvol;
    nextsoundpos = true;
}

boolean SD_PlaySound (int sound)
{
    int lp, rp, which, voice, channel;
    sd_priority_t pri;
    boolean ispos;

    lp = LeftPosition;
    rp = RightPosition;
    LeftPosition = 0;
    RightPosition = 0;

    ispos = nextsoundpos;
    nextsoundpos = false;

    if (sound == -1 || SfxVolume <= 0)
        return 0;

    /* Digi-only: a sound with no digitized version is simply not played (see
     * the file header). Returning 0 rather than true matters here --
     * PlaySoundLocGlobal reads the result as "channel + 1" and would otherwise
     * start tracking channel -1. */
    which = DigiMap[sound];
    if (which == -1)
        return 0;

    pri = PriorityForSound (sound);
    voice = SD_ChooseVoice (VoiceForSound (sound), pri);
    if (voice < 0)
        return 0;   /* both voices busy with something at least this important */

    channel = SD_PlayOnVoice (voice, (word)which, lp, rp, pri);
    if (channel < 0)
        return 0;

    SoundPositioned = ispos;
    VoiceSound[channel] = sound;

    return channel + 1;
}

void SD_SetPosition (int channel, int leftvol, int rightvol)
{
    if ((unsigned)channel >= (unsigned)WSND_VOICES)
        return;

    /* UpdateSoundLoc calls this once per frame for every channel it still
     * believes is live, which makes it the natural place to notice one has
     * finished -- otherwise a moving actor's entry would be re-panned forever
     * after its sound ended, and a later sound on the same voice would inherit
     * the dead one's position tracking. */
    if (!WSND_Busy (channel))
    {
        VoiceSound[channel] = -1;
        VoicePriority[channel] = -1;
        channelSoundPos[channel].valid = 0;
        return;
    }

    WSND_SetVolume (channel, PositionToVolume (leftvol),
                             PositionToVolume (rightvol));
}

void SD_StopSound (void)
{
    int v;

    WSND_StopAll ();
    for (v = 0; v < WSND_VOICES; v++)
    {
        VoiceSound[v] = -1;
        VoicePriority[v] = -1;
        channelSoundPos[v].valid = 0;
    }
    SoundPositioned = false;
}

void SD_WaitSoundDone (void)
{
    /* Bounded. The voice-end model in wolf_sound.c is a clock estimate, not a
     * hardware read, so a wrong answer here must not be able to hang the game.
     * Two seconds outlasts every sound in the bank; the bound only ever fires
     * if the estimate is wrong, never in normal play. */
    uint32_t deadline = GetTimeCount () + 2 * TickBase;

    while (SD_SoundPlaying ())
    {
        if ((int32_t)(GetTimeCount () - deadline) >= 0)
            break;
    }
}

void SD_SetSfxVolume (int volume)
{
    int v;

    if (volume < 0) volume = 0;
    if (volume > SD_MAX_VOLUME) volume = SD_MAX_VOLUME;
    if (volume == SfxVolume)
        return;

    SfxVolume = volume;

    /* Apply to whatever is already decoding, so dragging the slider is audible
     * against the menu's own sounds rather than only from the next one. Each
     * live voice is re-panned at its stored position; PositionToVolume folds
     * the new volume in. */
    for (v = 0; v < WSND_VOICES; v++)
    {
        if (VoiceSound[v] == -1 || !WSND_Busy (v))
            continue;
        if (channelSoundPos[v].valid)
            continue;   /* UpdateSoundLoc re-pans this one every frame anyway */
        WSND_SetVolume (v, PositionToVolume (0), PositionToVolume (0));
    }
}

void SD_SetMusicVolume (int volume)
{
    if (volume < 0) volume = 0;
    if (volume > SD_MAX_VOLUME) volume = SD_MAX_VOLUME;
    MusicVolume = volume;
    WSND_SetMusicVolume (volume, SD_MAX_VOLUME);
}

void SD_PrepareSound (int which)
{
    (void)which;
    /* Nothing to do: the whole bank is resident in KRAM from SD_Startup. */
}

//
//      Start `which` on a caller-chosen voice (already resolved by
//      SD_ChooseVoice, so this never itself decides whether to cut anything --
//      it just books the eviction/placement that was already decided).
//      SD_PlaySound knows the soundname and so can classify properly
//      (VoiceForSound/PriorityForSound); SD_PlayDigitized has only the digi
//      index and falls back to SD_GetChannelForDigi/SDPRI_NORMAL.
//
static int SD_PlayOnVoice (int voice, word which, int leftpos, int rightpos, sd_priority_t pri)
{
    if (SfxVolume <= 0 || which >= NumDigi)
        return -1;

    if (!WSND_Play (voice, (int)which,
                    PositionToVolume (leftpos), PositionToVolume (rightpos)))
        return -1;

    /* SD_PlaySound overwrites VoiceSound with the real soundnames id. A
     * direct SD_PlayDigitized caller leaves the voice anonymous rather than
     * letting SD_SoundPlaying keep reporting whatever the voice played last --
     * but the priority is booked either way, so SD_ChooseVoice's eviction
     * logic still sees an accurate occupant on the next contested call. */
    VoiceSound[voice] = -1;
    VoicePriority[voice] = (int)pri;
    VoiceSeq[voice] = VoiceSeqNext++;
    return voice;
}

int SD_PlayDigitized (word which, int leftpos, int rightpos)
{
    int voice = SD_ChooseVoice (SD_GetChannelForDigi ((int)which), SDPRI_NORMAL);
    if (voice < 0)
        return -1;
    return SD_PlayOnVoice (voice, which, leftpos, rightpos, SDPRI_NORMAL);
}

void SD_StopDigitized (void)
{
    SD_StopSound ();
}

/*
=============================================================================

                        MUSIC

=============================================================================
*/

//      Generated by pcfx-cdlink (`cddaheader` in cdlink.txt) on the first
//      link pass, from ../Music/Song*.wav; the second pass compiles against
//      the real values. Track 0 (CDDA_TRACK_NONE) means "no such track",
//      which the manager treats as silence -- that is what the pass-1 build
//      plays. Only the nine stems this port actually places somewhere below
//      need a fallback; any other CDDA_TRACK_SONG* define is unused here.
#ifdef HAVE_CDDA_TRACKS
#include "cdda_tracks.h"
#endif
#ifndef CDDA_TRACK_SONG128
#define CDDA_TRACK_SONG128 0
#endif
#ifndef CDDA_TRACK_SONG129
#define CDDA_TRACK_SONG129 0
#endif
#ifndef CDDA_TRACK_SONG130
#define CDDA_TRACK_SONG130 0
#endif
#ifndef CDDA_TRACK_SONG131
#define CDDA_TRACK_SONG131 0
#endif
#ifndef CDDA_TRACK_SONG133
#define CDDA_TRACK_SONG133 0
#endif
#ifndef CDDA_TRACK_SONG134
#define CDDA_TRACK_SONG134 0
#endif
#ifndef CDDA_TRACK_SONG135
#define CDDA_TRACK_SONG135 0
#endif
#ifndef CDDA_TRACK_SONG136
#define CDDA_TRACK_SONG136 0
#endif
#ifndef CDDA_TRACK_SONG138
#define CDDA_TRACK_SONG138 0
#endif

//      Per-level CD-DA track, indexed exactly like songs[] in wl_play.c
//      (gamestate.mapon + gamestate.episode*10: floors 1-8 = index 0-7, boss
//      = index 8, secret = index 9) -- the 3DO release uses this identical
//      scheme (SongList[mapon+2] in the Mac/3DO codebase both ports share;
//      see ../AUDIO_MAPPING.md), so the DOS songs[] table's own shape is
//      reused here rather than re-deriving it.
//
//      Every regular-floor and confirmed boss-floor entry is taken straight
//      from AUDIO_MAPPING.md's identified table. Two boss slots (episodes 1
//      and 2) and every secret-floor slot are unconfirmed on that disc rip;
//      per the doc, Song129/Song133 are the only two tracks not otherwise
//      placed, so they're used here as the episode 1/2 boss guesses, and
//      every unconfirmed secret floor falls back to its episode's regular
//      floor track rather than sit silent.
static const int wolf_music_level_track[60] =
{
    /* Episode 1 (0-9): floors */
    CDDA_TRACK_SONG131, CDDA_TRACK_SONG131, CDDA_TRACK_SONG131, CDDA_TRACK_SONG131,
    CDDA_TRACK_SONG131, CDDA_TRACK_SONG131, CDDA_TRACK_SONG131, CDDA_TRACK_SONG131,
    CDDA_TRACK_SONG129,     /* boss  -- unconfirmed, best guess */
    CDDA_TRACK_SONG131,     /* secret -- unconfirmed, falls back to floor track */

    /* Episode 2 (10-19): floors */
    CDDA_TRACK_SONG128, CDDA_TRACK_SONG128, CDDA_TRACK_SONG128, CDDA_TRACK_SONG128,
    CDDA_TRACK_SONG128, CDDA_TRACK_SONG128, CDDA_TRACK_SONG128, CDDA_TRACK_SONG128,
    CDDA_TRACK_SONG133,     /* boss  -- unconfirmed, best guess */
    CDDA_TRACK_SONG128,     /* secret -- unconfirmed, falls back to floor track */

    /* Episode 3 (20-29): floors */
    CDDA_TRACK_SONG138, CDDA_TRACK_SONG138, CDDA_TRACK_SONG138, CDDA_TRACK_SONG138,
    CDDA_TRACK_SONG138, CDDA_TRACK_SONG138, CDDA_TRACK_SONG138, CDDA_TRACK_SONG138,
    CDDA_TRACK_SONG130,     /* boss  -- confirmed */
    CDDA_TRACK_SONG138,     /* secret -- unconfirmed, falls back to floor track */

    /* Episode 4 (30-39): floors */
    CDDA_TRACK_SONG135, CDDA_TRACK_SONG135, CDDA_TRACK_SONG135, CDDA_TRACK_SONG135,
    CDDA_TRACK_SONG135, CDDA_TRACK_SONG135, CDDA_TRACK_SONG135, CDDA_TRACK_SONG135,
    CDDA_TRACK_SONG131,     /* boss  -- confirmed */
    CDDA_TRACK_SONG135,     /* secret -- unconfirmed, falls back to floor track */

    /* Episode 5 (40-49): floors */
    CDDA_TRACK_SONG135, CDDA_TRACK_SONG135, CDDA_TRACK_SONG135, CDDA_TRACK_SONG135,
    CDDA_TRACK_SONG135, CDDA_TRACK_SONG135, CDDA_TRACK_SONG135, CDDA_TRACK_SONG135,
    CDDA_TRACK_SONG135,     /* boss  -- confirmed (holds steady) */
    CDDA_TRACK_SONG135,     /* secret -- unconfirmed, falls back to floor track */

    /* Episode 6 (50-59): floors */
    CDDA_TRACK_SONG128, CDDA_TRACK_SONG128, CDDA_TRACK_SONG128, CDDA_TRACK_SONG128,
    CDDA_TRACK_SONG128, CDDA_TRACK_SONG128, CDDA_TRACK_SONG128, CDDA_TRACK_SONG128,
    CDDA_TRACK_SONG136,     /* boss  -- confirmed */
    CDDA_TRACK_SONG128,     /* secret -- unconfirmed, falls back to floor track */
};

//      Track for every non-level musicnames chunk this build's StartCPMusic
//      call sites actually reach (see audiowl6.h's musicnames enum). Chunks
//      never reached under !SPEAR (XTHEEND_MUS, XAWARD_MUS, XJAZNAZI_MUS,
//      COPYPRO_MUS) are omitted; anything not listed -- including every
//      level musicnames value reached only from the "Robert's Jukebox" debug
//      menu in wl_main.c -- falls back to the title track rather than sit
//      silent.
static int MUS_TrackFor (int musicnum)
{
    switch (musicnum)
    {
        case WONDERIN_MUS: return CDDA_TRACK_SONG134;   /* MENUSONG: title/menu */
        case NAZI_NOR_MUS: return CDDA_TRACK_SONG134;   /* INTROSONG: type-in screen */
        case URAHERO_MUS:  return CDDA_TRACK_SONG138;   /* end-game epilogue */
        case ENDLEVEL_MUS: return CDDA_TRACK_SONG138;   /* level-complete stats */
        case ROSTER_MUS:   return CDDA_TRACK_SONG138;   /* high score list */
        case CORNER_MUS:   return CDDA_TRACK_SONG131;   /* ep1 secret level, reused */
        default:           return CDDA_TRACK_SONG134;
    }
}

static int s_music_track;      /* track SD_StartMusic/SD_StartLevelMusic last requested */
static boolean s_music_active; /* is it (meant to be) audibly playing right now */

static void MUS_Play (int track)
{
    s_music_track = track;
    s_music_active = (MusicVolume > 0) && (track != 0);
    if (s_music_active)
        WSND_MusicPlay (track, 1);
    else
        WSND_MusicStop ();
}

void SD_StartMusic (int chunk)
{
    MUS_Play (MUS_TrackFor (chunk - STARTMUSIC));
}

//      Which CD-DA track SD_StartMusic(chunk)/SD_ContinueMusic(chunk,...)
//      would select, without actually touching playback. Lets a caller
//      (StartCPMusic in wl_menu.c) check "is this already what's playing?"
//      before going through SD_MusicOff()'s real, audible stop command --
//      several musicnames chunks share a track (e.g. MENUSONG/INTROSONG
//      both resolve to the title CD-DA track), and restarting a track
//      that's already playing is exactly the needless interruption that
//      check exists to skip.
int SD_MusicChunkTrack (int chunk)
{
    return MUS_TrackFor (chunk - STARTMUSIC);
}

//      The CD-DA track SD_StartMusic/SD_StartLevelMusic last requested (0 if
//      none, or if music has since been explicitly stopped). Paired with
//      SD_MusicChunkTrack for the same "already playing this?" check.
int SD_MusicCurrentTrack (void)
{
    return s_music_track;
}

void SD_ContinueMusic (int chunk, int startoffs)
{
    /* CD-DA has no mid-track resume; startoffs (an AudioT byte offset in the
     * original) has no equivalent here, so this just (re)starts the same
     * track SD_StartMusic would have. */
    (void)startoffs;
    MUS_Play (MUS_TrackFor (chunk - STARTMUSIC));
}

//      Bypasses the musicnames indirection entirely: StartMusic/ContinueMusic
//      in wl_play.c call this directly with gamestate.episode/mapon rather
//      than going through songs[] + STARTMUSIC, because songs[] collapses
//      distinct (episode, mapon) pairs onto the same DOS musicnames value
//      (e.g. GETTHEM_MUS covers both episode 1 and episode 4's floor music)
//      while the 3DO assigns them different tracks -- see
//      wolf_music_level_track[]'s comment above.
void SD_StartLevelMusic (int episode, int mapon)
{
    unsigned idx = (unsigned)mapon + (unsigned)episode * 10u;
    MUS_Play (idx < 60u ? wolf_music_level_track[idx] : CDDA_TRACK_SONG134);
}

void SD_MusicOn (void)
{
    if (MusicVolume <= 0 || s_music_track == 0)
        return;
    s_music_active = true;
    WSND_MusicPlay (s_music_track, 1);
}

void SD_FadeOutMusic (void)
{
    s_music_active = false;
    WSND_MusicStop ();
}

int SD_MusicOff (void)
{
    s_music_active = false;
    WSND_MusicStop ();
    return 0;
}

boolean SD_MusicPlaying (void)
{
    return s_music_active;
}

word SD_SoundPlaying (void)
{
    int v, best = -1;

    SD_ReapVoices ();

    /* Answer with the most recently started sound still decoding. Callers use
     * this two ways -- as a boolean ("is anything playing?", e.g. the wall-bump
     * sound in wl_agent.c) and as an identity test against one specific sound
     * (DrawFace's GETGATLINGSND check) -- and "most recent" serves both,
     * matching the original's single SoundNumber. */
    for (v = 0; v < WSND_VOICES; v++)
    {
        if (VoiceSound[v] == -1)
            continue;
        if (best == -1 || VoiceSeq[v] > VoiceSeq[best])
            best = v;
    }

    return (best == -1) ? 0 : (word)VoiceSound[best];
}
