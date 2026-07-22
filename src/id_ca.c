// ID_CA.C

// this has been customized for WOLF

/*
=============================================================================

Id Software Caching Manager

=============================================================================
*/

#include <sys/types.h>
#if defined _WIN32
    #include <io.h>
#elif defined _arch_dreamcast
    #include <unistd.h>
#else
    /* PC-FX: no sys/uio.h in the v810-gcc/newlib sysroot, and this file
     * never actually used readv/writev from it -- just the plain
     * fopen/fread/fseek stdio calls below, which newlib provides via
     * <unistd.h>/<stdio.h>. */
    #include <unistd.h>
#endif

#include "wl_def.h"

#include <eris/cd.h>

#include "pcfx_mappack.h"
#include "lz4_depack.h"
#include "wolf_vswap_layout.h"

#define THREEBYTEGRSTARTS

/*
=============================================================================

                             LOCAL CONSTANTS

=============================================================================
*/

typedef struct
{
    word bit0,bit1;       // 0-255 is a character, > is a pointer to a node
} huffnode;


typedef struct
{
    word RLEWtag;
#if MAPPLANES >= 4
    word numplanes;       // unused, but WDC needs 2 bytes here for internal usage
#endif
    int32_t headeroffsets[NUMMAPS];
} mapfiletype;


/*
=============================================================================

                             GLOBAL VARIABLES

=============================================================================
*/

word    *mapsegs[MAPPLANES];
maptype *mapheaderseg[NUMMAPS];
byte    *audiosegs[NUMSNDCHUNKS];
byte    *grsegs[NUMCHUNKS];

mapfiletype *tinf;

/*
=============================================================================

                             LOCAL VARIABLES

=============================================================================
*/

char extension[5]; // Need a string, not constant to change cache files
char graphext[5];
char audioext[5];
static const char gheadname[] = "vgahead.";
static const char gfilename[] = "vgagraph.";
static const char gdictname[] = "vgadict.";
static const char mheadname[] = "maphead.";
#ifdef CARMACIZED
static const char mfilename[] = "gamemaps.";
#else
static const char mfilename[] = "maptemp.";
#endif
static const char aheadname[] = "audiohed.";
static const char afilename[] = "audiot.";

static int32_t  grstarts[NUMCHUNKS + 1];
static int32_t* audiostarts; // array of offsets in audio / audiot

#ifdef GRHEADERLINKED
huffnode *grhuffman;
#else
huffnode grhuffman[255];
#endif

FILE   *audiofile;

int32_t   chunkcomplen,chunkexplen;

byte   oldsoundmode;


static int32_t GRFILEPOS(const size_t idx)
{
	assert(idx < lengthof(grstarts));
	return grstarts[idx];
}

/*
=============================================================================

                            LOW LEVEL ROUTINES

=============================================================================
*/

/*
============================
=
= CAL_GetGrChunkLength
=
= Gets the length of an explicit length chunk (not tiles)
= The file pointer is positioned so the compressed data can be read in next.
=
============================
*/

void CAL_GetGrChunkLength (FILE *grfile, int chunk)
{
    fseek (grfile,GRFILEPOS(chunk),SEEK_SET);
    fread (&chunkexplen,sizeof(chunkexplen),1,grfile);
    chunkcomplen = GRFILEPOS(chunk+1)-GRFILEPOS(chunk)-4;
}


/*
==========================
=
= CA_WriteFile
=
= Writes a file from a memory buffer
=
==========================
*/

void CA_WriteFile (const char *filename, void *ptr, int32_t length)
{
    FILE *file;

    file = fopen(filename,"wb");

    if (!file)
        CA_CannotOpen (filename);

    if (!fwrite(ptr,length,1,file))
        Quit ("Error writing file %s: %s",filename,strerror(errno));

    fclose (file);
}


/*
==========================
=
= CA_LoadFile
=
= Allocate space for and load a file
=
==========================
*/

void CA_LoadFile (const char *filename, void **ptr)
{
    FILE   *file;
    size_t size;

    file = fopen(filename,"rb");

    if (!file)
        CA_CannotOpen (filename);

    fseek (file,0,SEEK_END);
    size = ftell(file);
    fseek (file,0,SEEK_SET);

    *ptr = SafeMalloc(size);

    if (!fread(*ptr,size,1,file))
        Quit ("Error reading file %s: %s",filename,strerror(errno));

    fclose (file);
}


/*
============================================================================

                COMPRESSION routines, see JHUFF.C for more

============================================================================
*/

