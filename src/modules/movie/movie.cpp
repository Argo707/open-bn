/*
 * The movie module: the natives that keep a play list, play a movie of it full screen with the
 * pad and the control panel of libmovie, and read the length of a movie in a job thread.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <iostream.h>
#include <string>
#include <vector>
#include "amx.h"
#include "app/bnapi.h"
#include "app/jobinit2.h"
#include "fs/bbmount.h"
#include "fw/dmem.h"
#include "fw/fw_pk.h"
#include "gfx/bt2ipu.h"
#include "ime/conkbd.h"
#include "lib/mymalloc.h"
#include "lib/mymalloc2.h"
#include "natives/smallext.h"
#include "natives/sndextension.h"
#include "thread/thjob.h"
#include "libmovie.h"
#include "movie_gui.h"

/*
 * Buttons of the pad word of BNAPI::GetPadState (pad 0 and pad 1 or'ed): CROSS stops, CIRCLE
 * presses the button under the cursor, START pauses and resumes, SELECT shows and hides the
 * panel, L2 and R2 scan backwards and forwards, LEFT and RIGHT move the cursor, UP and DOWN
 * switch an L2 or R2 scan between fast and slow.
 */
#define PAD_SELECT 0x0001
#define PAD_START 0x0008
#define PAD_UP 0x0010
#define PAD_RIGHT 0x0020
#define PAD_DOWN 0x0040
#define PAD_LEFT 0x0080
#define PAD_L2 0x0100
#define PAD_R2 0x0200
#define PAD_CIRCLE 0x2000
#define PAD_CROSS 0x4000

/*
 * What play_loop is doing: scanning while CIRCLE (on a panel button) or a shoulder button is
 * held, then pausing on release and resuming if the movie was playing, or stopping.
 */
enum {
	MODE_NORMAL,
	MODE_HOLD_FAST_FORWARD,
	MODE_HOLD_FAST_REVERSE,
	MODE_R2_FAST_FORWARD,
	MODE_L2_FAST_REVERSE,
	MODE_HOLD_SLOW_FORWARD,
	MODE_HOLD_SLOW_REVERSE,
	MODE_R2_SLOW_FORWARD,
	MODE_L2_SLOW_REVERSE,
	MODE_RELEASED, /* the scan button was released: pause */
	MODE_RESTORE,  /* paused after a scan: resume if the movie was playing */
	MODE_STOPPING
};

/* A press stays on the panel for at least this many frames. */
#define PRESS_MIN_FRAMES 12

struct myMallocArea {
	void *aligned;
	void *base;
	myMallocArea(void *p, void *b) : aligned(p), base(b) {}
};
string g_performance_logFilePath;
string g_performance_allFilePath;
static vector<myMallocArea> areas, areas2;
static vector<string> playlist;
int g_performance_on = 0;
int g_performance_loopTime;
int g_performance_loopCount;
static int currentMovie;
static int initialized;
int g_vbstartCount;

/*
 * The DMA allocator of libmovie: page-aligned memory from the two heaps of the program, or from
 * DMem, with the physical address of each page in table.
 */
static void *allocDma(int size, unsigned *table)
{
	void *ptr;

	ptr = _stdMalloc(size + DMA_PAGE_SIZE - 1);
	if (ptr) {
		void *base = ptr;
		ptr = (void *)(((int)ptr + DMA_PAGE_SIZE - 1) / DMA_PAGE_SIZE * DMA_PAGE_SIZE);
		areas.push_back(myMallocArea(ptr, base));
	} else {
		void *base = _stdMalloc2(size + DMA_PAGE_SIZE - 1);
		ptr = base;
		if (ptr) {
			ptr = (void *)(((int)base + DMA_PAGE_SIZE - 1) / DMA_PAGE_SIZE * DMA_PAGE_SIZE);
			areas2.push_back(myMallocArea(ptr, base));
		} else
			ptr = DMemAlloc(size);
	}
	if (!ptr)
		return 0;
	DMemInfo *info = DMemFindHitArea((int)ptr);
	int i = 0;
	for (int addr = (int)ptr; addr < (int)ptr + size; addr += DMA_PAGE_SIZE)
		table[i++] = DMemGetPhysAddr(info, addr);
	return ptr;
}

