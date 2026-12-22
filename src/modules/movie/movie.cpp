/*
 * The movie module: the natives that keep a play list, play a movie of it full screen with the
 * pad and the control panel of libmovie, and read the length of a movie in a job thread.
 */

#include <stdio.h>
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
#include "input/mypad.h"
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

/* The scans, by mode: the request to libmovie, the state it gives and the button that is held. */
static const struct Scan {
	int (*start)();
	int state;
	int button;
} scans[] = {
	{ 0, 0, 0 }, /* MODE_NORMAL */
	{ movieFastForward, MOVIE_STATE_FAST_FORWARD, PAD_CIRCLE }, /* MODE_HOLD_FAST_FORWARD */
	{ movieFastReverse, MOVIE_STATE_FAST_REVERSE, PAD_CIRCLE }, /* MODE_HOLD_FAST_REVERSE */
	{ movieFastForward, MOVIE_STATE_FAST_FORWARD, PAD_R2 }, /* MODE_R2_FAST_FORWARD */
	{ movieFastReverse, MOVIE_STATE_FAST_REVERSE, PAD_L2 }, /* MODE_L2_FAST_REVERSE */
	{ movieSlowForward, MOVIE_STATE_SLOW_FORWARD, PAD_CIRCLE }, /* MODE_HOLD_SLOW_FORWARD */
	{ movieSlowReverse, MOVIE_STATE_SLOW_REVERSE, PAD_CIRCLE }, /* MODE_HOLD_SLOW_REVERSE */
	{ movieSlowForward, MOVIE_STATE_SLOW_FORWARD, PAD_R2 }, /* MODE_R2_SLOW_FORWARD */
	{ movieSlowReverse, MOVIE_STATE_SLOW_REVERSE, PAD_L2 }, /* MODE_L2_SLOW_REVERSE */
};
#define MODE_IS_SCAN(mode) ((mode) > MODE_NORMAL && (mode) < MODE_RELEASED)

/* What play_loop keeps between frames. */
struct Playback {
	int mode;
	int state, previousState; /* MOVIE_STATE_*; a scan goes back to previousState */
	int action, button; /* of the panel, from readPad */
	Playback()
	        : mode(MODE_NORMAL), state(MOVIE_STATE_PLAY), previousState(MOVIE_STATE_PLAY), action(GUI_ACTION_NONE),
	          button(GUI_BUTTON_NONE)
	{}
	void setState(int newState)
	{
		previousState = state;
		state = newState;
	}
};

/* A press stays on the panel for at least this many frames. */
#define PRESS_MIN_FRAMES 12

struct myMallocArea {
	void *aligned;
	void *base;
	myMallocArea(void *p, void *b) : aligned(p), base(b) {}
};
static vector<myMallocArea> areas, areas2;
static vector<string> playlist;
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

#define PFS_URL "pfs:/"
#define FILE_URL "file:"

static bool hasPrefix(const string &url, const char *prefix)
{
	return url.substr(0, strlen(prefix)) == prefix;
}

/* Splits a "pfs:/partition/path" URL into the partition and "/path"; false for another URL or without a path. */
static bool splitPfsUrl(const string &url, string *partition, string *path)
{
	if (!hasPrefix(url, PFS_URL))
		return false;
	int start = strlen(PFS_URL), end = url.find('/', start);
	if (end == -1)
		return false;
	*partition = url.substr(start, end - start);
	*path = url.substr(end);
#ifndef NDEBUG
	tracePath("partition = ", *partition);
#endif
	return true;
}

/*
 * Returns the path of a movie URL: "pfs:/partition/path" mounts the partition (setting *mounted)
 * and gives "pfsN:/path", or "" if there is no path or the mount fails; "file:path" gives path;
 * anything else is returned as it is.
 */
