#!/usr/bin/env python3
"""gen_wolf_sfx.py -- build a PC-FX KING ADPCM SFX bank from the 3DO
Wolfenstein 3D sound effects (../Sound/Sound*.aiff), falling back to
VSWAP.WL6 for any digi sound with no identified 3DO counterpart.

Wolfenstein's digitized sounds are indexed by DIGI index -- the 0..NumDigi-1
numbering of VSWAP.WL6's sound-info page, which is exactly what the engine's
DigiMap[] holds (see InitDigiMap/wolfdigimap[] in src/wl_main.c). DIGI_TO_3DO
below maps each digi index to the 3DO Sound*.aiff file that carries the same
line/effect, identified by ear and documented in ../AUDIO_MAPPING.md; indices
with no mapping (mostly menu/tally blips the 3DO release also left
undigitized) fall back to the original VSWAP source, same as before this
mapping existed.

VSWAP.WL6 stores its sounds as 4096-byte "sound pages" of 8-bit unsigned PCM
at ~7042 Hz, plus a final info chunk of (u16 startpage, u16 length) pairs.
The 3DO AIFFs are mono 16-bit signed PCM (see aiff_pcm16), typically at
11025 Hz -- both sources funnel into the same resample+encode pipeline below.
Everything is resampled to 8 kHz and encoded with the KING/SoundBox 4-bit
ADPCM scheme (nibble order 0,4,8,12; same step table as pcfxemu), 256-word
aligning every sound so it can be addressed by the hardware start register
(SAL = start>>8).

The bank is indexed by DIGI index, so SD_PlayDigitized(which) plays
wolf_sfx_meta[which] -- no second indirection, DigiMap[] already did that step.

Ported from doom-pcfx/tools/gen_pcfx_sfx.py; the encoder core (windowed-sinc
decimation + hardware-exact decoder search) is that file's, which measured
+6.5 dB segmental SNR over a naive encoder. Only the asset source differs.

Usage: gen_wolf_sfx.py --wl6dir <dir> --out-h <h> --out-bin <bin>
(--wl6dir also holds Sound/Sound*.aiff, alongside VSWAP.WL6 and Music/.)
"""
import sys, os, struct, argparse
from math import sin, cos, pi, ceil, gcd

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import wolf_formats as wf

# KING KRAM is 1 MB: two hardware pages of 0x40000 words (512 KB) each. This
# port's page 0 is the double-buffered framebuffer (see platform/pcfx_kram.h);
# page 1 holds the RAINBOW floor/ceiling stream from word 0 AND this ADPCM bank
# from KRAM_BASE. The bank is NOT free to use the rest of the page, though: the
# KING engine's KRAM auto-increment -- used by both the CD->KRAM DMA load and
# the ADPCM playback address -- wraps within a 0x20000-word HALF, holding bit 17
# fixed (see KING_GetADPCMHalfWord in pcfxemu/mednafen/pcfx/king.c: the address
# advance is `(addr & 0x20000) | ((addr + 1) & 0x1FFFF)`). A bank, or a
# still-playing sound within it, that crossed word 0x20000 would wrap back to
# word 0 of that half and eat the RAINBOW stream instead of failing. So the real
# budget is KRAM_BASE + bank_words <= 0x20000, not <= 0x40000.
#
# KRAM_BASE reserves 0x1000 words (8 KB) for RAINBOW, ~10x the 780-byte floor
# stream this port actually uses (src/generated/wolf_rainbow_floor.bin), and
# must stay 256-word aligned so the first sound is addressable by SAL.
KRAM_BASE    = 0x01000
BANK_BUDGET_BYTES = (0x20000 - KRAM_BASE) * 2   # 248 KB

# DST_RATE MUST be one of the KING ADPCM hardware rates -- the rate field is two
# bits, so only 32000/16000/8000/4000 exist (libpcfx adpcm_rate). A rate outside
# that set would silently mismatch the clocked channel and every sound would play
# back at the wrong pitch. Keep in step with WSND_ADPCM_RATE in
# platform/wolf_sound.c. 8 kHz is the cheapest rate that still sits above the
# source material's own 7042 Hz, so the resample is a mild interpolation rather
# than a decimation that would throw away content the original had.
DST_RATE     = 8000