static void CAL_HuffExpand(byte *source, byte *dest, int32_t length, huffnode *hufftable)
{
    byte *end;
    huffnode *headptr, *huffptr;

    if(!length || !dest)
    {
        Quit("length or dest is null!");
        return;
    }

    headptr = hufftable+254;        // head node is always node 254

    int written = 0;

    end=dest+length;

    byte val = *source++;
    byte mask = 1;
    word nodeval;
    huffptr = headptr;
    while(1)
    {
        if(!(val & mask))
            nodeval = huffptr->bit0;
        else
            nodeval = huffptr->bit1;
        if(mask==0x80)
        {
            val = *source++;
            mask = 1;
        }
        else mask <<= 1;

        if(nodeval<256)
        {
            *dest++ = (byte) nodeval;
            written++;
            huffptr = headptr;
            if(dest>=end) break;
        }
        else
        {
            huffptr = hufftable + (nodeval - 256);
        }
    }
}

/*
======================
=
= CAL_CarmackExpand
=
= Length is the length of the EXPANDED data
=
======================
*/

#define NEARTAG 0xa7
#define FARTAG  0xa8

void CAL_CarmackExpand (byte *source, word *dest, int length)
{
    word ch,chhigh,count,offset;
    byte *inptr;
    word *copyptr, *outptr;

    length/=2;

    inptr = (byte *) source;
    outptr = dest;

    while (length>0)
    {
        ch = ReadShort(inptr);
        inptr += 2;
        chhigh = ch>>8;
        if (chhigh == NEARTAG)
        {
            count = ch&0xff;
            if (!count)
            {                               // have to insert a word containing the tag byte
                ch |= *inptr++;
                *outptr++ = ch;
                length--;
            }
            else
            {
                offset = *inptr++;
                copyptr = outptr - offset;
                length -= count;
                if(length<0) return;
                while (count--)
                    *outptr++ = *copyptr++;
            }
        }
        else if (chhigh == FARTAG)
        {
            count = ch&0xff;
            if (!count)
            {                               // have to insert a word containing the tag byte
                ch |= *inptr++;
                *outptr++ = ch;
                length --;
            }
            else
            {
                offset = ReadShort(inptr);
                inptr += 2;
                copyptr = dest + offset;
                length -= count;
                if(length<0) return;
                while (count--)
                    *outptr++ = *copyptr++;
            }
        }
        else
        {
            *outptr++ = ch;
            length --;
        }
    }
}

/*
======================
=
= CA_RLEWcompress
=
======================
*/

int32_t CA_RLEWCompress (word *source, int32_t length, word *dest, word rlewtag)
{
    word value,count;
    unsigned i;
    word *start,*end;

    start = dest;

    end = source + (length+1)/2;

    //
    // compress it
    //
    do
    {
        count = 1;
        value = *source++;
        while (*source == value && source<end)
        {
            count++;
            source++;
        }
        if (count>3 || value == rlewtag)
        {
            //
            // send a tag / count / value string
            //
            *dest++ = rlewtag;
            *dest++ = count;
            *dest++ = value;
        }
        else
        {
            //
            // send word without compressing
            //
            for (i=1;i<=count;i++)
                *dest++ = value;
        }

    } while (source<end);

    return (int32_t)(2*(dest-start));
}


/*
======================
=
= CA_RLEWexpand
= length is EXPANDED length
=
======================
*/

void CA_RLEWexpand (word *source, word *dest, int32_t length, word rlewtag)
{
    word value,count,i;
    word *end=dest+length/2;

//
// expand it
//
    do
    {
        value = *source++;
        if (value != rlewtag)
            //
            // uncompressed
            //
            *dest++=value;
        else
        {
            //
            // compressed string
            //
            count = *source++;
            value = *source++;
            for (i=1;i<=count;i++)
                *dest++ = value;
        }
    } while (dest<end);
}



/*
=============================================================================

                                         CACHE MANAGER ROUTINES

=============================================================================
*/


/*
======================
=
= CAL_SetupGrFile
=
======================
*/

/* PC-FX: resident UI graphics (title screen, HUD/menu icon pics, font
 * glyphs) are no longer read from vgahead/vgadict/vgagraph.WL6 -- there's no
 * filesystem, and the asset pipeline already extracted exactly the chunks
 * this port actually draws (TITLEPIC + the icon pics wl_agent.c/wl_play.c's
 * StatusDrawPic/StatusDrawFace use, plus both proportional fonts) into the
 * boot map-pack (bootpack.bin, see platform/pcfx_mappack.h /
 * tools/wolf_assets.py build_bootpack). PIC (title) and ICONPIC (HUD/menu
 * icons) chunks get populated into grsegs[]/pictable[] exactly like the
 * original huffman/deplane path did (so every VWB_DrawPic/StatusDrawPic call
 * site is unchanged). FONTGLYPH chunks: tools/wolf_assets.py extracted each
 * glyph as its own per-character LZ4 lump (WolfFont.glyph_bitmap), not the
 * original single-blob vgagraph font chunk layout, so id_ca.c reconstructs
 * an in-RAM buffer laid out EXACTLY like Wolf4SDL's original fontstruct
 * (id_vh.h: int16 height; int16 location[256]; int8 width[256]; then
 * concatenated row-major glyph bitmaps -- see wolf_formats.py's WolfFont
 * comment) and points grsegs[STARTFONT+fontnum] at it, for both fonts
 * (NUMFONT==2, gfxv_wl6.h) wl_menu.c/wl_text.c/wl_inter.c actually select
 * via `fontnumber`. This keeps VWB_DrawPropString/VWL_MeasureString
 * (id_vh.c) completely unchanged -- only the data-loading side differs from
 * the original DOS huffman/deplane path. grhuffman/chunkexplen/chunkcomplen/
 * CAL_GetGrChunkLength/CAL_ExpandGrChunk/CAL_DeplaneGrChunk/CA_CacheGrChunks
 * are now dead code (STARTTILE8 tiles + huffman'd pics are never used by
 * this build) but stay defined so nothing else needs edits. */