static int freeDma(void *ptr, int size)
{
	vector<myMallocArea>::iterator it;

	for (it = areas.begin(); it != areas.end(); ++it)
		if (it->aligned == ptr) {
			_stdFree(it->base);
			areas.erase(it);
			return 0;
		}
	for (it = areas2.begin(); it != areas2.end(); ++it)
		if (it->aligned == ptr) {
			_stdFree2(it->base);
			areas2.erase(it);
			return 0;
		}
	return DMemFree(ptr);
}

/*
 * Stops the sound library and the IPU texture loader of the program and starts libmovie; returns -1 without the memory
 * for it. termMovie undoes it in both cases.
 */
static int initMovie()
{
	bnDspExit();
	bt2IpuTerm();
	movieInitializeMovie();
	movieSetDmaMemAllocCallback(allocDma);
	movieSetDmaMemFreeCallback(freeDma);
	initialized = 1;
	return movieDmaMemAlloc();
}

static void termMovie()
{
	if (initialized) {
		movieTerminateMovie();
		movieDmaMemFree();
		bnDspInit();
		bt2IpuInit();
		BNAPI::FlushTextureGSCache();
		initialized = 0;
	}
}

static void drawGui()
{
	unsigned tag = movieguiGetPhysDmaTagOfGui();

	if (tag)
		fwPkAddDmaChain_withCall_physAddr(tag);
}

static void drawMovie(int field)
{
	unsigned tag = movieUpdateStatus(field);

	if (tag)
		fwPkAddDmaChain_withCall_physAddr(tag);
	drawGui();
}

extern "C" void Init()
{
	myUsbKeyboard_Init(gBindKeytableDisableLnRn);
	playlist.clear();
}

extern "C" void Exit()
{
	myUsbKeyboard_Init(gBindKeytableDefault);
	playlist.clear();
}

static inline void tracePath(const char *label, const string &path);

/* Formats the device of a mounted partition ("pfs0:"). */
struct DeviceFormatter {
	typedef char Name[48];
	~DeviceFormatter() {}
	void operator()(Name &device, const char *format, int unit) const { sprintf(device, format, unit); }
};

/*
 * Returns the path of a movie URL: "pfs:/partition/path" mounts the partition (setting *mounted)
 * and gives "pfsN:/path", or "" if there is no path or the mount fails; "file:path" gives path;
 * anything else is returned as it is.
 */
static string mountMovie(string url, int *mounted)
{
	*mounted = 0;
	if (url.substr(0, 5) == "pfs:/") {
		string result;
		{
			string partition, path;
			url = url.substr(5);
			int sep = url.find_first_of("/");
			if (sep != -1) {
				partition = url.substr(0, sep);
				path = url.substr(sep);
#ifndef NDEBUG
				tracePath("partition = ", partition);
#endif
				int unit = BBpfsMounter(partition);
				*mounted = 1;
				if (unit >= 0) {
					DeviceFormatter::Name device;
					DeviceFormatter formatDevice;
					formatDevice(device, "pfs%d:", unit);
					result = string(device) + path;
				}
			}
		}
		return result;
	} else if (url.substr(0, 5) == "file:")
		url = url.substr(5);
	return url;
}

/* Unmounts the partition of a "pfs:/" URL. */
static void unmountMovie(string url)
{
	if (url.substr(0, 5) == "pfs:/") {
		string partition;
		url = url.substr(5);
		int sep = url.find_first_of("/");
		if (sep != -1) {
			partition = url.substr(0, sep);
#ifndef NDEBUG
			tracePath("partition = ", partition);
#endif
			int ret = BBpfsUnMounter(partition);
#ifndef NDEBUG
			cout << "ret = " << ret << endl;
#endif
		}
	}
}

/*
 * Fills spec for entry index of the play list, mounting its partition (see unmountMovie); returns -1, with nothing
 * mounted, if the movie has no path, or a too long one, or if the sound output is not open.
 */
