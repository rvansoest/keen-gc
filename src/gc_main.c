/* GameCube entry point for keen-gc: video + SD init, then hand over to Omnispeak. */
#include <gccore.h>
#include <fat.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

void *gc_xfb[2];
extern int omni_main(int argc, char **argv);

#ifndef KEEN_DIR
#define KEEN_DIR "/apps/keen"
#endif

static void wait_forever(void)
{
	for (;;)
		VIDEO_WaitVSync();
}

int main(void)
{
	VIDEO_Init();
	u32 tv = VIDEO_GetCurrentTvMode();
	GXRModeObj *rmode = (tv == VI_PAL || tv == VI_EURGB60) ? &TVEurgb60Hz480IntDf : &TVNtsc480IntDf;
	VIDEO_Configure(rmode);
	for (int i = 0; i < 2; ++i)
		gc_xfb[i] = MEM_K0_TO_K1(SYS_AllocateFramebuffer(rmode));
	CON_Init(gc_xfb[0], 20, 20, rmode->fbWidth, rmode->xfbHeight, rmode->fbWidth * VI_DISPLAY_PIX_SZ);
	VIDEO_SetNextFramebuffer(gc_xfb[0]);
	VIDEO_SetBlack(false);
	VIDEO_Flush();
	VIDEO_WaitVSync();
	if (rmode->viTVMode & VI_NON_INTERLACE)
		VIDEO_WaitVSync();

	printf("keen-gc\n");
	if (!fatInitDefault())
	{
		printf("SD card not found (fatInitDefault failed)\n");
		wait_forever();
	}
	/* libfat names the card device depending on the slot: try all variants */
	static const char *const roots[] = {"", "sd:", "carda:", "cardb:", "sda:", "fat:", NULL};
	const char *used = NULL;
	char path[64];
	for (int i = 0; roots[i]; ++i)
	{
		snprintf(path, sizeof path, "%s%s", roots[i], KEEN_DIR);
		if (chdir(path) == 0)
		{
			used = roots[i];
			break;
		}
		printf("chdir(%s) failed\n", path);
	}
	if (!used)
	{
		printf("Folder %s not found on the SD card\n", KEEN_DIR);
		wait_forever();
	}
	printf("folder: %s\n", path);
	printf("starting Omnispeak in %s\n", KEEN_DIR);

	/* /NOCOPY: skip Keen 6's copy-protection question (it needs the manual and a keyboard); no effect on Keen 4/5 */
	char *argv[] = {"omnispeak", "/NOCOPY", NULL};
	int rc = omni_main(2, argv);
	printf("Omnispeak finished (%d)\n", rc);
	wait_forever();
	return rc;
}