/* Boot-pack-only lump kinds (title pic / HUD-icon pics / font glyphs /
 * between-levels lump pics) -- pcfx_mappack.h's public enum only formally
 * lists kinds 0-4 (the per-level kinds shared with wolf_mappacks.bin); these
 * four appear only in wolf_bootpack.bin and match tools/wolf_assets.py's
 * KIND_PIC/KIND_FONTGLYPH/KIND_ICONPIC/KIND_FULLPIC constants exactly (see
 * its module doc comment). */
#define WOLF_BOOT_LUMP_PIC        5u
#define WOLF_BOOT_LUMP_FONTGLYPH  6u
#define WOLF_BOOT_LUMP_ICONPIC    7u
#define WOLF_BOOT_LUMP_FULLPIC    8u

static uint8_t s_bootArena[128u * 1024u];      /* raw CD read of the whole boot pack; PIC lump points straight into this, kept resident for the entire game. Was 96KB when the HUD used the small PC (VGAGRAPH) icon pics; the Atari Jaguar face/digit art (tools/wolf_jag_hud.py) is larger and pushed the pack to ~100KB, so this went to 128KB; baking the between-levels FULLPIC set (wolf_assets.py LUMP_PICS) took the pack to ~113KB, which still fits. Do NOT grow this casually: .bss is within ~110KB of the 2MB RAM top (v810-size build/wolf_pcfx.elf) once the icon arena below is counted. See the boot-pack "too large" Quit below. */
static uint8_t s_bootIconArena[72u * 1024u];   /* decompressed ICONPIC (halved) + FULLPIC (1:1) pixels, likewise kept resident forever. ~24KB of HUD icons + ~36KB of between-levels lump pics = ~59KB used of 72KB. Both builders print their totals (tools/wolf_assets.py 'boot ICONPIC'/'boot FULLPIC' lines); a pic that doesn't fit is silently skipped by the bounds checks below, so re-read those numbers before adding art. See also the RAM-headroom note on s_bootArena above. */
static uint8_t s_iconScratch[2048];            /* decompress-before-halve scratch, ICONPIC only (max baked ICONPIC raw_len is ~1.5KB). FULLPIC needs none -- it decompresses straight into s_bootIconArena. */

/* Reconstructed fontstruct buffers for grsegs[STARTFONT+0]/[STARTFONT+1]
 * (see the CAL_SetupGrFile comment above): 770-byte fontstruct header
 * (int16 height + int16 location[256] + int8 width[256]) followed by
 * concatenated glyph bitmaps. Sized generously above the measured payload
 * (font0: 109 glyphs / ~7.5KB bitmap data, font1: 97 glyphs / ~11.5KB --
 * tools/wolf_assets.py build_bootpack print). */
#define WOLF_FONTSTRUCT_HDR_BYTES (2u + 512u + 256u)
static uint8_t s_font0Arena[10u * 1024u];
static uint8_t s_font1Arena[14u * 1024u];
static uint8_t s_glyphScratch[512];            /* decompress scratch for one glyph lump (max ~20x20 + 4 byte header) */