static int setupMovie(MovieSpec *spec, int index, int waitAtEnd, int startMode)
{
	memset(spec, 0, sizeof(*spec));
	string url = playlist[index];
	int mounted;
	if (g_dspFd < 0)
		return -1;
	string path = mountMovie(url, &mounted);
	if (path.empty())
		return -1;
	if (path.size() >= sizeof(spec->name)) {
		unmountMovie(url);
		return -1;
	}
	strcpy(spec->name, path.c_str());
	spec->mounted = mounted;
	spec->useExternalDsp = 1;
	spec->dsp = g_dspFd;
	spec->waitAtEnd = waitAtEnd;
	spec->startMode = startMode;
	if (g_performance_on) {
		spec->index = index;
		spec->listSize = playlist.size();
		strcpy(spec->logPath, g_performance_logFilePath.c_str());
		strcpy(spec->allPath, g_performance_allFilePath.c_str());
		spec->loopTime = g_performance_loopTime;
		spec->loopCount = g_performance_loopCount;
	} else {
		spec->index = 0;
		spec->listSize = playlist.size();
		spec->logPath[0] = 0;
		spec->allPath[0] = 0;
		spec->loopTime = 0;
		spec->loopCount = 0;
	}
	return 0;
}

/*
 * Turns the pad into the panel action and button of this frame (GUI_ACTION_*, GUI_BUTTON_*),
 * given the previous ones in *action and *button, the cursor, the movie state and the mode.
 */
static void readPad(int *action, int *button, int cursor, int state, int mode)
{
	static int lastAction = GUI_ACTION_NONE, lastButton = GUI_BUTTON_NONE, pressFrames = 0;
	static unsigned short previousPad = 0;
	int pad = BNAPI::GetPadState();
	int newAction = GUI_ACTION_NONE, newButton = 0;
	unsigned short pressed = pad & ~previousPad;

	if (action)
		newAction = *action;
	if (button)
		newButton = *button;
	lastAction = newAction;
	lastButton = newButton;
	newAction = GUI_ACTION_NONE;
	newButton = GUI_BUTTON_NONE;
	if ((pad & PAD_CROSS) && (mode == MODE_NORMAL || mode == MODE_STOPPING)) {
		newAction = GUI_ACTION_PRESS;
		newButton = GUI_BUTTON_STOP;
	} else if ((pad & PAD_CIRCLE)
	    && (mode == MODE_NORMAL || mode == MODE_HOLD_FAST_REVERSE || mode == MODE_HOLD_FAST_FORWARD
	        || mode == MODE_HOLD_SLOW_FORWARD || mode == MODE_HOLD_SLOW_REVERSE || mode == MODE_STOPPING)) {
		newAction = GUI_ACTION_PRESS;
		newButton = cursor;
	} else if ((pressed & PAD_START) && mode == MODE_NORMAL) {
		newAction = GUI_ACTION_PRESS;
		newButton = state == MOVIE_STATE_PAUSE ? GUI_BUTTON_PLAY : GUI_BUTTON_PAUSE;
	} else if ((pad & PAD_START) && mode == MODE_NORMAL) {
		newAction = GUI_ACTION_PRESS;
		newButton = lastButton;
	} else if ((pressed & PAD_LEFT) && mode == MODE_NORMAL && movieguiIsShow() == 1)
		newAction = GUI_ACTION_CURSOR_LEFT;
	else if ((pressed & PAD_RIGHT) && mode == MODE_NORMAL && movieguiIsShow() == 1)
		newAction = GUI_ACTION_CURSOR_RIGHT;
	else if ((pressed & PAD_SELECT) && mode == MODE_NORMAL)
		newAction = movieguiIsShow() == 1 ? GUI_ACTION_HIDE : GUI_ACTION_SHOW;
	else if (((unsigned short)pad & PAD_L2) && (mode == MODE_NORMAL || mode == MODE_L2_FAST_REVERSE)) {
		newAction = GUI_ACTION_PRESS;
		newButton = GUI_BUTTON_FAST_REVERSE;
	} else if (((unsigned short)pad & PAD_R2) && (mode == MODE_NORMAL || mode == MODE_R2_FAST_FORWARD)) {
		newAction = GUI_ACTION_PRESS;
		newButton = GUI_BUTTON_FAST_FORWARD;
	} else if (((unsigned short)pad & PAD_L2) && mode == MODE_L2_SLOW_REVERSE) {
		newAction = GUI_ACTION_PRESS;
		newButton = GUI_BUTTON_SLOW_REVERSE;
	} else if (((unsigned short)pad & PAD_R2) && mode == MODE_R2_SLOW_FORWARD) {
		newAction = GUI_ACTION_PRESS;
		newButton = GUI_BUTTON_SLOW_FORWARD;
	} else if ((pressed & PAD_UP) && (mode == MODE_L2_FAST_REVERSE || mode == MODE_L2_SLOW_REVERSE)) {
		newAction = GUI_ACTION_PRESS;
		newButton = GUI_BUTTON_FAST_REVERSE;
	} else if ((pressed & PAD_UP) && (mode == MODE_R2_FAST_FORWARD || mode == MODE_R2_SLOW_FORWARD)) {
		newAction = GUI_ACTION_PRESS;
		newButton = GUI_BUTTON_FAST_FORWARD;
	} else if ((pressed & PAD_DOWN) && (mode == MODE_L2_FAST_REVERSE || mode == MODE_L2_SLOW_REVERSE)) {
		newAction = GUI_ACTION_PRESS;
		newButton = GUI_BUTTON_SLOW_REVERSE;
	} else if ((pressed & PAD_DOWN) && (mode == MODE_R2_FAST_FORWARD || mode == MODE_R2_SLOW_FORWARD)) {
		newAction = GUI_ACTION_PRESS;
		newButton = GUI_BUTTON_SLOW_FORWARD;
	}
	if (newAction == GUI_ACTION_PRESS)
		pressFrames++;
	else if (newAction == GUI_ACTION_NONE && lastAction == GUI_ACTION_PRESS && pressFrames < PRESS_MIN_FRAMES) {
		newButton = lastButton;
		pressFrames++;
		newAction = GUI_ACTION_PRESS;
	} else
		pressFrames = 0;
	previousPad = pad;
	if (action)
		*action = newAction;
	if (button)
		*button = newButton;
}