# KING ADPCM control rate field (bits [3:2] of reg 0x50). Indexing this dict also
# makes an illegal DST_RATE a generator error rather than a silent pitch bug.
ADPCM_RATE_FIELD = {32000: 0, 16000: 1, 8000: 2, 4000: 3}[DST_RATE]

# ---- encoder quality knobs (see the module doc: doom-pcfx measured these) ----
# ANTIALIAS_RESAMPLE  Windowed-sinc rate conversion instead of bare linear
#     interpolation. Matters less here than it did for DOOM (7042 -> 8000 is
#     interpolation, not decimation, so there is no aliasing to fold back), but
#     the sinc kernel is still the better reconstruction and costs nothing at
#     build time.
# DECODER_EXACT  Search against the decoder the HARDWARE actually runs -- with
#     linear interpolation on, KING does `delta >>= ratefield` and then applies
#     it (1<<ratefield) times. Encoding against the naive `delta = step*(mag+1)`
#     lets the encoder's and the hardware's predictors drift apart.
ANTIALIAS_RESAMPLE = True
DECODER_EXACT      = True
SINC_LOBES         = 8       # windowed-sinc kernel half-width, in zero crossings
SINC_LPF_FRAC      = 0.95    # cutoff as a fraction of the output Nyquist
# 128 makes 8-bit full scale (+/-128) land exactly on the decoder's predictor
# range (ENCODE_CLAMP_LO/HI), so nothing is given away and nothing clips.
ENCODE_GAIN        = 128
# The hardware predictor saturates here (SoundBox_ADPCMUpdate's clamp).
ENCODE_CLAMP_LO    = -0x4000
ENCODE_CLAMP_HI    = 0x3fff
# Every sound MUST start on a 256-word boundary: ADPCM_SAL holds start>>8. A word
# is always 4 samples (16 bits / 4-bit ADPCM) regardless of rate, so at 8 kHz one
# 256-word block is exactly 128 ms and a sound costs ceil(ms/128) blocks.
ALIGN_WORDS  = 256
ALIGN_BYTES  = ALIGN_WORDS * 2
# No duration cap: Wolf3D's 46 digi sounds total 55.6 s, which encodes (with
# block padding) to ~232 KB -- inside the 248 KB budget above with room to spare.
# doom-pcfx needed a cap because its sound set did not fit; this one does, and
# clipping the long boss taunts to make headroom we do not need would be a
# gratuitous loss. Overflow is still a build error, twice over: this generator
# refuses to emit a bank past BANK_BUDGET_BYTES, and platform/wolf_sound.c
# carries a compile-time assert on the same inequality.

STEP_SIZES = [
    16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50,
    55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157,
    173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449,
    494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552,
]
STEP_DELTAS = [-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8]

# Wolf's digi sounds are stored at this rate (id_sd.c's ORIGSAMPLERATE).
SRC_RATE = 7042