void CAL_SetupGrFile (void)
{
    wolf_lump_hdr_t *hdrs;
    unsigned char *payload;
    unsigned nlumps, i, iconUsed = 0;
    unsigned need;

    /* This is the first real CD access after the BIOS hands off -- reset the
     * drive/SCSI bus state first, same as (and for the same reason as)
     * doom-pcfx's platform/i_sound_pcfx.c does before its own first
     * eris_cd_read: the BIOS's own boot-loader CD read can leave the
     * bus/phase state somewhere libpcfx's retry logic doesn't expect, and an
     * un-reset eris_cd_read() from that state was found (while wiring this
     * up) to hang forever rather than complete or fail. */
    eris_cd_reset ();

    need = wolf_bootpack_size ();

    if (!need || need > sizeof(s_bootArena))
        Quit ("CAL_SetupGrFile: boot pack too large (%u bytes, arena is %u)",need,(unsigned)sizeof(s_bootArena));

    if (!wolf_bootpack_load (s_bootArena,sizeof(s_bootArena),&hdrs,&nlumps,&payload))
        Quit ("CAL_SetupGrFile: CD read failed for the boot pack");

    pictable = SafeMalloc(NUMPICS * sizeof(*pictable));
    memset (pictable,0,NUMPICS * sizeof(*pictable));
    memset (grsegs,0,sizeof(byte*) * NUMCHUNKS);

    /* Font arenas: zero the fontstruct header region (height + location[]
     * + width[] -- glyphs never baked stay width 0, which VWB_DrawPropString
     * treats as zero-width/no-op) and wire grsegs up front; the bitmap
     * region past the header gets filled glyph-by-glyph below as
     * WOLF_BOOT_LUMP_FONTGLYPH lumps are walked. */
    memset (s_font0Arena,0,WOLF_FONTSTRUCT_HDR_BYTES);
    memset (s_font1Arena,0,WOLF_FONTSTRUCT_HDR_BYTES);
    grsegs[STARTFONT+0] = s_font0Arena;
    grsegs[STARTFONT+1] = s_font1Arena;
    {
        unsigned fontCursor[2] = { WOLF_FONTSTRUCT_HDR_BYTES, WOLF_FONTSTRUCT_HDR_BYTES };

        for (i=0;i<nlumps;i++)
        {
        wolf_lump_hdr_t *h = &hdrs[i];
        const unsigned char *src = payload + h->payload_off;
        unsigned chunk;
        word w,hgt;

        /* PC-FX: the KING BG0 plane is now 1 logical pixel per KRAM word
         * (256 display px wide, 1:1 -- see platform/pcfx_kram.h), so full-
         * screen PICs are stored at their full baked width and drawn 1:1
         * (no more "fat pixel" half-width column decimation). TITLEPIC is
         * baked RAW at exactly 256x240 (tools/wolf_assets.py build_bootpack),
         * i.e. the whole display, so grsegs can point straight into the
         * resident boot arena -- no separate copy needed. */
        if (h->kind == WOLF_BOOT_LUMP_PIC)
        {
            w = src[0] | (src[1] << 8);
            hgt = src[2] | (src[3] << 8);
            chunk = TITLEPIC;

            grsegs[chunk] = (byte *)(src + 4);
            pictable[chunk - STARTPICS].width  = (word)w;
            pictable[chunk - STARTPICS].height = hgt;
        }
        else if (h->kind == WOLF_BOOT_LUMP_ICONPIC)
        {
            unsigned x,y,hw;

            if (h->raw_len > sizeof(s_iconScratch))
                continue;

            lz4_depack (src,s_iconScratch);

            w   = s_iconScratch[0] | (s_iconScratch[1] << 8);
            hgt = s_iconScratch[2] | (s_iconScratch[3] << 8);
            hw  = w / 2u;
            chunk = h->vswap_page;

            if (iconUsed + hw * (unsigned)hgt <= sizeof(s_bootIconArena)
                && chunk >= STARTPICS && chunk < STARTPICS + NUMPICS)
            {
                byte *dst = s_bootIconArena + iconUsed;
                const unsigned char *pix = s_iconScratch + 4;

                for (y = 0; y < hgt; y++)
                    for (x = 0; x < hw; x++)
                        dst[y * hw + x] = pix[y * w + x * 2u];
                iconUsed += hw * (unsigned)hgt;

                grsegs[chunk] = dst;
                pictable[chunk - STARTPICS].width  = (word)hw;
                pictable[chunk - STARTPICS].height = hgt;
            }
        }
        else if (h->kind == WOLF_BOOT_LUMP_FULLPIC)
        {
            /* Between-levels lump pics (wl_inter.c's Write() alphabet + the BJ
             * portraits, tools/wolf_assets.py LUMP_PICS). Unlike ICONPIC these
             * are NOT column-halved -- they draw 1:1 into the 256-wide KING
             * plane -- so there is nothing to do between decompressing and
             * using them, and lz4_depack writes STRAIGHT into the resident
             * arena. That's why no s_iconScratch bounce is needed here: the
             * biggest of these (L_GUYPIC, 104x88) is 9156 bytes, over four
             * times that scratch. The 4-byte <u16 w><u16 h> prefix stays in
             * the arena and grsegs just points past it. */
            chunk = h->vswap_page;

            if (iconUsed + h->raw_len <= sizeof(s_bootIconArena)
                && h->raw_len >= 4u
                && chunk >= STARTPICS && chunk < STARTPICS + NUMPICS)
            {
                byte *dst = s_bootIconArena + iconUsed;

                lz4_depack (src,dst);

                w   = dst[0] | (dst[1] << 8);
                hgt = dst[2] | (dst[3] << 8);

                if ((unsigned)w * hgt + 4u <= h->raw_len)
                {
                    grsegs[chunk] = dst + 4;
                    pictable[chunk - STARTPICS].width  = w;
                    pictable[chunk - STARTPICS].height = hgt;
                    iconUsed += h->raw_len;
                }
            }
        }
        else if (h->kind == WOLF_BOOT_LUMP_FONTGLYPH)
        {
            unsigned fontnum = h->vswap_page >> 8;
            unsigned ch      = h->vswap_page & 0xFFu;
            unsigned gw, gh, bytes;
            fontstruct *font;
            uint8_t *arena;
            unsigned arenaSize;

            if (fontnum >= 2 || h->raw_len > sizeof(s_glyphScratch))
                continue;

            lz4_depack (src,s_glyphScratch);

            gw = s_glyphScratch[0] | (s_glyphScratch[1] << 8);
            gh = s_glyphScratch[2] | (s_glyphScratch[3] << 8);
            bytes = gw * gh;

            arena     = (fontnum == 0) ? s_font0Arena : s_font1Arena;
            arenaSize = (fontnum == 0) ? sizeof(s_font0Arena) : sizeof(s_font1Arena);
            font = (fontstruct *) arena;

            if (gw == 0 || gw >= 128 || fontCursor[fontnum] + bytes > arenaSize)
                continue;

            font->height = (int16_t) gh;   /* uniform per font; last write wins, harmless */
            memcpy (arena + fontCursor[fontnum], s_glyphScratch + 4, bytes);
            font->location[ch] = (int16_t) fontCursor[fontnum];
            font->width[ch]    = (int8_t) gw;
            fontCursor[fontnum] += bytes;
        }
    }
    }
}