/* Stops the movie and keeps drawing the frames, with the panel, until libmovie has finished. */
static void stopPlayback(int *action, int *button, int mode)
{
	int currentAction = GUI_ACTION_NONE, currentButton = 0;

	if (action)
		currentAction = *action;
	if (button)
		currentButton = *button;
	movieStop();
	movieguiUpdate(currentAction, currentButton);
	drawMovie(g_vbstartCount);
	BNAPI::EndFrame();
	do {
		g_vbstartCount = BNAPI::BeginFrame();
		int cursor = movieguiGetCursorOfGui();
		BNAPI::PadRead();
		readPad(&currentAction, &currentButton, cursor, MOVIE_STATE_STOP, mode);
		movieguiUpdate(currentAction, currentButton);
		drawMovie(g_vbstartCount);
		BNAPI::EndFrame();
	} while (!movieIsFinished());
	if (action)
		*action = currentAction;
	if (button)
		*button = currentButton;
	g_vbstartCount = BNAPI::BeginFrame();
}

/*
 * Plays the started movie full screen until it ends or is stopped, driving libmovie and the panel
 * from the pad; returns the error of the movie, 0 if none.
 */
static int play_loop()
{
	int err = 0;
	int lastPad = 0, state = MOVIE_STATE_PLAY, previousState = MOVIE_STATE_PLAY, mode = MODE_NORMAL;
	int action = GUI_ACTION_NONE, button = GUI_BUTTON_NONE;
	MovieStatus status;

	movieguiSetBtnState(GUI_BUTTON_PLAY, 1);
	movieguiSetBtnState(GUI_BUTTON_PAUSE, 1);
	movieguiSetBtnState(GUI_BUTTON_STOP, 1);
	movieguiSetBtnState(GUI_BUTTON_FAST_FORWARD, 1);
	movieguiSetBtnState(GUI_BUTTON_FAST_REVERSE, 1);
	movieguiSetBtnState(GUI_BUTTON_SLOW_FORWARD, 1);
	movieguiSetBtnState(GUI_BUTTON_SLOW_REVERSE, 1);
	BNAPI::BeginFullScreen();
	BNAPI::EndFrame();
	do {
		g_vbstartCount = BNAPI::BeginFrame();
		BNAPI::PadRead();
		int pad = BNAPI::GetPadState();
		unsigned short pressed = pad & ~lastPad;
		int cursor = movieguiGetCursorOfGui();
		readPad(&action, &button, cursor, state, mode);
		if (movieIsFinished()) {
			movieGetMovieStatus(&status);
			err = status.error;
			if (err) {
				printf("movie status err break : errNo=%d\n", err);
				break;
			}
			if (movieguiIsShow() != 1)
				break;
			action = GUI_ACTION_HIDE;
			mode = MODE_STOPPING;
		}
		if ((state == MOVIE_STATE_FAST_FORWARD || state == MOVIE_STATE_FAST_REVERSE
		        || state == MOVIE_STATE_SLOW_FORWARD || state == MOVIE_STATE_SLOW_REVERSE)
		    && movieIsWaitingAtFinalPicture() && moviePause()) {
			previousState = state;
			state = MOVIE_STATE_PAUSE;
			mode = MODE_NORMAL;
		}
		if ((pressed & PAD_CROSS) && mode == MODE_NORMAL) {
			if (movieStop()) {
				mode = MODE_STOPPING;
				previousState = state;
				stopPlayback(&action, &button, mode);
				state = MOVIE_STATE_STOP;
			}
		} else if ((pressed & PAD_CIRCLE) && mode == MODE_NORMAL && movieguiIsEnable(cursor)
		    && movieguiIsShow() == 1) {
			switch (cursor) {
			case GUI_BUTTON_PLAY:
				if (state == MOVIE_STATE_PAUSE && movieResume()) {
					previousState = state;
					state = MOVIE_STATE_RESUME;
				}
				break;
			case GUI_BUTTON_PAUSE:
				if (state == MOVIE_STATE_PAUSE) {
					if (movieResume()) {
						previousState = state;
						state = MOVIE_STATE_RESUME;
					}
				} else if (moviePause()) {
					previousState = state;
					state = MOVIE_STATE_PAUSE;
				}
				break;
			case GUI_BUTTON_STOP:
				if (movieStop()) {
					mode = MODE_STOPPING;
					previousState = state;
					stopPlayback(&action, &button, mode);
					state = MOVIE_STATE_STOP;
				}
				break;
			case GUI_BUTTON_FAST_REVERSE:
				if (movieFastReverse()) {
					mode = MODE_HOLD_FAST_REVERSE;
					previousState = state;
					state = MOVIE_STATE_FAST_REVERSE;
				}
				break;
			case GUI_BUTTON_FAST_FORWARD:
				if (movieFastForward()) {
					mode = MODE_HOLD_FAST_FORWARD;
					previousState = state;
					state = MOVIE_STATE_FAST_FORWARD;
				}
				break;
			}
		} else if ((pad & PAD_CIRCLE) && mode == MODE_NORMAL && movieguiIsEnable(cursor)
		    && movieguiIsShow() == 1) {
			switch (cursor) {
			case GUI_BUTTON_FAST_REVERSE:
				if (movieFastReverse()) {
					mode = MODE_HOLD_FAST_REVERSE;
					previousState = state;
					state = MOVIE_STATE_FAST_REVERSE;
				}
				break;
			case GUI_BUTTON_FAST_FORWARD:
				if (movieFastForward()) {
					mode = MODE_HOLD_FAST_FORWARD;
					previousState = state;
					state = MOVIE_STATE_FAST_FORWARD;
				}
				break;
			case GUI_BUTTON_SLOW_FORWARD:
				if (movieSlowForward()) {
					mode = MODE_HOLD_SLOW_FORWARD;
					previousState = state;
					state = MOVIE_STATE_SLOW_FORWARD;
				}
				break;
			case GUI_BUTTON_SLOW_REVERSE:
				if (movieSlowReverse()) {
					mode = MODE_HOLD_SLOW_REVERSE;
					previousState = state;
					state = MOVIE_STATE_SLOW_REVERSE;
				}
				break;
			}
		} else if ((pressed & PAD_START) && mode == MODE_NORMAL) {
			if (state == MOVIE_STATE_PAUSE) {
				if (movieResume()) {
					previousState = state;
					state = MOVIE_STATE_RESUME;
				}
			} else if (moviePause()) {
				previousState = state;
				state = MOVIE_STATE_PAUSE;
			}
		} else if ((pad & PAD_R2) && mode == MODE_NORMAL) {
			if (movieFastForward()) {
				mode = MODE_R2_FAST_FORWARD;
				previousState = state;
				state = MOVIE_STATE_FAST_FORWARD;
			}
		} else if ((pad & PAD_L2) && mode == MODE_NORMAL) {
			if (movieFastReverse()) {
				mode = MODE_L2_FAST_REVERSE;
				previousState = state;
				state = MOVIE_STATE_FAST_REVERSE;
			}
		} else if ((pad & PAD_UP) && mode == MODE_R2_SLOW_FORWARD) {
			if (movieFastForward()) {
				mode = MODE_R2_FAST_FORWARD;
				state = MOVIE_STATE_FAST_FORWARD;
			}
		} else if ((pad & PAD_UP) && mode == MODE_L2_SLOW_REVERSE) {
			if (movieFastReverse()) {
				mode = MODE_L2_FAST_REVERSE;
				state = MOVIE_STATE_FAST_REVERSE;
			}
		} else if ((pad & PAD_DOWN) && mode == MODE_R2_FAST_FORWARD) {
			if (movieSlowForward()) {
				mode = MODE_R2_SLOW_FORWARD;
				state = MOVIE_STATE_SLOW_FORWARD;
			}
		} else if ((pad & PAD_DOWN) && mode == MODE_L2_FAST_REVERSE) {
			if (movieSlowReverse()) {
				mode = MODE_L2_SLOW_REVERSE;
				state = MOVIE_STATE_SLOW_REVERSE;
			}
		}
		if (state == MOVIE_STATE_FAST_FORWARD
		    && (((~pad & PAD_R2) && mode == MODE_R2_FAST_FORWARD)
		        || ((~pad & PAD_CIRCLE) && mode == MODE_HOLD_FAST_FORWARD)))
			mode = MODE_RELEASED;
		if (state == MOVIE_STATE_FAST_REVERSE
		    && (((~pad & PAD_L2) && mode == MODE_L2_FAST_REVERSE)
		        || ((~pad & PAD_CIRCLE) && mode == MODE_HOLD_FAST_REVERSE)))
			mode = MODE_RELEASED;
		if (state == MOVIE_STATE_SLOW_FORWARD
		    && (((~pad & PAD_R2) && mode == MODE_R2_SLOW_FORWARD)
		        || ((~pad & PAD_CIRCLE) && mode == MODE_HOLD_SLOW_FORWARD)))
			mode = MODE_RELEASED;
		if (state == MOVIE_STATE_SLOW_REVERSE
		    && (((~pad & PAD_L2) && mode == MODE_L2_SLOW_REVERSE)
		        || ((~pad & PAD_CIRCLE) && mode == MODE_HOLD_SLOW_REVERSE)))
			mode = MODE_RELEASED;
		if (mode == MODE_RELEASED && moviePause())
			mode = MODE_RESTORE;
		if (mode == MODE_RESTORE) {
			if (previousState == MOVIE_STATE_RESUME || previousState == MOVIE_STATE_PLAY) {
				if (movieResume()) {
					previousState = state;
					state = MOVIE_STATE_RESUME;
					mode = MODE_NORMAL;
				}
			} else {
				previousState = state;
				state = MOVIE_STATE_PAUSE;
				mode = MODE_NORMAL;
			}
		}
		movieGetMovieStatus(&status);
		movieguiSetTime(status.time, status.duration);
		movieguiUpdate(action, button);
		drawMovie(g_vbstartCount);
		BNAPI::EndFrame();
		lastPad = pad;
	} while (!err);
	g_vbstartCount = BNAPI::BeginFrame();
	BNAPI::EndFullScreen();
	return err;
}

