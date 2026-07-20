//
//      ID Engine
//      ID_SD.c - Sound Manager for Wolfenstein 3D
//      PC-FX port
//
//      This is a full stub: every function keeps its original Wolf4SDL
//      signature (see id_sd.h) so callers elsewhere don't need to change,
//      but the bodies are gutted to no-ops / "nothing playing" returns.
//      Wolf4SDL's sound backend (SDL_mixer, AdLib FM synth emulation, PC
//      speaker square waves, WAV/IMF mixing) has no PC-FX equivalent and
//      isn't in scope for this compile-only phase -- see the port task
//      brief. A later pass can wire these into the PC-FX ADPCM/CD-DA
//      hardware (doom-pcfx's platform/i_sound_pcfx.c is the reference for
//      how that looks on this hardware).
//

#include "wl_def.h"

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
    SoundBlasterPresent = false;
    SBProPresent = false;
    SoundPositioned = false;

    SoundMode = sdm_Off;
    MusicMode = smm_Off;
    DigiMode = sds_Off;

    NumDigi = 0;
    DigiList = NULL;

    for (i = 0; i < LASTSOUND; i++)
        DigiMap[i] = -1;
    for (i = 0; i < STARTMUSIC - STARTDIGISOUNDS; i++)
        DigiChannel[i] = -1;
    for (i = 0; i < MIX_CHANNELS; i++)
        channelSoundPos[i].valid = 0;

    SD_Started = true;
}

void SD_Shutdown (void)
{
    SD_Started = false;
}

/*
=============================================================================

                        DIGITIZED SOUND

=============================================================================
*/

int SD_GetChannelForDigi (int which)
{
    (void)which;
    return -1;
}

void SD_PositionSound (int leftvol, int rightvol)
{
    (void)leftvol; (void)rightvol;
}

boolean SD_PlaySound (int sound)
{
    (void)sound;
    return false;
}

void SD_SetPosition (int channel, int leftvol, int rightvol)
{
    (void)channel; (void)leftvol; (void)rightvol;
}

void SD_StopSound (void)
{
}

void SD_WaitSoundDone (void)
{
}

void SD_SetDigiDevice (byte mode)
{
    DigiMode = mode;
}

void SD_PrepareSound (int which)
{
    (void)which;
}

int SD_PlayDigitized (word which, int leftpos, int rightpos)
{
    (void)which; (void)leftpos; (void)rightpos;
    return -1;
}

void SD_StopDigitized (void)
{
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
    SoundMode = sdm_Off;
    (void)mode;
    return true;
}

boolean SD_SetMusicMode (byte mode)
{
    MusicMode = smm_Off;
    (void)mode;
    return true;
}

word SD_SoundPlaying (void)
{
    return 0;
}
