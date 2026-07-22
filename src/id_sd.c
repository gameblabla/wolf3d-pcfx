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
//      What is still stubbed, and why:
//
//        AdLib / PC speaker (SoundMode).  Both need a synth: an OPL2 emulation
//        for the AdLib sounds, square-wave generation for the PC speaker.
//        Neither has PC-FX hardware behind it, and the AUDIOT.WL6 chunks they
//        read are not even loaded by this port (CAL_SetupAudioFile is a no-op --
//        see src/id_ca.c), so SoundMode stays sdm_Off and SD_PlaySound only ever
//        consults DigiMap. In practice this loses little: the sounds with no
//        digitized version are almost all menu and tally-screen blips.
//
//        Music (MusicMode).  Wolf3D's score is AdLib IMF, so it wants the same
//        missing synth. doom-pcfx solves the equivalent problem with Red Book
//        CD-DA tracks; that is a separate asset decision for this port, not
//        something this file can fake.
//

#include "wl_def.h"
#include "wolf_sound.h"

#define ORIGSAMPLERATE 7042

globalsoundpos channelSoundPos[MIX_CHANNELS];

//      Global variables
        boolean         AdLibPresent,
                        SoundBlasterPresent,SBProPresent,
                        SoundPositioned;
        byte            SoundMode;
        byte            MusicMode;
        byte            DigiMode;
        int             DigiMap[LASTSOUND];
        int             DigiChannel[STARTMUSIC - STARTDIGISOUNDS];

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

//      Voice assignment. KING has exactly two ADPCM voices and Wolf's
//      DigiChannel[] wants three classes (0 = player weapons, 1 = boss weapons,
//      -1 = anything else), so the split has to lose one distinction. Keeping
//      the PLAYER's weapon on a voice of its own is the one that matters: with a
//      single shared voice, shooting a guard makes its death scream cut off the
//      gunshot that caused it. Boss fire joins the world voice, where it is just
//      another loud thing happening in front of you.
#define VOICE_PLAYER  0
#define VOICE_WORLD   1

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

    AdLibPresent = false;
    SBProPresent = false;
    SoundPositioned = false;

    /* Load the ADPCM bank off the CD. This is the only sound device the port
     * has, so it stands in for the SoundBlaster in every "is there digitized
     * sound?" test the engine makes -- including ReadConfig's device pick,
     * which is what actually turns DigiMode on (see wl_main.c). A failed CD
     * read leaves it false and the game runs silent rather than not at all. */
    SoundBlasterPresent = WSND_Init () ? true : false;

    SoundMode = sdm_Off;
    MusicMode = smm_Off;
    DigiMode = sds_Off;

    NumDigi = (word)WSND_Count ();
    DigiList = NULL;

    for (i = 0; i < LASTSOUND; i++)
        DigiMap[i] = -1;
    for (i = 0; i < STARTMUSIC - STARTDIGISOUNDS; i++)
        DigiChannel[i] = -1;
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
static int PositionToVolume (int pos)
{
    static const unsigned char voltab[16] = {
        63, 63, 62, 62, 61, 61, 60, 60, 59, 58, 57, 56, 55, 53, 51, 47
    };

    if (pos < 0)  pos = 0;
    if (pos > 15) pos = 15;
    return voltab[pos];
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

int SD_GetChannelForDigi (int which)
{
    /* DigiChannel[] is the original's per-sound reservation: 0 = player
     * weapons, 1 = boss weapons, -1 = no preference. Only class 0 gets a voice
     * of its own here; see the VOICE_* comment above. */
    if ((unsigned)which < (unsigned)(STARTMUSIC - STARTDIGISOUNDS)
        && DigiChannel[which] == 0)
        return VOICE_PLAYER;
    return VOICE_WORLD;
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

    if (sound == -1 || DigiMode == sds_Off)
        return 0;

    /* Digi-only: no SoundTable/AdLib fallback exists on this port (see the file
     * header), so a sound with no digitized version is simply not played.
     * Returning 0 rather than true matters here -- PlaySoundLocGlobal reads the
     * result as "channel + 1" and would otherwise start tracking channel -1. */
    which = DigiMap[sound];
    if (which == -1)
        return 0;

    channel = SD_PlayDigitized ((word)which, lp, rp);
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

void SD_SetDigiDevice (byte mode)
{
    /* There is exactly one digitized device here, so any request for digitized
     * sound resolves to it -- including sds_PC, the DOS "Disney Sound Source"
     * path, which the options menu can still select. Going silent for that
     * choice would look like a bug rather than a faithful absence. */
    if (mode != sds_Off)
        mode = SoundBlasterPresent ? sds_SoundBlaster : sds_Off;

    if (mode == DigiMode)
        return;

    if (mode == sds_Off)
        SD_StopDigitized ();

    DigiMode = mode;
}

void SD_PrepareSound (int which)
{
    (void)which;
    /* Nothing to do: the whole bank is resident in KRAM from SD_Startup. */
}

int SD_PlayDigitized (word which, int leftpos, int rightpos)
{
    int channel;

    if (DigiMode == sds_Off || which >= NumDigi)
        return -1;

    channel = SD_GetChannelForDigi ((int)which);

    if (!WSND_Play (channel, (int)which,
                    PositionToVolume (leftpos), PositionToVolume (rightpos)))
        return -1;

    /* SD_PlaySound overwrites this with the real soundnames id. A direct caller
     * (there are none today) leaves the voice anonymous rather than letting
     * SD_SoundPlaying keep reporting whatever the voice played last. */
    VoiceSound[channel] = -1;
    VoiceSeq[channel] = VoiceSeqNext++;
    return channel;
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

/*
=============================================================================

                        MODE SETTING

=============================================================================
*/

boolean SD_SetSoundMode (byte mode)
{
    /* No AdLib/PC-speaker synth on this port -- see the file header. Accepting
     * the call and staying sdm_Off keeps the options menu working (it just has
     * no audible effect) instead of failing in a way callers don't expect. */
    (void)mode;
    SoundMode = sdm_Off;
    return true;
}

boolean SD_SetMusicMode (byte mode)
{
    (void)mode;
    MusicMode = smm_Off;
    return true;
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