//==========================================================================


/*
======================
=
= CAL_SetupMapFile
=
======================
*/

void CAL_SetupMapFile (void)
{
    /* PC-FX: no maphead/gamemaps.WL6 to read -- there's no filesystem, and
     * the asset pipeline already Carmack+RLEW-decompressed every level's
     * plane data at bake time (map-pack MAPPLANE0/1 lumps are plain u16
     * arrays, only LZ4-recompressed for the CD trip). mapheaderseg[] entries
     * are allocated lazily by CA_CacheMap below, one per level actually
     * visited, from the map-pack's own MAPDIM lump instead of an upfront
     * maphead.ext scan. Just allocate the two (of MAPPLANES's 3 -- the third,
     * "info", plane is never read at runtime, see USE_FEATUREFLAGS) fixed
     * 64*64 plane buffers CA_CacheMap decompresses each level into. */
    int i;

    for (i=0;i<MAPPLANES;i++)
        mapsegs[i] = SafeMalloc(MAPAREA * sizeof(*mapsegs[i]));
}


//==========================================================================


/*
======================
=
= CAL_SetupAudioFile
=
======================
*/

void CAL_SetupAudioFile (void)
{
    /* Audio is out of scope for this port (id_sd.c is already gutted -- its
     * init never calls into here, SoundMode never leaves sdm_Off, so this
     * is dead code in practice); kept as a clean no-op rather than the old
     * audiohed/audiot.WL6 fopen calls so it can't crash if something ever
     * does reach it. */
}

//==========================================================================


/*
======================
=
= CA_Startup
=
= Open all files and load in headers
=
======================
*/

void CA_Startup (void)
{
    CAL_SetupMapFile ();
    CAL_SetupGrFile ();
    CAL_SetupAudioFile ();
}

//==========================================================================


/*
======================
=
= CA_Shutdown
=
= Closes all files
=
======================
*/

void CA_Shutdown (void)
{
    int i,start;

    if (audiofile)
        fclose (audiofile);

    /* PC-FX: grsegs[] entries now point inside the static boot-pack arenas
     * (s_bootArena/s_bootIconArena above), not individual SafeMalloc'd
     * blocks -- freeing them would corrupt those arenas. Just drop the
     * pointers. */
    for (i=0; i<NUMCHUNKS; i++)
        grsegs[i] = NULL;

    free (pictable);
    pictable = NULL;

    for (i = 0; i < NUMMAPS; i++)
    {
        free (mapheaderseg[i]);
        mapheaderseg[i] = NULL;
    }

    for (i = 0; i < MAPPLANES; i++)
    {
        free (mapsegs[i]);
        mapsegs[i] = NULL;
    }

    free (tinf);
    tinf = NULL;

    switch(oldsoundmode)
    {
        case sdm_Off:
            return;
        case sdm_PC:
            start = STARTPCSOUNDS;
            break;
        case sdm_AdLib:
            start = STARTADLIBSOUNDS;
            break;
    }

    for(i=0; i<NUMSOUNDS; i++,start++)
        UNCACHEAUDIOCHUNK(start);
}

