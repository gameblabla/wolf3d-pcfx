//
//      ID Engine
//      ID_SD.c - Sound Manager for Wolfenstein 3D
//      PC-FX port
//
//      Digitized sound is real: VSWAP.WL6's 46 digi sounds are baked offline
//      into a single KING ADPCM bank (tools/gen_wolf_sfx.py), loaded off the CD
//      into KRAM page 1 at startup, and played by the two hardware ADPCM voices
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
//      lumps they read are not shipped on the disc at all. In practice the loss
//      is small: the DigiMap-less sounds are almost all menu and tally blips.
//
//      Music is likewise silent. Wolf3D's score is AdLib IMF, so it wants the
//      same missing synth; doom-pcfx solves the equivalent problem with Red Book
//      CD-DA tracks, which is an asset decision for this port rather than
//      something this file can fake. MusicVolume is still real and still drives
//      the hardware's CD-DA level (WSND_SetMusicVolume) so the control is wired
//      end to end the day a soundtrack is added.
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

//      Which soundnames value each hardware voice is playing, and the order the
//      voices were started in. -1 = idle. The order matters for SD_SoundPlaying,
//      which has to answer with the MOST RECENT sound, since some callers
//      compare its result against one specific sound id.
static  int             VoiceSound[WSND_VOICES];
static  unsigned        VoiceSeq[WSND_VOICES];
static  unsigned        VoiceSeqNext;

//      Voice assignment. KING has exactly two ADPCM voices, so the split has to
//      be chosen rather than inherited: the original's DigiChannel[] classes
//      (0 = player weapons, 1 = boss weapons, -1 = anything else) assume a mixer
//      with room for all three plus overlap.
//
//      The split here is by SOURCE: the world's machinery on one voice, the
//      things that are alive on the other.
//
//        VOICE_OBJECT  guns, doors, pushwalls, pickups, the level-exit switch --
//                      everything the player operates or that the map does.
//        VOICE_ACTOR   every enemy: shouts, sighting lines, attacks, deaths,
//                      the dog, boss weapons and footsteps.
//
//      A new sound still cuts the previous one WITHIN its group, which is the
//      original's behaviour, but the two groups never cut each other. That is
//      the pairing that happens constantly and sounds wrong when it collides:
//      shooting a guard used to have its death scream truncate the gunshot that
//      caused it, and opening a door on top of a shout used to swallow one of
//      the two. Note this deliberately puts BOSS fire on the actor voice rather
//      than with the player's guns -- a boss firing is the boss, and keeping it
//      away from the player's own weapon is what stops the two gunshots that
//      matter most in a boss fight from cancelling each other.
#define VOICE_OBJECT  0
#define VOICE_ACTOR   1

static int SD_PlayOnVoice (int voice, word which, int leftpos, int rightpos);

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
        if (VoiceSound[v] != -1 && !WSND_Busy (v))
        {
            VoiceSound[v] = -1;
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
        //
        // Feedback about the player rather than about an enemy: being hit, and
        // the food/health slurp. These belong with the player's own sounds --
        // taking damage while a guard is shouting must not silence either.
        //
        case TAKEDAMAGESND:
        case SLURPIESND:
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

void SD_PositionSound (int leftvol, int rightvol)
{
    LeftPosition = leftvol;
    RightPosition = rightvol;
    nextsoundpos = true;
}

boolean SD_PlaySound (int sound)
{
    int lp, rp, which, channel;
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

    channel = SD_PlayOnVoice (VoiceForSound (sound), (word)which, lp, rp);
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
//      Start `which` on a caller-chosen voice. SD_PlaySound knows the soundname
//      and so can classify properly (VoiceForSound); SD_PlayDigitized has only
//      the digi index and falls back to SD_GetChannelForDigi.
//
static int SD_PlayOnVoice (int voice, word which, int leftpos, int rightpos)
{
    if (SfxVolume <= 0 || which >= NumDigi)
        return -1;

    if (!WSND_Play (voice, (int)which,
                    PositionToVolume (leftpos), PositionToVolume (rightpos)))
        return -1;

    /* SD_PlaySound overwrites this with the real soundnames id. A direct
     * SD_PlayDigitized caller leaves the voice anonymous rather than letting
     * SD_SoundPlaying keep reporting whatever the voice played last. */
    VoiceSound[voice] = -1;
    VoiceSeq[voice] = VoiceSeqNext++;
    return voice;
}

int SD_PlayDigitized (word which, int leftpos, int rightpos)
{
    return SD_PlayOnVoice (SD_GetChannelForDigi ((int)which),
                           which, leftpos, rightpos);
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

void SD_StartMusic (int chunk)
{
    (void)chunk;
}

void SD_ContinueMusic (int chunk, int startoffs)
{
    (void)chunk; (void)startoffs;
}

void SD_MusicOn (void)
{
}

void SD_FadeOutMusic (void)
{
}

int SD_MusicOff (void)
{
    return 0;
}

boolean SD_MusicPlaying (void)
{
    return false;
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