/* Writes a label and a path to cout; used only without NDEBUG. */
static inline void tracePath(const char *label, const string &path)
{
	cout << label << path << endl;
}

static cell AMX_NATIVE_CALL n_movieListClear(AMX *amx, cell *params)
{
	playlist.clear();
	currentMovie = 0;
	return 0;
}

static cell AMX_NATIVE_CALL n_movieListAdd(AMX *amx, cell *params)
{
	playlist.push_back(BNAPI::CellToString(amx, params[1]));
	return 0;
}

static cell AMX_NATIVE_CALL n_movieListNum(AMX *amx, cell *params)
{
	return playlist.size();
}

/* movieListGet(index, dest, size): copies entry index of the play list into a string of size cells. */
static cell AMX_NATIVE_CALL n_movieListGet(AMX *amx, cell *params)
{
	int index = params[1];

	if (index < 0 || index >= (int)playlist.size()) {
		amx_RaiseError(amx, AMX_ERR_NATIVE);
		return 0;
	}
	string path = playlist[index];
	if (path.size() + 1 > params[3] * sizeof(cell))
		path = path.substr(0, params[3] * sizeof(cell) - 1);
	if (!amx_addr_ok(amx, params[2], path.size() + params[2])) {
		amx_RaiseError(amx, AMX_ERR_MEMACCESS);
		return 0;
	}
	cell *out;
	amx_GetAddr(amx, params[2], &out);
	amx_SetString(out, (char *)path.c_str(), 1);
	return 0;
}