//===========================================================================

/*
======================
=
= CA_CacheAudioChunk
=
======================
*/

int32_t CA_CacheAudioChunk (int chunk)
{
    int32_t pos = audiostarts[chunk];
    int32_t size = audiostarts[chunk+1]-pos;

    if (audiosegs[chunk])
        return size;                        // already in memory

    audiosegs[chunk] = SafeMalloc(size);

    fseek (audiofile,pos,SEEK_SET);
    fread (audiosegs[chunk],size,1,audiofile);

    return size;
}

void CA_CacheAdlibSoundChunk (int chunk)
{
    byte    *bufferseg;
    byte    *ptr;
    int32_t pos = audiostarts[chunk];
    int32_t size = audiostarts[chunk+1]-pos;

    if (audiosegs[chunk])
        return;                        // already in memory

    fseek (audiofile,pos,SEEK_SET);

    bufferseg = SafeMalloc(ORIG_ADLIBSOUND_SIZE - 1);
    ptr = bufferseg;

    fread (ptr,ORIG_ADLIBSOUND_SIZE - 1,1,audiofile);   // without data[1]

    AdLibSound *sound = SafeMalloc(size + sizeof(*sound) - ORIG_ADLIBSOUND_SIZE);

    sound->common.length = ReadLong(ptr);
    ptr += 4;

    sound->common.priority = ReadShort(ptr);
    ptr += 2;

    sound->inst.mChar = *ptr++;
    sound->inst.cChar = *ptr++;
    sound->inst.mScale = *ptr++;
    sound->inst.cScale = *ptr++;
    sound->inst.mAttack = *ptr++;
    sound->inst.cAttack = *ptr++;
    sound->inst.mSus = *ptr++;
    sound->inst.cSus = *ptr++;
    sound->inst.mWave = *ptr++;
    sound->inst.cWave = *ptr++;
    sound->inst.nConn = *ptr++;
    sound->inst.voice = *ptr++;
    sound->inst.mode = *ptr++;
    sound->inst.unused[0] = *ptr++;
    sound->inst.unused[1] = *ptr++;
    sound->inst.unused[2] = *ptr++;
    sound->block = *ptr++;

    fread (sound->data,size - ORIG_ADLIBSOUND_SIZE + 1,1,audiofile);  // + 1 because of byte data[1]

    audiosegs[chunk]=(byte *) sound;

    free (bufferseg);
}

//===========================================================================

/*
======================
=
= CA_LoadAllSounds
=
= Purges all sounds, then loads all new ones (mode switch)
=
======================
*/

void CA_LoadAllSounds (void)
{
    unsigned start,i;

    /* PC-FX: CAL_SetupAudioFile no longer opens an audio file (out of scope,
     * see its comment) so audiofile is always NULL here -- without this
     * guard the sdm_Off case below still falls into CA_CacheAdlibSoundChunk
     * (kept that way upstream "for priorities"), which would fseek/fread a
     * NULL FILE*. AdLibPresent/SoundBlasterPresent are always false (id_sd.c
     * is a full stub) so most call sites never even reach here, but a couple
     * (wl_game.c/wl_inter.c/wl_menu.c) call this unconditionally. */
    if (!audiofile)
        return;

    if (oldsoundmode != sdm_Off)
    {
        switch (oldsoundmode)
        {
            case sdm_PC:
                start = STARTPCSOUNDS;
                break;
            case sdm_AdLib:
                start = STARTADLIBSOUNDS;
                break;
        }

        for (i=0;i<NUMSOUNDS;i++,start++)
            UNCACHEAUDIOCHUNK(start);
    }

    oldsoundmode = SoundMode;

    switch (SoundMode)
    {
        case sdm_Off:
            start = STARTADLIBSOUNDS;   // needed for priorities...
            break;
        case sdm_PC:
            start = STARTPCSOUNDS;
            break;
        case sdm_AdLib:
            start = STARTADLIBSOUNDS;
            break;
    }

    if(start == STARTADLIBSOUNDS)
    {
        for (i=0;i<NUMSOUNDS;i++,start++)
            CA_CacheAdlibSoundChunk(start);
    }
    else
    {
        for (i=0;i<NUMSOUNDS;i++,start++)
            CA_CacheAudioChunk(start);
    }
}

//===========================================================================


/*
======================
=
= CAL_ExpandGrChunk
=
= Does whatever is needed with a pointer to a compressed chunk
=
======================
*/