# ---------------------------------------------------------------------------
# Digi index -> 3DO Sound*.aiff, identified by ear against ../AUDIO_MAPPING.md
# (soundnames -> digi index comes from wolfdigimap[] in src/wl_main.c).
#
# Several DOS lines have no distinct 3DO sample -- the 3DO release itself
# reused one recording for multiple guard barks/sightings ("Achtung!",
# "Halt!" and two more unnamed variants covering Spion/Mutti/Nein-so-was/
# Kein/etc.), so those all point at the same handful of files. Extra death-
# scream variants (DEATHSCREAM4..9) and the three boss-only death/sighting
# pairs with no 3DO-identified line of their own round-robin across the
# nearest equivalent (pain/bodyfall/death, sighting-bark) for variety rather
# than repeating one file six times running.
DIGI_TO_3DO = {
    0:  8,   # HALTSND               -> SND_ESEE2      "Halt!"
    1:  5,   # DOGBARKSND            -> SND_DOGBARK
    # 2 (CLOSEDOORSND) deliberately NOT mapped: the 3DO set only has one door
    # recording (Sound4, "sliding door opening"), but VSWAP.WL6 already has
    # its own distinct closing-door digi sample at this index -- falling
    # through to the VSWAP source below is strictly better than flattening
    # open and close onto the same 3DO clip.
    3:  4,   # OPENDOORSND           -> SND_OPENDOOR
    4:  16,  # ATKMACHINEGUNSND      -> SND_MGUN
    5:  15,  # ATKPISTOLSND          -> SND_GUNSHT
    6:  17,  # ATKGATLINGSND         -> SND_CHAIN
    7:  7,   # SCHUTZADSND           -> SND_ESEE        "Achtung!"
    8:  22,  # GUTENTAGSND           -> SND_GUTEN       "Guten Tag!"
    9:  34,  # MUTTISND              -> SND_ESEE3
    10: 32,  # BOSSFIRESND           -> SND_BIGGUN
    11: 16,  # SSFIRESND             -> SND_MGUN        (SS carries the same weapon)
    12: 9,   # DEATHSCREAM1SND       -> SND_EDIE
    13: 10,  # DEATHSCREAM2/3SND     -> SND_EDIE2
    14: 27,  # TAKEDAMAGESND         -> SND_OUCH1
    15: 20,  # PUSHWALLSND           -> SND_PWALL
    16: 6,   # DOGDEATHSND           -> SND_DOGDIE
    17: 12,  # AHHHGSND              -> SND_PAIN
    18: 35,  # DIESND                -> SND_ESEE4
    19: 7,   # EVASND                -> SND_ESEE        (reuse)
    20: 24,  # LEBENSND              -> SND_HEAL        ("Leben!" = health call-out)
    21: 15,  # NAZIFIRESND           -> SND_GUNSHT
    22: 24,  # SLURPIESND            -> SND_HEAL        (food/drink pickup slurp)
    23: 34,  # TOT_HUNDSND           -> SND_ESEE3        (reuse)
    24: 7,   # MEINGOTTSND           -> SND_ESEE        (reuse)
    25: 39,  # SCHABBSHASND          -> SND_SHITHEAD    (Dr. Schabbs sighting)
    26: 38,  # HITLERHASND           -> SND_HITLERSEE   (Hitler sighting)
    27: 35,  # SPIONSND              -> SND_ESEE4        (reuse, "Spion!")
    28: 8,   # NEINSOVASSND          -> SND_ESEE2        (reuse)
    29: 5,   # DOGATTACKSND          -> SND_DOGBARK      (attack/bite bark)
    30: 1,   # LEVELDONESND          -> SND_THROWSWITCH  (end-level/elevator switch)
    31: 42,  # MECHSTEPSND           -> SND_MECHSTEP
    32: 26,  # YEAHSND               -> SND_EXTRA       "All right!"
    33: 23,  # SCHEISTSND            -> SND_SHIT        "Scheiße!"
    34: 11,  # DEATHSCREAM4SND       -> SND_BODYFALL     (variant)
    35: 12,  # DEATHSCREAM5SND       -> SND_PAIN         (variant)
    36: 10,  # DONNERSND             -> SND_EDIE2        (ep4 boss die)
    37: 34,  # EINESND               -> SND_ESEE3        (ep4 boss sighting)
    38: 35,  # ERLAUBENSND           -> SND_ESEE4        (ep6 boss sighting)
    39: 9,   # DEATHSCREAM6SND       -> SND_EDIE         (variant)
    40: 10,  # DEATHSCREAM7SND       -> SND_EDIE2        (variant)
    41: 11,  # DEATHSCREAM8SND       -> SND_BODYFALL     (variant)
    42: 12,  # DEATHSCREAM9SND       -> SND_PAIN         (variant)
    43: 7,   # KEINSND               -> SND_ESEE         (ep5 boss sighting)
    44: 9,   # MEINSND               -> SND_EDIE         (ep6 boss die)
    45: 10,  # ROSESND               -> SND_EDIE2        (ep5 boss die)
}