/* moviePlay(index): plays entry index of the play list; returns the error of the movie. */
static cell AMX_NATIVE_CALL n_moviePlay(AMX *amx, cell *params)
{
	if (params[1] < 0 || params[1] >= (int)playlist.size()) {
		amx_RaiseError(amx, AMX_ERR_NATIVE);
		return 0;
	}
	MovieSpec spec;
	currentMovie = params[1];
	if (setupMovie(&spec, currentMovie, 1, 0) < 0)
		return MOVIE_ERR_START;
	int result = MOVIE_ERR_START;
	if (initMovie() >= 0) {
		movieStart(&spec);
		result = play_loop();
	}
	termMovie();
	unmountMovie(playlist[currentMovie]);
	return result;
}

/* The job that reads the length of a movie waits on idle queue 1, with sort key 10000. */
#define TIME_JOB_QUEUE 1
#define TIME_JOB_KEY 10000

/* The user data of a script for movieGetTimeStart and movieGetTimeSync. */
static const unsigned TAG_MVT = 0x54564d5f; /* "_MVT" */
struct GetMovieTimeData {
	thJob *job;
	int ready, hours, minutes, seconds; /* ready: 1 when the length has been read */
	static int instance_count;
	GetMovieTimeData() : job(0), ready(0), hours(0), minutes(1), seconds(0) { ++instance_count; }
	void ReleaseThread();
	~GetMovieTimeData()
	{
		--instance_count;
		ReleaseThread();
	}
};
int GetMovieTimeData::instance_count = 0;
inline void GetMovieTimeData::ReleaseThread()
{
	if (job) {
		job->abort();
		job->release();
		job = 0;
	}
}