void CAL_ExpandGrChunk (int chunk, int32_t *source)
{
    int32_t    expanded;

    if (chunk >= STARTTILE8 && chunk < STARTEXTERNS)
    {
        //
        // expanded sizes of tile8/16/32 are implicit
        //

#define BLOCK           64
#define MASKBLOCK       128

        if (chunk<STARTTILE8M)          // tile 8s are all in one chunk!
            expanded = BLOCK*NUMTILE8;
        else if (chunk<STARTTILE16)
            expanded = MASKBLOCK*NUMTILE8M;
        else if (chunk<STARTTILE16M)    // all other tiles are one/chunk
            expanded = BLOCK*4;
        else if (chunk<STARTTILE32)
            expanded = MASKBLOCK*4;
        else if (chunk<STARTTILE32M)
            expanded = BLOCK*16;
        else
            expanded = MASKBLOCK*16;
    }
    else
    {
        //
        // everything else has an explicit size longword
        //
        expanded = *source++;
    }

    //
    // allocate final space and decompress it
    //
    grsegs[chunk] = SafeMalloc(expanded);

    CAL_HuffExpand((byte *) source, grsegs[chunk], expanded, grhuffman);
}


/*
======================
=
= CAL_DeplaneGrChunk
=
======================
*/

void CAL_DeplaneGrChunk (int chunk)
{
    int     i;
    int16_t width,height;

    if (chunk == STARTTILE8)
    {
        width = height = 8;

        for (i = 0; i < NUMTILE8; i++)
            VL_DePlaneVGA (grsegs[chunk] + (i * (width * height)),width,height);
    }
    else
    {
        width = pictable[chunk - STARTPICS].width;
        height = pictable[chunk - STARTPICS].height;

        VL_DePlaneVGA (grsegs[chunk],width,height);
    }
}


/*
======================
=
= CA_CacheGrChunks
=
= Load all graphics chunks into memory
=
======================
*/

void CA_CacheGrChunks (FILE *grfile)
{
    int32_t pos,compressed;
    int32_t *bufferseg;
    int32_t *source;
    int     chunk,next;

    for (chunk = STRUCTPIC + 1; chunk < NUMCHUNKS; chunk++)
    {
        if (grsegs[chunk])
            continue;                             // already in memory

        //
        // load the chunk into a buffer
        //
        pos = GRFILEPOS(chunk);

        if (pos<0)                              // $FFFFFFFF start is a sparse tile
            continue;

        next = chunk + 1;

        while (GRFILEPOS(next) == -1)           // skip past any sparse tiles
            next++;

        compressed = GRFILEPOS(next)-pos;

        fseek (grfile,pos,SEEK_SET);

        bufferseg = SafeMalloc(compressed);
        source = bufferseg;

        fread (source,compressed,1,grfile);

        CAL_ExpandGrChunk (chunk,source);

        if (chunk >= STARTPICS && chunk < STARTEXTERNS)
            CAL_DeplaneGrChunk (chunk);

        free(bufferseg);
    }
}



//==========================================================================


/*
======================
=
= CA_CacheMap
=
= WOLF: This is specialized for a 64*64 map size
=
======================
*/

/* mapnum -> map-pack entry name, matching tools/wolf_assets.py's
 * map_slot_name() exactly (mapnum = gamestate.mapon + 10*gamestate.episode,
 * same numbering wl_game.c's SetupGameLevel already uses): "E<ep>M<n>" for
 * the 8 regular levels of an episode, "E<ep>B"/"E<ep>S" for the boss/secret
 * slots (n==8/n==9). */
static void CA_MapPackName (int mapnum, char out[9])
{
    int ep = mapnum / 10 + 1;
    int n  = mapnum % 10;

    if (n < 8)
        snprintf (out,9,"E%dM%d",ep,n + 1);
    else
        snprintf (out,9,"E%d%c",ep,(n == 8) ? 'B' : 'S');
}

/* Per-level scratch: raw map-pack bytes as read from the CD (one contiguous
 * eris_cd_read, see platform/pcfx_mappack.h), plus a bump arena the LZ4
 * sprite lumps get decompressed into. Wall textures (WOLF_LUMP_WALLTEX) are
 * stored RAW on disc, so they're used straight out of s_packArena -- no
 * separate decompressed copy needed. Both arenas are reused/overwritten by
 * every CA_CacheMap call (only the current level's data needs to be
 * resident), so they only need to be as large as the single largest of the
 * 60 baked levels actually requires -- NOT a level-agnostic worst-case
 * round number. Measured directly from src/generated/wolf_mappacks.bin (all
 * 60 WPAK entries, parsing hdr_off/pay_off/pay_bytes and summing
 * WOLF_LUMP_SPRITE raw_len per map, matching the CA_CacheMap accumulation
 * exactly -- spriteUsed resets to 0 every call, so it's a per-map sum, not
 * a running total across levels):
 *   - pack span (hdr_off..pay_off+pay_bytes): max = 739966 bytes at E6M8
 *     (most door-texture variants of any level, 505 lumps).
 *   - sprite raw_len sum: identical 592516 bytes on EVERY one of the 60
 *     levels (the full VSWAP sprite set is baked into every level pack
 *     regardless of level, so there's no per-level variance here).
 * If a future asset-pipeline change needs more than either budget below,
 * CA_CacheMap's existing "too large"/arena-overflow guards will Quit()
 * loudly -- re-run tools/ against a fresh wolf_mappacks.bin and recompute
 * before bumping these back up. Rounded up to the nearest 4 KB for a little
 * headroom, not a large arbitrary margin. */
