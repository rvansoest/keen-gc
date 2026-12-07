/* Debug heap guard (build with DEBUG_HEAP=1): every allocation gets a header and a trailing
 * red zone; dbg_heap_check() walks all live blocks and reports the first corrupted one.
 * Linked in through -Wl,--wrap=malloc,free,calloc,realloc. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#define RZ 32
#define MAGIC 0xA5A5A5A5u

typedef struct hdr
{
	struct hdr *prev, *next;
	uint32_t size, caller, magic, pad[3];
} hdr; /* 32 bytes: keeps 32-byte alignment of the payload */

extern void *__real_malloc(size_t);
extern void __real_free(void *);
static hdr *head;
/* Registry kept outside the heap so it survives header damage. */
#define REG_MAX 16384
static hdr *reg[REG_MAX];
static int reg_free[REG_MAX], reg_nfree = -1;
static int reg_top;

static int reg_add(hdr *h)
{
	if (reg_nfree < 0)
		reg_nfree = 0;
	int i = reg_nfree ? reg_free[--reg_nfree] : (reg_top < REG_MAX ? reg_top++ : -1);
	if (i >= 0)
		reg[i] = h;
	return i;
}


static void *do_malloc(size_t n, uint32_t caller)
{
	uint8_t *p = __real_malloc(sizeof(hdr) + n + RZ);
	if (!p)
		return NULL;
	hdr *h = (hdr *)p;
	h->pad[0] = (uint32_t)reg_add(h);
	h->size = n;
	h->caller = caller;
	h->magic = MAGIC;
	memset(p + sizeof(hdr) + n, 0xAB, RZ);
	return p + sizeof(hdr);
}

static int bad(const hdr *h)
{
	if (h->magic != MAGIC)
		return 1;
	const uint8_t *z = (const uint8_t *)h + sizeof(hdr) + h->size;
	for (int i = 0; i < RZ; ++i)
		if (z[i] != 0xAB)
			return 2;
	return 0;
}

void *__wrap_malloc(size_t n)
{
	return do_malloc(n, (uint32_t)__builtin_return_address(0));
}

void __wrap_free(void *q)
{
	if (!q)
		return;
	hdr *h = (hdr *)((uint8_t *)q - sizeof(hdr));
	int ours = 0, idx = -1;
	for (int i = 0; i < reg_top; ++i)
		if (reg[i] == h)
		{
			ours = 1;
			idx = i;
			break;
		}
	if (!ours)
	{
		/* Not one of ours (allocated inside libc, e.g. strdup/opendir): hand it on untouched. */
		__real_free(q);
		return;
	}
	if (bad(h))
	{
		extern void dbg_heap_fail(const hdr *, int, const char *);
		dbg_heap_fail(h, bad(h), "free");
	}
	reg[idx] = NULL;
	reg_free[reg_nfree++] = idx;
	__real_free(h);
}

void *__wrap_calloc(size_t a, size_t b)
{
	void *p = do_malloc(a * b, (uint32_t)__builtin_return_address(0));
	if (p)
		memset(p, 0, a * b);
	return p;
}

void *__wrap_realloc(void *q, size_t n)
{
	if (!q)
		return do_malloc(n, (uint32_t)__builtin_return_address(0));
	hdr *h = (hdr *)((uint8_t *)q - sizeof(hdr));
	void *r = do_malloc(n, (uint32_t)__builtin_return_address(0));
	if (!r)
		return NULL;
	memcpy(r, q, h->size < n ? h->size : n);
	__wrap_free(q);
	return r;
}

/* Called from the frame loop: returns after reporting if any live block is damaged. */
void dbg_heap_fail(const hdr *h, int why, const char *where);
void dbg_heap_check(const char *where)
{
	for (int i = 0; i < reg_top; ++i)
	{
		hdr *h = reg[i];
		if (!h)
			continue;
		int w = bad(h);
		if (w)
			dbg_heap_fail(h, w, where);
	}
}

#include <gccore.h>
extern void *gc_xfb[2];
void dbg_heap_fail(const hdr *h, int why, const char *where)
{
	/* Log to the SD card (file survives the crash) and to the screen, then halt. */
	FILE *f = fopen("heap.log", "a");
	if (f)
	{
		fprintf(f, "%s: block %p size %u caller %08x damaged (%s); prev %p next %p\n", where,
			(const void *)((const uint8_t *)h + sizeof(hdr)), (unsigned)h->size, (unsigned)h->caller,
			why == 1 ? "header" : "red zone", (void *)h->prev, (void *)h->next);
		fclose(f);
	}
	CON_Init(gc_xfb[0], 20, 20, 640, 480, 640 * 2);
	VIDEO_SetNextFramebuffer(gc_xfb[0]);
	VIDEO_Flush();
	const hdr *nb = NULL; /* live block closest below the damaged one (likely the overflowing writer's buffer) */
	for (int i = 0; i < reg_top; ++i)
		if (reg[i] && reg[i] < h && (!nb || reg[i] > nb))
			nb = reg[i];
	const uint32_t *w = (const uint32_t *)h;
	printf("\n\nHEAP DAMAGED (%s) in %s\nblock %p size %u\ncaller %08x\n", why == 1 ? "header" : "red zone", where,
		(const void *)((const uint8_t *)h + sizeof(hdr)), (unsigned)h->size, (unsigned)h->caller);
	printf("hdr %08x %08x %08x %08x\n    %08x %08x %08x %08x\nbefore %08x %08x %08x %08x\n", w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[-4], w[-3], w[-2], w[-1]);
	if (nb)
		printf("below: %p size %u caller %08x\n", (const void *)((const uint8_t *)nb + sizeof(hdr)), (unsigned)nb->size,
			(unsigned)nb->caller);
	if (nb)
		printf("gap to damaged header: %u bytes\n", (unsigned)((const uint8_t *)h - ((const uint8_t *)nb + sizeof(hdr) + nb->size + RZ)));
	for (;;)
		VIDEO_WaitVSync();
}

/* Check one block's red zone right after an operation on it; reports the operation name. */
int dbg_heap_check_ptr(const void *payload, const char *what)
{
	const hdr *h = (const hdr *)((const uint8_t *)payload - sizeof(hdr));
	int w = bad(h);
	if (w)
		dbg_heap_fail(h, w, what);
	return 0;
}