static void deleteTimeData(AMX *amx)
{
	GetMovieTimeData *data = (GetMovieTimeData *)BNAPI::SCRIPT_GET_USERDATA(amx, TAG_MVT);

	if (data)
		delete data;
}

static void readTime(thJob *job);
static bool readTimeDone(thJob *job, void *arg);
/* movieGetTimeStart(url): starts reading the length of a movie in a job thread. */
static cell AMX_NATIVE_CALL n_movieGetTimeStart(AMX *amx, cell *params)
{
	string url = BNAPI::CellToString(amx, params[1]);
	GetMovieTimeData *data = (GetMovieTimeData *)BNAPI::SCRIPT_GET_USERDATA(amx, TAG_MVT);

	if (data)
		data->ReleaseThread();
	else {
		data = new GetMovieTimeData;
		BNAPI::SCRIPT_SET_USERDATA(amx, TAG_MVT, data);
		BNAPI::SCRIPT_SET_DESTROY_CALLBACK(amx, TAG_MVT, deleteTimeData);
	}
	data->job = new thJob(amx, readTime, readTimeDone, 0);
	data->job->m_str[0] = url;
	data->job->addThreadIdleList(TIME_JOB_QUEUE, TIME_JOB_KEY);
	data->ready = 0;
	return 0;
}