static string mountMovie(const string &url, int *mounted)
{
	string partition, path;

	*mounted = 0;
	if (splitPfsUrl(url, &partition, &path)) {
		int unit = BBpfsMounter(partition);
		if (unit < 0)
			return "";
		char device[16];
		sprintf(device, "pfs%d:", unit);
		*mounted = 1;
		return device + path;
	}
	if (hasPrefix(url, PFS_URL))
		return "";
	return hasPrefix(url, FILE_URL) ? url.substr(strlen(FILE_URL)) : url;
}

/* Unmounts the partition of a "pfs:/" URL. */
static void unmountMovie(const string &url)
{
	string partition, path;

	if (splitPfsUrl(url, &partition, &path)) {
		int ret = BBpfsUnMounter(partition);
#ifndef NDEBUG
		cout << "ret = " << ret << endl;
#endif
	}
}

/*
 * Fills spec for entry index of the play list, mounting its partition (see unmountMovie); returns -1, with nothing
 * mounted, if the movie has no path, or a too long one, or if the sound output is not open.
 */
static int setupMovie(MovieSpec *spec, int index)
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

static bool pause(Playback *p)
{
	if (!moviePause())
		return false;
	p->setState(MOVIE_STATE_PAUSE);
	return true;
}

static bool resume(Playback *p)
{
	if (!movieResume())
		return false;
	p->setState(MOVIE_STATE_RESUME);
	return true;
}

static void togglePause(Playback *p)
{
	if (p->state == MOVIE_STATE_PAUSE)
		resume(p);
	else
		pause(p);
}

static void stop(Playback *p)
{
	if (movieStop()) {
		p->mode = MODE_STOPPING;
		stopPlayback(&p->action, &p->button, p->mode);
		p->setState(MOVIE_STATE_STOP);
	}
}

/* Starts the scan of a mode, or changes the speed of the current one. */
static void startScan(Playback *p, int mode)
{
	if (scans[mode].start()) {
		if (p->mode == MODE_NORMAL)
			p->previousState = p->state;
		p->state = scans[mode].state;
		p->mode = mode;
	}
}

/* CIRCLE on a button of the panel: the scans last while it is held, the others need a new press. */
static void pressPanelButton(Playback *p, int button, bool pressed)
{
	switch (button) {
	case GUI_BUTTON_PLAY:
		if (pressed && p->state == MOVIE_STATE_PAUSE)
			resume(p);
		break;
	case GUI_BUTTON_PAUSE:
		if (pressed)
			togglePause(p);
		break;
	case GUI_BUTTON_STOP:
		if (pressed)
			stop(p);
		break;
	case GUI_BUTTON_FAST_REVERSE:
		startScan(p, MODE_HOLD_FAST_REVERSE);
		break;
	case GUI_BUTTON_FAST_FORWARD:
		startScan(p, MODE_HOLD_FAST_FORWARD);
		break;
	case GUI_BUTTON_SLOW_FORWARD:
		startScan(p, MODE_HOLD_SLOW_FORWARD);
		break;
	case GUI_BUTTON_SLOW_REVERSE:
		startScan(p, MODE_HOLD_SLOW_REVERSE);
		break;
	}
}

/* Drives libmovie from the pad: pad holds the buttons held, pressed those just pressed. */
static void handlePad(Playback *p, int pad, int pressed, int cursor)
{
	switch (p->mode) {
	case MODE_NORMAL:
		if (pressed & PAD_CROSS)
			stop(p);
		else if ((pad & PAD_CIRCLE) && movieguiIsEnable(cursor) && movieguiIsShow() == 1)
			pressPanelButton(p, cursor, pressed & PAD_CIRCLE);
		else if (pressed & PAD_START)
			togglePause(p);
		else if (pad & PAD_R2)
			startScan(p, MODE_R2_FAST_FORWARD);
		else if (pad & PAD_L2)
			startScan(p, MODE_L2_FAST_REVERSE);
		break;
	case MODE_R2_SLOW_FORWARD:
		if (pad & PAD_UP)
			startScan(p, MODE_R2_FAST_FORWARD);
		break;
	case MODE_L2_SLOW_REVERSE:
		if (pad & PAD_UP)
			startScan(p, MODE_L2_FAST_REVERSE);
		break;
	case MODE_R2_FAST_FORWARD:
		if (pad & PAD_DOWN)
			startScan(p, MODE_R2_SLOW_FORWARD);
		break;
	case MODE_L2_FAST_REVERSE:
		if (pad & PAD_DOWN)
			startScan(p, MODE_L2_SLOW_REVERSE);
		break;
	}
}

