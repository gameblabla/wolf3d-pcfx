//
//      ID Engine
//      ID_SD.h - Sound Manager Header
//      Version for Wolfenstein
//      By Jason Blochowiak
//
//      PC-FX: the DOS sound-DEVICE model is gone. The original picked between a
//      PC speaker, an AdLib (OPL2 FM) and a SoundBlaster, and the menu made the
//      player choose one per category; this machine has exactly one sound path
//      (KING's ADPCM voices, see id_sd.c / platform/wolf_sound.c) so there is
//      nothing to choose between. Everything that expressed that choice --
//      SDMode/SMMode/SDSMode, SoundMode/MusicMode/DigiMode, AdLibPresent and
//      friends, and the PCSound/AdLibSound/Instrument lump layouts the two
//      synths read out of AUDIOT.WL6 -- has been deleted rather than stubbed,
//      because a stub still invites call sites to branch on a distinction that
//      does not exist here.
//
//      What replaces it is two volumes, 0..SD_MAX_VOLUME. Zero means off, which
//      is what the old "device = none" settings really meant to the player.
//

#ifndef __ID_SD_H_
#define __ID_SD_H_

#define TickBase        70      // 70Hz per tick - used as a base for timer 0

/* PC-FX: was SDL_mixer's channel count. Kept as a plain constant -- the real
 * voice count is WSND_VOICES (2), but channelSoundPos[] and its iterators
 * (wl_game.c UpdateSoundLoc) are still sized against this. */
#define MIX_CHANNELS    16

/* Volume scale for both sliders. 0 = silent; the sound menu shows 0..15 as a
 * 16-segment bar (CP_Sound in wl_menu.c). */
#define SD_MAX_VOLUME   15

typedef struct
{
    int valid;
    fixed globalsoundx, globalsoundy;
} globalsoundpos;

typedef struct
{
    uint32_t startpage;
    uint32_t length;
} digiinfo;

extern globalsoundpos channelSoundPos[];

// Global variables
extern  boolean         SoundPositioned;
extern  int             SfxVolume, MusicVolume;
extern  word            NumDigi;
extern  digiinfo        *DigiList;
extern  int             DigiMap[];
extern  int             DigiChannel[];

#define GetTimeCount()  (GetTicks())

// Function prototypes
void            Delay (int32_t wolfticks);

extern  void    SD_Startup(void),
                SD_Shutdown(void);

extern  int     SD_GetChannelForDigi(int which);
extern  void    SD_PositionSound(int leftvol,int rightvol);
extern  boolean SD_PlaySound (int sound);
extern  void    SD_SetPosition(int channel, int leftvol,int rightvol);
extern  void    SD_StopSound(void),
                SD_WaitSoundDone(void);

extern  void    SD_StartMusic(int chunk);
extern  void    SD_ContinueMusic(int chunk, int startoffs);

/* Query-only: which CD-DA track a chunk resolves to, and which one is
 * currently playing -- lets a caller skip SD_StartMusic() (and the real,
 * audible stop-then-restart it does) when it would just re-select the
 * track already playing. See StartCPMusic in wl_menu.c. */
extern  int     SD_MusicChunkTrack(int chunk);
extern  int     SD_MusicCurrentTrack(void);

/* PC-FX: gameplay's own entry point, used by StartMusic/ContinueMusic in
 * wl_play.c instead of the STARTMUSIC+musicnames chunk indirection -- see
 * the comment on wolf_music_level_track[] in id_sd.c for why. */
extern  void    SD_StartLevelMusic(int episode, int mapon);

extern  void    SD_MusicOn(void),
                SD_FadeOutMusic(void);
extern  int     SD_MusicOff(void);

extern  boolean SD_MusicPlaying(void);
extern  word    SD_SoundPlaying(void);

/* Both clamp to 0..SD_MAX_VOLUME and take effect immediately, including on
 * whatever is already playing. */
extern  void    SD_SetSfxVolume(int volume);
extern  void    SD_SetMusicVolume(int volume);

extern  void	SD_PrepareSound(int which);
extern  int     SD_PlayDigitized(word which,int leftpos,int rightpos);
extern  void    SD_StopDigitized(void);

#endif
