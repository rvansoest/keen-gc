/* GameCube sound backend for Omnispeak.
 *
 * Omnispeak drives the AdLib/PC-speaker "hardware" through a 140 Hz (PC speaker) or 560 Hz (AdLib)
 * timer interrupt (SDL_t0Service) and register writes (alOut). Here:
 *  - an audio thread plays the part of the interrupt: for every timer part it runs the engine's
 *    timer service, then renders the OPL2 (DBOPL emulator) samples of that part;
 *  - the samples go into 1152-frame chunks (a multiple of AESND's 288-frame stream block, see
 *    hifi-gc/NOTES.md) that an AESND voice plays at 48 kHz;
 *  - because the engine's tick counter is incremented by that timer service, the game clock follows
 *    the audio clock, exactly like with the SDL backend.
 * Until the audio thread runs (or if audio cannot start) a wall-clock fallback keeps the game going.
 */
#include <gccore.h>
#include <aesndlib.h>
#include <ogc/lwp_watchdog.h>
#include <ogc/mutex.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "id_cfg.h"
#include "id_sd.h"
#include "ck_cross.h"

#include "opl/dbopl.h"

#define PC_PIT_RATE 1193182
#define OUT_RATE 48000
#define CHUNK_FRAMES 1152 /* must be a multiple of 288 (AESND stream block) */
#define NCHUNK 6	  /* queue: ~140 ms */
#define PREBUFFER 3
#define AUDIO_THREAD_PRIO 90 /* above the main thread, so audio keeps running during SD reads and vsync waits */

void SDL_t0Service(void);

/* ---------- game clock ---------- */

static volatile int audio_active;

/* Wall-clock fallback for the 70 Hz tick count (used while no audio thread runs). The engine
 * also sets the count itself (demo playback, slow-down below 14 fps): treat that as an offset. */
void GC_UpdateTimeCount(void)
{
	if (audio_active)
		return;
	static uint32_t last_set;
	static int32_t offset;
	uint64_t ticks = gettime();
	uint32_t clock70 = (uint32_t)(ticks * 70 / (TB_TIMER_CLOCK * 1000ULL));
	offset += (int32_t)(SD_GetTimeCount() - last_set);
	last_set = clock70 + offset;
	SD_SetTimeCount(last_set);
}

/* ---------- OPL2 emulation (DBOPL) ---------- */

static Chip oplChip;
static bool PC_speaker_on;
static int16_t beep_sample;
static uint32_t beep_half_cycle, beep_half_cycle_bound;

static void opl_init(void)
{
	DBOPL_InitTables();
	Chip__Chip(&oplChip);
	Chip__Setup(&oplChip, OUT_RATE);
}

/* Renders `length` stereo frames (s16, L/R identical for OPL2). */
static void opl_render(int16_t *stream, int length)
{
	Bit32s buffer[512 * 2];
	while (length)
	{
		int n = length > 512 ? 512 : length;
		if (oplChip.opl3Active)
		{
			Chip__GenerateBlock3(&oplChip, n, buffer);
			for (int i = 0; i < n * 2; ++i)
			{
				int32_t s = buffer[i];
				stream[i] = s > 16383 ? 16383 : (s < -16384 ? -16384 : s);
			}
		}
		else
		{
			Chip__GenerateBlock2(&oplChip, n, buffer);
			for (int i = 0; i < n; ++i)
			{
				int32_t s = 2 * buffer[i];
				s = s > 16383 ? 16383 : (s < -16384 ? -16384 : s);
				stream[i * 2] = stream[i * 2 + 1] = (int16_t)s;
			}
		}
		stream += n * 2;
		length -= n;
	}
}

static void pcspeaker_mix(int16_t *stream, int length)
{
	for (int i = 0; i < length; ++i)
	{
		stream[0] = (stream[0] + beep_sample) / 2;
		stream[1] = (stream[1] + beep_sample) / 2;
		stream += 2;
		beep_half_cycle += 2 * PC_PIT_RATE;
		if (beep_half_cycle >= beep_half_cycle_bound)
		{
			beep_half_cycle %= beep_half_cycle_bound;
			beep_sample = 24575 - beep_sample;
		}
	}
}

/* ---------- locking ---------- */

static mutex_t sd_mutex;
static bool sd_locked_flag;

static void SD_GC_Lock(void)
{
	if (audio_active)
		LWP_MutexLock(sd_mutex);
	sd_locked_flag = true;
}