/* Ends a scan whose button was released: pauses, then resumes if the movie was playing before it. */
static void endScan(Playback *p, int pad)
{
	if (MODE_IS_SCAN(p->mode) && !(pad & scans[p->mode].button))
		p->mode = MODE_RELEASED;
	if (p->mode == MODE_RELEASED && moviePause())
		p->mode = MODE_RESTORE;
	if (p->mode == MODE_RESTORE) {
		if (p->previousState == MOVIE_STATE_RESUME || p->previousState == MOVIE_STATE_PLAY) {
			if (resume(p))
				p->mode = MODE_NORMAL;
		} else {
			p->setState(MOVIE_STATE_PAUSE);
			p->mode = MODE_NORMAL;
		}
	}
}

/*
 * Plays the started movie full screen until it ends or is stopped, driving libmovie and the panel
 * from the pad; returns the error of the movie, 0 if none.
 */
static int play_loop()
{
	int err = 0, lastPad = 0;
	Playback playback;
	MovieStatus status;

	for (int i = 0; i < GUI_BUTTON_COUNT; i++)
		movieguiSetBtnState(i, 1);
	BNAPI::BeginFullScreen();
	BNAPI::EndFrame();
	for (;;) {
		g_vbstartCount = BNAPI::BeginFrame();
		BNAPI::PadRead();
		int pad = BNAPI::GetPadState();
		int cursor = movieguiGetCursorOfGui();
		readPad(&playback.action, &playback.button, cursor, playback.state, playback.mode);
		if (movieIsFinished()) {
			movieGetMovieStatus(&status);
			err = status.error;
			if (err)
				printf("movie status err break : errNo=%d\n", err);
			if (err || movieguiIsShow() != 1)
				break;
			playback.action = GUI_ACTION_HIDE; /* fade the panel out before leaving */
			playback.mode = MODE_STOPPING;
		}
		if (MOVIE_STATE_IS_TRICK(playback.state) && movieIsWaitingAtFinalPicture() && pause(&playback))
			playback.mode = MODE_NORMAL;
		handlePad(&playback, pad, pad & ~lastPad, cursor);
		endScan(&playback, pad);
		movieGetMovieStatus(&status);
		movieguiSetTime(status.time, status.duration);
		movieguiUpdate(playback.action, playback.button);
		drawMovie(g_vbstartCount);
		BNAPI::EndFrame();
		lastPad = pad;
	}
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
	if (setupMovie(&spec, currentMovie) < 0)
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
	long long seconds = movieReadDuration(path.c_str()) / MOVIE_CLOCK_HZ;
	job->m_int[1] = seconds / SECONDS_PER_HOUR;
	job->m_int[2] = seconds % SECONDS_PER_HOUR / SECONDS_PER_MINUTE;
	job->m_int[3] = seconds % SECONDS_PER_MINUTE;
	if (mounted)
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

/* moviePerformance(logPath, allPath, loopTime, loopCount): empties the two files the first time, and does no more. */
static cell AMX_NATIVE_CALL n_moviePerformance(AMX *amx, cell *params)
{
	static int emptied = 0;

	for (int i = 1; !emptied && i <= 2; i++) {
		FILE *fp = fopen(BNAPI::CellToString(amx, params[i]).c_str(), "wt");
		if (fp)
			fclose(fp);
	}
	emptied = 1;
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