def clamp(v, lo, hi):
    return lo if v < lo else hi if v > hi else v


# ---------------------------------------------------------------------------
# Minimal AIFF reader: FORM/AIFF with COMM (channels, frames, bits, 80-bit
# extended sample rate) and SSND (offset, blocksize, raw big-endian PCM).
# The 3DO Sound*.aiff files are mono 16-bit; other configurations aren't
# needed here and raise rather than silently mis-decode.
# ---------------------------------------------------------------------------

def _read_ext80(b):
    """80-bit IEEE extended-precision float, as AIFF's COMM sampleRate field."""
    hi = struct.unpack('>H', b[0:2])[0]
    sign = hi >> 15
    exp = hi & 0x7FFF
    mant = int.from_bytes(b[2:10], 'big')
    if exp == 0 and mant == 0:
        return 0.0
    val = (mant / (2 ** 63)) * (2.0 ** (exp - 16383))
    return -val if sign else val


def aiff_pcm16(path):
    """Return (list of signed 16-bit samples, sample_rate) for a mono AIFF."""
    with open(path, 'rb') as f:
        data = f.read()
    if data[0:4] != b'FORM' or data[8:12] != b'AIFF':
        raise ValueError(f'{path}: not an AIFF/FORM file')
    pos = 12
    channels = bits = rate = None
    ssnd = None
    while pos + 8 <= len(data):
        cid = data[pos:pos + 4]
        csize = struct.unpack_from('>I', data, pos + 4)[0]
        body = pos + 8
        if cid == b'COMM':
            channels, _nframes, bits = struct.unpack_from('>hIh', data, body)
            rate = _read_ext80(data[body + 8:body + 18])
        elif cid == b'SSND':
            off, _blk = struct.unpack_from('>II', data, body)
            ssnd = data[body + 8 + off: body + csize]
        pos = body + csize + (csize & 1)
    if channels is None or ssnd is None:
        raise ValueError(f'{path}: missing COMM/SSND chunk')
    if channels != 1 or bits != 16:
        raise ValueError(f'{path}: expected mono 16-bit, got {channels}ch/{bits}bit')
    import array
    samples = array.array('h')
    samples.frombytes(ssnd[: len(ssnd) - (len(ssnd) % 2)])
    if sys.byteorder == 'little':
        samples.byteswap()   # AIFF PCM is big-endian
    return samples, rate


def _sinc(x):
    if x == 0.0:
        return 1.0
    z = pi * x
    return sin(z) / z


def _sinc_kernels(src_rate):
    """Windowed-sinc polyphase kernels for src_rate -> DST_RATE conversion.

    Cutoff sits below whichever Nyquist is lower, so on a decimation nothing
    folds back into the band; on an interpolation (our case) it is simply a
    clean reconstruction filter. Output phases repeat every `period` samples,
    so only that many kernels exist -- precompute them once."""
    ratio = DST_RATE / src_rate
    fc = 0.5 * min(1.0, ratio) * SINC_LPF_FRAC      # cycles per input sample
    half = int(ceil(SINC_LOBES / (2.0 * fc)))
    step = src_rate / DST_RATE
    period = DST_RATE // gcd(int(src_rate), int(DST_RATE))
    kernels = []
    for p in range(period):
        frac = (p * step) % 1.0
        k = []
        for t in range(-half, half + 1):
            d = t - frac
            # Blackman window over the kernel support
            u = (d + half) / (2.0 * half)
            w = 0.42 - 0.5 * cos(2.0 * pi * u) + 0.08 * cos(4.0 * pi * u)
            k.append(2.0 * fc * _sinc(2.0 * fc * d) * w)
        tot = sum(k)
        kernels.append([v / tot for v in k] if tot else k)
    return kernels, half, step