static void SD_GC_Unlock(void)
{
	sd_locked_flag = false;
	if (audio_active)
		LWP_MutexUnlock(sd_mutex);
}

/* ---------- timer parts ---------- */

/* divisor * OUT_RATE is at most 65536 * 48000 < 2^32, so one 32-bit word: reads and writes are atomic */
static volatile uint32_t scaled_samples_per_part_times_rate = 8514U * OUT_RATE;
static uint32_t part_num, samples_in_part, sample_in_part;

static void SD_GC_SetTimer0(int16_t divisor)
{
	/* Called with the engine's lock held (or before the audio thread starts). */
	/* A PIT divisor of 0 means 65536 (18.2 Hz); 0 samples per part would make the audio thread spin forever. */
	uint32_t div = divisor ? (uint16_t)divisor : 65536U;
	scaled_samples_per_part_times_rate = div * OUT_RATE;
	samples_in_part = scaled_samples_per_part_times_rate / PC_PIT_RATE;
}

static void next_part(void)
{
	sample_in_part = 0;
	if (++part_num == PC_PIT_RATE)
		part_num = 0;
	uint64_t scaled = scaled_samples_per_part_times_rate; /* one read: the main thread may change it meanwhile */
	samples_in_part = (uint32_t)(((uint64_t)part_num + 1) * scaled / PC_PIT_RATE - (uint64_t)part_num * scaled / PC_PIT_RATE);
}

/* ---------- AESND stream ---------- */

static s16 chunk[NCHUNK][CHUNK_FRAMES * 2] ATTRIBUTE_ALIGN(32);
static s16 silence[CHUNK_FRAMES * 2] ATTRIBUTE_ALIGN(32);

/* Single-producer/single-consumer rings without OS calls (the AESND callback runs in an interrupt). */
typedef struct
{
	void *slot[16];
	volatile unsigned head, tail;
} ring_t;
static ring_t freer, fullr;
static int ring_put(ring_t *r, void *p)
{
	unsigned h = r->head;
	if (h - r->tail >= 16)
		return 0;
	r->slot[h & 15] = p;
	__asm__ volatile("sync" ::: "memory");
	r->head = h + 1;
	return 1;
}
static int ring_get(ring_t *r, void **p)
{
	unsigned t = r->tail;
	if (t == r->head)
		return 0;
	__asm__ volatile("" ::: "memory"); /* do not load the slot before the head check */
	*p = r->slot[t & 15];
	__asm__ volatile("sync" ::: "memory");
	r->tail = t + 1;
	return 1;
}

static AESNDPB *voice;
static const void *prev_chunk;
static volatile int audio_run;
static lwp_t audio_thread;
static int thread_valid;

static void voice_callback(AESNDPB *pb, u32 state)
{
	if (state != VOICE_STATE_STREAM)
		return;
	void *c = NULL;
	if (!ring_get(&fullr, &c))
		c = silence; /* underrun: play silence instead of repeating the last block */
	AESND_SetVoiceFormat(pb, VOICE_STEREO16);
	AESND_SetVoiceFrequency(pb, OUT_RATE);
	AESND_SetVoiceVolume(pb, 256, 256);
	AESND_SetVoiceBuffer(pb, c, CHUNK_FRAMES * 4);
	if (prev_chunk && prev_chunk != silence)
		ring_put(&freer, (void *)prev_chunk);
	prev_chunk = c;
}

static void *audio_main(void *arg)
{
	(void)arg;
	int16_t *cur = NULL;
	int fill = 0, started = 0, queued = 0;
	while (audio_run)
	{
		if (!cur && !ring_get(&freer, (void **)&cur))
		{
			usleep(2000);
			continue;
		}
		/* Fill the chunk part by part: timer service first, then that part's samples. */
		while (fill < CHUNK_FRAMES)
		{
			if (sample_in_part == 0)
			{
				LWP_MutexLock(sd_mutex);
				SDL_t0Service();
				LWP_MutexUnlock(sd_mutex);
				if (samples_in_part == 0)
					next_part();
			}
			int n = samples_in_part - sample_in_part;
			if (n > CHUNK_FRAMES - fill)
				n = CHUNK_FRAMES - fill;
			if (n > 0)
			{
				LWP_MutexLock(sd_mutex);
				opl_render(cur + fill * 2, n);
				if (PC_speaker_on)
					pcspeaker_mix(cur + fill * 2, n);
				LWP_MutexUnlock(sd_mutex);
				fill += n;
				sample_in_part += n;
			}
			if (sample_in_part >= samples_in_part)
				next_part();
		}
		DCFlushRange(cur, CHUNK_FRAMES * 4);
		ring_put(&fullr, cur);
		cur = NULL;
		fill = 0;
		if (!started && ++queued >= PREBUFFER)
		{
			started = 1;
			AESND_SetVoiceStop(voice, false);
		}
	}
	return NULL;
}