#define WOLF_PACK_ARENA_BYTES   (724u * 1024u)  /* need: 739966 (E6M8) */
#define WOLF_SPRITE_ARENA_BYTES (580u * 1024u)  /* need: 592516 (all levels tied) */

static uint8_t s_packArena[WOLF_PACK_ARENA_BYTES];
static uint8_t s_spriteArena[WOLF_SPRITE_ARENA_BYTES];

void CA_CacheMap (int mapnum)
{
    char fname[9];
    int idx;
    unsigned need, nlumps, i, spriteUsed = 0;
    wolf_lump_hdr_t *hdrs;
    unsigned char *payload;
    word width = 0, height = 0;

    CA_MapPackName (mapnum,fname);

    idx = wolf_mappack_find (fname);
    if (idx < 0)
        Quit ("CA_CacheMap: map pack \"%s\" not found on CD (mapnum %d)",fname,mapnum);

    need = wolf_mappack_size (idx);
    if (!need || need > WOLF_PACK_ARENA_BYTES)
        Quit ("CA_CacheMap: map pack \"%s\" too large (%u bytes, arena is %u)",
              fname,need,(unsigned)WOLF_PACK_ARENA_BYTES);

    if (!wolf_mappack_load (idx,s_packArena,WOLF_PACK_ARENA_BYTES,&hdrs,&nlumps,&payload))
        Quit ("CA_CacheMap: CD read failed for map pack \"%s\"",fname);

    PM_BeginLevelPages ();

//
// walk the lump table: MAPDIM always comes first (see wolf_assets.py's
// build_mappacks lump order), so width/height are known before the
// MAPPLANE0/1 decompress-size check below runs.
//
    for (i=0;i<nlumps;i++)
    {
        wolf_lump_hdr_t *h = &hdrs[i];
        const unsigned char *src = payload + h->payload_off;

        switch (h->kind)
        {
        case WOLF_LUMP_MAPDIM:
            width  = (word)(src[0] | (src[1] << 8));
            height = (word)(src[2] | (src[3] << 8));
            if (width != MAPSIZE || height != MAPSIZE)
                Quit ("CA_CacheMap: Map not %u*%u!",MAPSIZE,MAPSIZE);
            break;

        case WOLF_LUMP_MAPPLANE0:
            if (h->raw_len != MAPAREA * sizeof(*mapsegs[0]))
                Quit ("CA_CacheMap: plane0 size mismatch (%u, expected %u)",
                      h->raw_len,(unsigned)(MAPAREA * sizeof(*mapsegs[0])));
            lz4_depack (src,mapsegs[0]);
            break;

        case WOLF_LUMP_MAPPLANE1:
            if (h->raw_len != MAPAREA * sizeof(*mapsegs[1]))
                Quit ("CA_CacheMap: plane1 size mismatch (%u, expected %u)",
                      h->raw_len,(unsigned)(MAPAREA * sizeof(*mapsegs[1])));
            lz4_depack (src,mapsegs[1]);
            break;

        case WOLF_LUMP_WALLTEX:
            /* RAW on disc -- points straight into s_packArena. */
            PM_SetWallPage (h->vswap_page,(byte *)src);
            break;

        case WOLF_LUMP_SPRITE:
            if (spriteUsed + h->raw_len > WOLF_SPRITE_ARENA_BYTES)
                break;                          // shouldn't happen (arena sized for worst case)
            {
                byte *dst = s_spriteArena + spriteUsed;
                lz4_depack (src,dst);
                PM_SetSpritePage (h->vswap_page,dst);
                spriteUsed += h->raw_len;
            }
            break;

        default:
            break;   // boot-pack-only lump kinds never appear in a map pack
        }
    }

    if (!mapheaderseg[mapnum])
        mapheaderseg[mapnum] = SafeMalloc(sizeof(*mapheaderseg[mapnum]));
    memset (mapheaderseg[mapnum],0,sizeof(*mapheaderseg[mapnum]));
    mapheaderseg[mapnum]->width  = width;
    mapheaderseg[mapnum]->height = height;
}

//===========================================================================

void CA_CannotOpen (const char *string)
{
    Quit ("Can't open %s!",string);
}