def resample_u8(pcm, src_rate, kernel_cache):
    """Resample 8-bit unsigned PCM to DST_RATE, returning signed samples scaled
    into the ADPCM predictor's range."""
    if not pcm:
        return []
    n_in = len(pcm)
    if not ANTIALIAS_RESAMPLE:
        out_len = max(1, round(n_in * DST_RATE / src_rate))
        out = []
        for i in range(out_len):
            pos = i * src_rate
            ip = pos // DST_RATE
            frac = pos % DST_RATE
            if ip >= n_in - 1:
                s = pcm[-1]
            else:
                a, b = pcm[ip], pcm[ip + 1]
                s = (a * (DST_RATE - frac) + b * frac + DST_RATE // 2) // DST_RATE
            out.append(clamp((int(s) - 128) * ENCODE_GAIN,
                             ENCODE_CLAMP_LO, ENCODE_CLAMP_HI))
        out.extend([0] * (DST_RATE // 100))
        return out

    if src_rate not in kernel_cache:
        kernel_cache[src_rate] = _sinc_kernels(src_rate)
    kernels, half, step = kernel_cache[src_rate]
    period = len(kernels)
    out_len = max(1, round(n_in * DST_RATE / src_rate))
    out = []
    for i in range(out_len):
        base = int(i * step)
        ker = kernels[i % period]
        acc = 0.0
        for j, w in enumerate(ker):
            idx = base + j - half
            if idx < 0:
                idx = 0
            elif idx >= n_in:
                idx = n_in - 1
            acc += (pcm[idx] - 128) * w
        out.append(clamp(int(round(acc * ENCODE_GAIN)),
                         ENCODE_CLAMP_LO, ENCODE_CLAMP_HI))
    out.extend([0] * (DST_RATE // 100))   # short silence tail (signed 0 == silence)
    return out


def resample_s16(pcm, src_rate, kernel_cache):
    """Resample signed 16-bit PCM to DST_RATE, scaled into the ADPCM
    predictor's range. Same windowed-sinc machinery as resample_u8; the only
    difference is the source is already signed and centered (no -128 bias),
    so it is rescaled by ENCODE_GAIN/256 -- the 3DO AIFFs measure as 8-bit
    material stored in a 16-bit container (low byte always zero), so this
    lands on the exact same effective resolution resample_u8 gets from
    VSWAP's genuine 8-bit sounds. """
    if not pcm:
        return []
    n_in = len(pcm)
    scale = ENCODE_GAIN / 256.0
    if src_rate not in kernel_cache:
        kernel_cache[src_rate] = _sinc_kernels(src_rate)
    kernels, half, step = kernel_cache[src_rate]
    period = len(kernels)
    out_len = max(1, round(n_in * DST_RATE / src_rate))
    out = []
    for i in range(out_len):
        base = int(i * step)
        ker = kernels[i % period]
        acc = 0.0
        for j, w in enumerate(ker):
            idx = base + j - half
            if idx < 0:
                idx = 0
            elif idx >= n_in:
                idx = n_in - 1
            acc += pcm[idx] * w
        out.append(clamp(int(round(acc * scale)), ENCODE_CLAMP_LO, ENCODE_CLAMP_HI))
    out.extend([0] * (DST_RATE // 100))
    return out


# Per-(step index, nibble) predictor delta, bit-exact with pcfxemu
# (SoundBox_ADPCMUpdate, EmulateBuggyCodec=false) for the rate/interp mode
# platform/wolf_sound.c programs:
#
#     delta = StepSizes[idx] * ((nib & 7) + 1)
#     delta >>= ADPCM_RATE_FIELD          # linear interpolation is ON
#     if nib & 8: delta = -delta
#     repeat (1 << ADPCM_RATE_FIELD) times: pred = clamp(pred + delta)
#
# The shift and the repeated add do NOT cancel: the shift truncates first, so
# the predictor moves ((step*(mag+1)) >> f) << f, not step*(mag+1). The repeated
# clamped add collapses to a single clamp of the total, because delta is
# constant across the repeats and clamping is monotone -- once the predictor
# saturates, every further add in the same direction leaves it saturated. So one
# clamp of `pred + delta*(1<<f)` is identical to f clamped sub-steps, and the
# whole decoder step is a table lookup plus one add.
_STEP_DELTA = [[0] * 16 for _ in range(49)]
for _i, _s in enumerate(STEP_SIZES):
    for _n in range(16):
        _d = (_s * ((_n & 7) + 1)) >> ADPCM_RATE_FIELD
        if _n & 8:
            _d = -_d
        _STEP_DELTA[_i][_n] = _d << ADPCM_RATE_FIELD
_NEXT_IDX = [[clamp(_i + STEP_DELTAS[_n], 0, 48) for _n in range(16)]
             for _i in range(49)]


def encode_adpcm(samples):
    pred = idx = 0
    nibbles = []
    lo, hi = ENCODE_CLAMP_LO, ENCODE_CLAMP_HI
    for target in samples:
        best_err = 1 << 62
        best_nib, best_pred = 0, pred
        if DECODER_EXACT:
            deltas = _STEP_DELTA[idx]
            for nib in range(16):
                cand = pred + deltas[nib]
                if cand < lo:
                    cand = lo
                elif cand > hi:
                    cand = hi
                err = (target - cand) ** 2
                if err < best_err:
                    best_err, best_nib, best_pred = err, nib, cand
        else:
            step = STEP_SIZES[idx]
            for mag in range(8):
                delta = step * (mag + 1)
                for sign in (0, 8):
                    cand = clamp(pred - delta if sign else pred + delta, lo, hi)
                    err = (target - cand) ** 2
                    if err < best_err:
                        best_err, best_nib, best_pred = err, mag | sign, cand
        nibbles.append(best_nib)
        pred = best_pred
        idx = _NEXT_IDX[idx][best_nib]
    while len(nibbles) % 4:
        nibbles.append(0)
    out = bytearray()
    for i in range(0, len(nibbles), 4):
        hw = (nibbles[i] & 15) | ((nibbles[i+1] & 15) << 4) \
           | ((nibbles[i+2] & 15) << 8) | ((nibbles[i+3] & 15) << 12)
        out += struct.pack('<H', hw)
    return bytes(out)


def read_digi_sounds(vswap_path):
    """Return [bytes] of 8-bit unsigned PCM, one per digi sound, in DigiMap order.

    The last VSWAP chunk is the sound info page: (u16 startpage, u16 length) per
    sound, where startpage indexes the sound chunks (chunk sound_start + page)
    and length is in bytes, spanning as many consecutive 4096-byte pages as it
    takes. This mirrors SD_PrepareSound/SD_PlayDigitized's page walk in
    Wolf4SDL's id_sd.c."""
    vs = wf.VSwap(vswap_path)
    info = vs.chunks[-1]
    sounds = []
    for i in range(len(info) // 4):
        startpage, length = struct.unpack_from('<HH', info, i * 4)
        if length == 0:
            sounds.append(b'')
            continue
        buf = bytearray()
        page = startpage
        while len(buf) < length:
            idx = vs.sound_start + page
            if idx >= vs.chunks_in_file - 1:      # -1: the info chunk itself
                break
            buf += vs.chunks[idx]
            page += 1
        sounds.append(bytes(buf[:length]))
    # The info page is padded out to a whole chunk, so its tail is a run of
    # all-zero (startpage 0, length 0) entries; drop them so NumDigi matches
    # what the engine's own SD_SetupDigi would compute from real content.
    while sounds and not sounds[-1]:
        sounds.pop()
    return sounds


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--wl6dir', required=True)
    ap.add_argument('--out-h', required=True)
    ap.add_argument('--out-bin', required=True)
    a = ap.parse_args()

    sounds = read_digi_sounds(os.path.join(a.wl6dir, 'VSWAP.WL6'))
    snddir = os.path.join(a.wl6dir, 'Sound')

    bank = bytearray()
    metas = []          # (start_word, word_count)
    names = []          # comment label per entry, VSWAP indices get '' (see below)
    n_encoded = 0
    n_3do = 0
    kernel_cache = {}
    do_cache = {}       # 3DO Sound number -> (start_word, word_count), for reuse

    def place_3do(which_3do):
        """Encode Sound{which_3do}.aiff if not already in the bank, and
        return its (start_word, word_count) -- shared across every digi
        index that reuses the same 3DO clip (several do, both among the
        original 46 and the pickup/treasure extras below), so a repeated
        clip costs KRAM once, not once per index."""
        cached = do_cache.get(which_3do)
        if cached is not None:
            return cached
        aiff_path = os.path.join(snddir, f'Sound{which_3do}.aiff')
        src_samples, src_rate = aiff_pcm16(aiff_path)
        adpcm = encode_adpcm(resample_s16(src_samples, src_rate, kernel_cache))
        while len(bank) % ALIGN_BYTES:
            bank.append(0)
        if len(bank) + len(adpcm) > BANK_BUDGET_BYTES:
            sys.exit('gen_wolf_sfx: bank overflows KRAM page 1 budget '
                     f'({BANK_BUDGET_BYTES} bytes) placing Sound{which_3do}.aiff; '
                     'lower KRAM_BASE or reintroduce a per-sound duration cap')
        meta = (len(bank) // 2, len(adpcm) // 2)
        bank.extend(adpcm)
        do_cache[which_3do] = meta
        return meta

    for i, pcm in enumerate(sounds):
        which_3do = DIGI_TO_3DO.get(i)
        if which_3do is not None:
            metas.append(place_3do(which_3do))
            names.append('')
            n_3do += 1
            n_encoded += 1
            continue
        if not pcm:
            metas.append((0, 0))
            names.append('')
            continue
        adpcm = encode_adpcm(resample_u8(pcm, SRC_RATE, kernel_cache))
        while len(bank) % ALIGN_BYTES:
            bank.append(0)
        if len(bank) + len(adpcm) > BANK_BUDGET_BYTES:
            sys.exit('gen_wolf_sfx: bank overflows KRAM page 1 budget '
                     f'({BANK_BUDGET_BYTES} bytes) at sound {i}; lower KRAM_BASE '
                     'or reintroduce a per-sound duration cap')
        metas.append((len(bank) // 2, len(adpcm) // 2))
        names.append('')
        bank += adpcm
        n_encoded += 1

    # ---- extras: soundnames with NO VSWAP digi sample at all ---------------
    # The DOS shareware digi set never digitized these -- see wolfdigimap[]
    # in src/wl_main.c, which simply has no entry for them, so DigiMap[]
    # stayed -1 and every SD_PlaySound call for them was always silent, on
    # DOS and on this port alike. The 3DO release DID digitize all of them,
    # so they get NEW digi indices here, appended after the 46 VSWAP-native
    # ones (45 is the last VSWAP index -- see WOLF_SFX_COUNT below).
    # src/wl_main.c's wolfdigimap[] must list the same soundname/index pairs
    # in the same order for DigiMap[] to line up; keep the two in sync by
    # hand (there is no shared source of truth).
    #
    # Two groups:
    #  - pickups/treasure (GetBonus in wl_agent.c): keys, ammo, weapons,
    #    health, treasure, extra life.
    #  - combat/world sounds that turned out to have an exact 3DO match
    #    sitting unused: the knife swing, flamethrower/rocket-enemy attacks
    #    and their impact, the player's own death, and trying a locked door
    #    without the key.
    #
    # HITWALLSND (SND_HITWALL) deliberately excluded: ClipMove() calls it
    # every tic the player is pressed against a wall, not once per bump, so
    # wiring it up turned "silent" into a continuous looping "oof" for as
    # long as the player holds a direction into a wall -- worse than the
    # silence it replaced. Revisit with tic-based retrigger throttling in
    # id_sd.c/wl_agent.c if this is wanted later; until then leave it
    # unmapped like the original DOS digi set did.
    EXTRA_DIGI_3DO = [
        ('GETKEYSND',       2),    # SND_GETKEY      key pickup
        ('GETAMMOSND',      13),   # SND_GETAMMO     ammo/clip pickup
        ('GETMACHINESND',   25),   # SND_THUMBSUP    machine-gun pickup
        ('GETGATLINGSND',   25),   # SND_THUMBSUP    chaingun pickup (reuse)
        ('HEALTH1SND',      24),   # SND_HEAL        food/dog-food pickup
        ('HEALTH2SND',      24),   # SND_HEAL        first-aid kit pickup (reuse)
        ('BONUS1SND',       3),    # SND_BONUS       treasure: cross
        ('BONUS2SND',       3),    # SND_BONUS       treasure: chalice (reuse)
        ('BONUS3SND',       3),    # SND_BONUS       treasure: bible (reuse)
        ('BONUS4SND',       3),    # SND_BONUS       treasure: crown (reuse)
        ('BONUS1UPSND',     26),   # SND_EXTRA       full-heal + extra life
        ('ATKKNIFESND',     14),   # SND_KNIFE       knife swing
        ('FLAMETHROWERSND', 18),   # SND_FTHROW      flame trooper attack
        ('MISSILEFIRESND',  19),   # SND_ROCKET      rocket/needle enemy fire
        ('MISSILEHITSND',   40),   # SND_BOOM        rocket/needle impact
        ('PLAYERDEATHSND',  29),   # SND_PDIE        player death
        ('NOWAYSND',        41),   # SND_LOCKEDDOOR  locked door, no key
    ]
    extra_base = len(metas)
    for name, which_3do in EXTRA_DIGI_3DO:
        metas.append(place_3do(which_3do))
        names.append(name)
        n_3do += 1
        n_encoded += 1

    with open(a.out_h, 'w') as f:
        f.write('/* Generated by tools/gen_wolf_sfx.py -- do not edit. */\n')
        f.write('#ifndef WOLF_SFX_H\n#define WOLF_SFX_H\n\n')
        f.write(f'#define WOLF_SFX_KRAM_BASE_WORD 0x{KRAM_BASE:X}u\n')
        f.write(f'#define WOLF_SFX_COUNT {len(metas)}u\n')
        f.write(f'#define WOLF_SFX_BANK_BYTES {len(bank)}u\n')
        f.write(f'#define WOLF_SFX_RATE {DST_RATE}\n\n')
        f.write(f'/* Indices 0..{extra_base - 1} are VSWAP-native digi sounds (DigiMap[]\n'
                f' * order, see wolfdigimap[] in src/wl_main.c). Indices {extra_base}..'
                f'{len(metas) - 1} are\n'
                ' * pickup/treasure extras with no VSWAP equivalent -- also listed in\n'
                ' * wolfdigimap[], same order as EXTRA_DIGI_3DO above. */\n')
        f.write('/* start_word is relative to WOLF_SFX_KRAM_BASE_WORD; a\n'
                ' * word_count of 0 means "no such sound" (the info page had a\n'
                ' * zero-length entry). Indexed by DIGI index, i.e. by the value\n'
                ' * DigiMap[] holds -- see SD_PlayDigitized in src/id_sd.c. */\n')
        f.write('typedef struct { unsigned int start_word, word_count; } wolf_sfx_meta_t;\n\n')
        f.write('static const wolf_sfx_meta_t wolf_sfx_meta[WOLF_SFX_COUNT] = {\n')
        for i, ((sw, wc), name) in enumerate(zip(metas, names)):
            label = f'{i} {name}'.rstrip() if name else str(i)
            f.write(f'  {{ {sw}u, {wc}u }},  /* {label} */\n')
        f.write('};\n\n#endif\n')

    with open(a.out_bin, 'wb') as f:
        f.write(bank)

    print(f'SFX: {n_encoded}/{len(metas)} digi sounds encoded '
          f'({n_3do} from 3DO Sound*.aiff, {n_encoded - n_3do} from VSWAP.WL6), '
          f'{len(EXTRA_DIGI_3DO)} pickup/treasure extras at index {extra_base}+, '
          f'bank {len(bank)} bytes ({len(bank)//1024} KB, '
          f'{100*len(bank)//BANK_BUDGET_BYTES}% of budget) -> {a.out_h} + {a.out_bin}')


if __name__ == '__main__':
    main()