/*
 * movieGetTimeSync(&hours, &minutes, &seconds): returns 1 with the length, 0 while the job runs,
 * -1 if no length is ready.
 */
static cell AMX_NATIVE_CALL n_movieGetTimeSync(AMX *amx, cell *params)
{
	GetMovieTimeData *data = (GetMovieTimeData *)BNAPI::SCRIPT_GET_USERDATA(amx, TAG_MVT);

	if (!data)
		return -1;
	if (data->job)
		return 0;
	if (data->ready == 1) {
		data->ready = 0;
		cell *out;
		if (!amx_GetAddr(amx, params[1], &out))
			*out = data->hours;
		if (!amx_GetAddr(amx, params[2], &out))
			*out = data->minutes;
		if (!amx_GetAddr(amx, params[3], &out))
			*out = data->seconds;
		return 1;
	}
	data->ready = 0;
	return -1;
}

/* The job: reads the length of the movie at m_str[0] into m_int[1..3], as hours, minutes and seconds. */
static void readTime(thJob *job)
{
	string url = job->m_str[0];
	int mounted;
	string path = mountMovie(url, &mounted);

#ifndef NDEBUG
	tracePath("jobGetTime : ", path);
#endif
	long long seconds = movieGetMovieAlltime(path.c_str()) / MOVIE_CLOCK_HZ;
	job->m_int[1] = seconds / 3600;
	job->m_int[2] = seconds % 3600 / 60;
	job->m_int[3] = seconds % 60;
	if (!path.empty())
		unmountMovie(url);
}

static bool readTimeDone(thJob *job, void *arg)
{
	GetMovieTimeData *data = (GetMovieTimeData *)BNAPI::SCRIPT_GET_USERDATA((AMX *)arg, TAG_MVT);

	data->hours = job->m_int[1];
	data->minutes = job->m_int[2];
	data->seconds = job->m_int[3];
	data->ready = 1;
	data->ReleaseThread();
	return true;
}

/*
 * moviePerformance(logPath, allPath, loopTime, loopCount): turns on the performance logs of
 * libmovie for the next movies, emptying the two files the first time.
 */
static cell AMX_NATIVE_CALL n_moviePerformance(AMX *amx, cell *params)
{
	g_performance_logFilePath = BNAPI::CellToString(amx, params[1]);
	g_performance_allFilePath = BNAPI::CellToString(amx, params[2]);
	g_performance_loopTime = params[3];
	g_performance_loopCount = params[4];
	if (!g_performance_on) {
		FILE *fp = fopen(g_performance_logFilePath.c_str(), "wt");
		if (fp)
			fclose(fp);
		fp = fopen(g_performance_allFilePath.c_str(), "wt");
		if (fp)
			fclose(fp);
	}
	g_performance_on = 1;
	return 0;
}

AMX_NATIVE_INFO FuncTable[] = {
	{ "movieListClear", n_movieListClear },
	{ "movieListAdd", n_movieListAdd },
	{ "movieListNum", n_movieListNum },
	{ "movieListGet", n_movieListGet },
	{ "moviePlay", n_moviePlay },
	{ "movieGetTimeStart", n_movieGetTimeStart },
	{ "movieGetTimeSync", n_movieGetTimeSync },
	{ "moviePerformance", n_moviePerformance },
	{ 0, 0 },
};
