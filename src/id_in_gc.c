/* GameCube input backend for Omnispeak: the controller pads are turned into keyboard scancodes,
 * so the game, its menus and its key bindings work unchanged.
 * All four ports are read and combined (a Bluetooth receiver may sit in any port).
 *
 *   D-pad / left stick  -> arrow keys        A -> Ctrl (jump)      B -> Alt (pogo)
 *   X -> Space (fire)   Y -> Enter           Start -> Escape (menu)
 *   L / R -> Y / N      Z -> F1 (help)
 */
#include "id_in.h"

#include <gccore.h>
#include <string.h>

#define STICK_DEADZONE 40

typedef struct
{
	u16 mask;
	IN_ScanCode sc;
} PadKey;

static const PadKey pad_keys[] = {
	{PAD_BUTTON_UP, IN_SC_UpArrow},
	{PAD_BUTTON_DOWN, IN_SC_DownArrow},
	{PAD_BUTTON_LEFT, IN_SC_LeftArrow},
	{PAD_BUTTON_RIGHT, IN_SC_RightArrow},
	{PAD_BUTTON_A, IN_SC_Control},
	{PAD_BUTTON_B, IN_SC_Alt},
	{PAD_BUTTON_X, IN_SC_Space},
	{PAD_BUTTON_Y, IN_SC_Enter},
	{PAD_BUTTON_START, IN_SC_Escape},
	{PAD_TRIGGER_L, IN_SC_Y},
	{PAD_TRIGGER_R, IN_SC_N},
	{PAD_TRIGGER_Z, IN_SC_F1},
};
#define NUM_KEYS (sizeof(pad_keys) / sizeof(pad_keys[0]))

static bool key_down[NUM_KEYS];
static bool stick_down[4]; /* up, down, left, right from the analog stick */

static void IN_GC_PumpEvents(void)
{
	PAD_ScanPads();

	u16 buttons = 0;
	bool stick[4] = {false, false, false, false};
	for (int port = 0; port < 4; ++port)
	{
		if (PAD_ButtonsHeld(port) == 0 && PAD_StickX(port) == 0 && PAD_StickY(port) == 0)
			continue;
		buttons |= PAD_ButtonsHeld(port);
		int sx = PAD_StickX(port), sy = PAD_StickY(port);
		stick[0] |= sy > STICK_DEADZONE;
		stick[1] |= sy < -STICK_DEADZONE;
		stick[2] |= sx < -STICK_DEADZONE;
		stick[3] |= sx > STICK_DEADZONE;
	}

	static const IN_ScanCode stick_sc[4] = {IN_SC_UpArrow, IN_SC_DownArrow, IN_SC_LeftArrow, IN_SC_RightArrow};
	for (unsigned i = 0; i < NUM_KEYS; ++i)
	{
		bool down = (buttons & pad_keys[i].mask) != 0;
		if (down == key_down[i])
			continue;
		key_down[i] = down;
		/* A direction can be held by both the D-pad and the stick: the key is already down when the
		 * stick holds it (no second KeyDown) and stays down when only the D-pad lets go. */
		bool stick_holds = false;
		for (int s = 0; s < 4; ++s)
			if (stick_sc[s] == pad_keys[i].sc && (down ? stick_down[s] : stick[s]))
				stick_holds = true;
		if (stick_holds)
			continue;
		if (down)
			IN_HandleKeyDown(pad_keys[i].sc, false);
		else
			IN_HandleKeyUp(pad_keys[i].sc, false);
	}
	for (int s = 0; s < 4; ++s)
	{
		if (stick[s] == stick_down[s])
			continue;
		stick_down[s] = stick[s];
		bool dpad = false;
		for (unsigned i = 0; i < NUM_KEYS; ++i)
			if (pad_keys[i].sc == stick_sc[s] && key_down[i])
				dpad = true;
		if (stick[s])
		{
			if (!dpad)
				IN_HandleKeyDown(stick_sc[s], false);
		}
		else if (!dpad)
			IN_HandleKeyUp(stick_sc[s], false);
	}
}

static void IN_GC_WaitKey(void)
{
}

static void IN_GC_Startup(bool disableJoysticks)
{
	(void)disableJoysticks;
	PAD_Init();
	memset(key_down, 0, sizeof key_down);
	memset(stick_down, 0, sizeof stick_down);
}

/* The pads are exposed as keys only, not as an Omnispeak joystick. */
static bool IN_GC_StartJoy(int joystick) { (void)joystick; return false; }
static void IN_GC_StopJoy(int joystick) { (void)joystick; }
static bool IN_GC_JoyPresent(int joystick) { (void)joystick; return false; }
static void IN_GC_JoyGetAbs(int joystick, int *x, int *y)
{
	(void)joystick;
	if (x)
		*x = 0;
	if (y)
		*y = 0;
}
static uint16_t IN_GC_JoyGetButtons(int joystick) { (void)joystick; return 0; }
static const char *IN_GC_JoyGetName(int joystick) { (void)joystick; return NULL; }

IN_Backend in_gc_backend = {
	.startup = IN_GC_Startup,
	.shutdown = 0,
	.pumpEvents = IN_GC_PumpEvents,
	.waitKey = IN_GC_WaitKey,
	.joyStart = IN_GC_StartJoy,
	.joyStop = IN_GC_StopJoy,
	.joyPresent = IN_GC_JoyPresent,
	.joyGetAbs = IN_GC_JoyGetAbs,
	.joyGetButtons = IN_GC_JoyGetButtons,
	.joyGetName = IN_GC_JoyGetName,
	.joyGetButtonName = NULL,
	.startTextInput = NULL,
	.stopTextInput = NULL,
	.joyAxisMin = -1000,
	.joyAxisMax = 1000,
	.supportsTextEvents = false,
};

IN_Backend *IN_Impl_GetBackend()
{
	return &in_gc_backend;
}