static void SD_GC_Startup(void)
{
	opl_init();
	SD_GC_SetTimer0(8514);
	memset(silence, 0, sizeof silence);
	DCFlushRange(silence, sizeof silence); /* the AESND DMA reads it straight from RAM */
	LWP_MutexInit(&sd_mutex, true); /* recursive: timer service paths may take the engine lock again */
	for (int i = 0; i < NCHUNK; ++i)
		ring_put(&freer, chunk[i]);

	AESND_Init();
	voice = AESND_AllocateVoice(voice_callback);
	if (!voice)
	{
		CK_Cross_LogMessage(CK_LOG_MSG_WARNING, "SD_GC_Startup: no AESND voice, running silent\n");
		return;
	}
	AESND_SetVoiceStream(voice, true);
	audio_run = 1;
	audio_active = 1;
	if (LWP_CreateThread(&audio_thread, audio_main, NULL, NULL, 32 * 1024, AUDIO_THREAD_PRIO))
	{
		audio_run = audio_active = 0;
		CK_Cross_LogMessage(CK_LOG_MSG_WARNING, "SD_GC_Startup: cannot start the audio thread, running silent\n");
		return;
	}
	thread_valid = 1;
}

static void SD_GC_Shutdown(void)
{
	if (thread_valid)
	{
		audio_run = 0;
		AESND_SetVoiceStop(voice, true);
		void *r;
		LWP_JoinThread(audio_thread, &r);
		thread_valid = 0;
		audio_active = 0;
	}
}

static void SD_GC_alOut(uint8_t reg, uint8_t val)
{
	/* Called under the engine's lock (or from the timer service, which holds sd_mutex). */
	Chip__WriteReg(&oplChip, reg, val);
}

static void SD_GC_PCSpkOn(bool on, int freq)
{
	if (freq <= 0)
		on = false; /* a bound of 0 would make pcspeaker_mix() divide by zero */
	beep_sample = 0;
	beep_half_cycle = 0;
	if (freq > 0)
		beep_half_cycle_bound = OUT_RATE * (uint32_t)freq;
	PC_speaker_on = on;
}

/* Wait for the next 70 Hz tick in real time. */
static void SD_GC_WaitTick(void)
{
	if (audio_active)
	{
		/* The audio thread's timer service increments the tick count. */
		uint32_t start = SD_GetTimeCount();
		for (int i = 0; i < 100 && SD_GetTimeCount() == start; ++i)
			usleep(500);
		return;
	}
	GC_UpdateTimeCount();
	uint32_t start = SD_GetTimeCount();
	do
	{
		usleep(500);
		GC_UpdateTimeCount();
	} while (SD_GetTimeCount() == start);
	/* No audio thread: still advance the engine's sound state machine ("wait for the sound to finish"),
	 * at 140 Hz, without letting it move the game clock. */
	for (int i = 0; i < 2; ++i)
	{
		uint32_t now = SD_GetTimeCount();
		SDL_t0Service();
		SD_SetTimeCount(now);
	}
}

static unsigned int SD_GC_Detect(void) { return SD_CARD_PC_SPEAKER | SD_CARD_OPL2; }
static void SD_GC_SetOPL3(bool on) { (void)on; }

SD_Backend sd_gc_backend = {
	.startup = SD_GC_Startup,
	.shutdown = SD_GC_Shutdown,
	.lock = SD_GC_Lock,
	.unlock = SD_GC_Unlock,
	.alOut = SD_GC_alOut,
	.pcSpkOn = SD_GC_PCSpkOn,
	.setTimer0 = SD_GC_SetTimer0,
	.waitTick = SD_GC_WaitTick,
	.detect = SD_GC_Detect,
	.setOPL3 = SD_GC_SetOPL3,
};

SD_Backend *SD_Impl_GetBackend()
{
	return &sd_gc_backend;
}
