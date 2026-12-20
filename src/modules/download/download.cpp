/*
 * The download module (/opt0/bn/modules/download.so): the Small natives "download*", which download a movie or a
 * photo by HTTP, or copy it from a local file, on a job thread, wait for the script to give it a title and install
 * it in an album of the content partition (download_local.cpp).
 */

#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <signal.h>
#include <pthread.h>
#include <iostream.h>
#include <string>
#include "amx.h"
#include "script/script.h"
#include "fs/bbfile.h"
#include "fs/bburl.h"
#include "thread/commandinfo.h"
#include "thread/thjob.h"
#include "http/httpfile.h"
#include "natives/smallext.h"
#include "modules/download/download.h"

static const long TAG_PSCR = 0x52435350;        /* "PSCR" */
static const unsigned int TAG_DWN = 0x4e57445f; /* "_DWN" */

/* What downloadGetData and downloadSetData read or write (params[1]). */
enum {
	DL_FILE = 0,    /* the URL of the installed file */
	DL_TITLE = 1,   /* the title to save it with; the only one downloadSetData writes */
	DL_ALBUM = 2,   /* the album it goes into */
	DL_CREATED = 3, /* the album was created by the download */
	DL_TYPE = 4,    /* the kind of content */
	DL_TMP_FILE = 5 /* the URL of the file being written, while the download runs */
};

/* The phases of a download, DownloadRequest::phase (downloadSync). */
enum {
	PHASE_PREPARE = 0,
	PHASE_RECEIVE = 1,    /* the file is being received */
	PHASE_WAIT_TITLE = 2, /* waiting for downloadSetData(DL_TITLE, ...) */
	PHASE_INSTALL = 3,    /* the content goes into its album and the database */
	PHASE_DONE = 4,
	PHASE_FAILED = 5
};

/* Result of a download, DownloadLocalData::state. */
enum {
	DOWNLOAD_NONE = 0, /* running, not started, or already taken by downloadSync */
	DOWNLOAD_DONE = 1,
	DOWNLOAD_FAILED = 2
};

/* Job slots: m_str[0] the URL, m_ptr[0] the DownloadRequest. The m_int slots are below. */
enum {
	DL_JOB_RESPONSE = 0, /* the result of the download: HTTP_OK or an error */
	DL_JOB_RECEIVED = 1, /* the bytes received */
	DL_JOB_SIZE = 2      /* the size of the file */
};

/* The HTTP status of a download that went well, also used for the copy of a local file. */
#define HTTP_OK 200

/* The space the content partition has to keep free besides the downloaded file. */
#define FREE_SPACE_MARGIN 0x10000000

/* The block of a copy from a local file. */
#define COPY_BLOCK 1024

/* What a download gives to the script. */
struct DownloadData {
	/* 0x00 */ string title;
	/* 0x04 */ string album;
	/* 0x08 */ string path; /* the installed file */
	/* 0x0C */ bool created; /* the album was created by the download */
	/* 0x10 */ int type;     /* the kind of content */

	DownloadData() : created(false), type(0) {}
}; /* size = 0x14 */

/* A download in progress, m_ptr[0] of its job; shared with the thread under the mutex. */
struct DownloadRequest {
	/* 0x000 */ char content_type[256]; /* of the HTTP response */
	/* 0x100 */ int phase;              /* PHASE_* */
	/* 0x108 */ unsigned long long free_size; /* of the content partition */
	/* 0x110 */ int abort;              /* stops the copy of a local file (Abort) */
	/* 0x114 */ string tmp_file;        /* the file being written */
	/* 0x118 */ DownloadData info;

	DownloadRequest() : phase(PHASE_PREPARE), free_size(0), abort(0) { content_type[0] = 0; }
}; /* size = 0x130 */

/* Per-script state of the module, user data "_DWN" of the script. */
struct DownloadLocalData {
	/* 0x00 */ thJob *thread; /* the download job, until it has finished */
	/* 0x04 */ string url;
	/* 0x08 */ int state;    /* DOWNLOAD_*; downloadSync takes it and sets DOWNLOAD_NONE */
	/* 0x0C */ int response; /* the result of the download: HTTP_OK or an error */
	/* 0x10 */ DownloadData info;

	DownloadLocalData() : thread(0), state(DOWNLOAD_NONE), response(HTTP_OK) {}

	void ReleaseThread()
	{
		if (thread) {
			thread->abort();
			thread->release();
			thread = 0;
		}
	}

	~DownloadLocalData()
	{
		Abort();
		ReleaseThread();
	}

	/* Interrupts the download thread and tells the copy loop to stop. */
	void Abort()
	{
		if (thread && thread->m_tid) {
			cout << "abort download thread " << url << endl;
			pthread_kill(thread->m_tid, SIGUSR1);
			DownloadRequest *req = (DownloadRequest *)thread->m_ptr[0];
			if (req)
				req->abort = 1;
		}
	}
}; /* size = 0x24 */

/* Scoped lock on the mutex of the module. */
class Lock {
public:
	Lock(pthread_mutex_t *m) : m_mutex(m) { pthread_mutex_lock(m_mutex); }
	~Lock() { pthread_mutex_unlock(m_mutex); }

	pthread_mutex_t *m_mutex;
};

/* Guards the DownloadLocalData of the scripts and the DownloadRequest of the jobs. */
static pthread_mutex_t mutex;

/* The script that runs amx, user data "PSCR" of the AMX. */
static inline Script *AmxScript(AMX *amx)
{
	Script *s;

	amx_GetUserData(amx, TAG_PSCR, (void **)&s);
	return s;
}

static inline DownloadLocalData *AmxDownload(AMX *amx)
{
	return (DownloadLocalData *)AmxScript(amx)->GetUserData(TAG_DWN);
}

/* Delete callback of the user data: destroys the DownloadLocalData of the script. */
static void DownloadDelete(AMX *amx)
{
	DownloadLocalData *data = AmxDownload(amx);

	if (data)
		delete data;
}

/* Progress callback of the HTTP request: the bytes received and the length of the file, in the job. */
static void DownloadProgress(sceHTTPClient *client, long long n, sceHttpFileRequestArg *arg)
{
	thJob *job = (thJob *)arg->user_data;

	job->m_int[DL_JOB_RECEIVED] = sceHTTPGetTransferedBytes(client);
	job->m_int[DL_JOB_SIZE] = sceHTTPGetContentLength(client);
}

/* Entry points that bn resolves by name after dlopen (app/module.cpp). */
extern "C" void Init()
{
	pthread_mutex_init(&mutex, 0);
}

extern "C" void Exit()
{}

/*
 * First job callback (worker thread): downloads the URL m_str[0] (http:, https:, or a local file) into the temporary
 * file that download_LocalFileOpen prepares, waits for the title, installs the file and leaves the result in
 * DL_JOB_RESPONSE.
 */
static void DownloadRun(thJob *job)
{
	string url;
	DownloadRequest *req;
	bool http;
	int fd;
	int type;
	bool created;
	int (*write)(int, unsigned char *, unsigned int);
	int (*rewind)(int);
	int (*close)(int);
	int (*install)(const string &, const string &, const string &, string &, bool &, int);
	int (*remove)(const char *);
	unsigned long long free_size;
	int status;
	int ret;

	{
		Lock lock(&mutex);
		req = (DownloadRequest *)job->m_ptr[0];
		url = job->m_str[0];
	}
	if (strncasecmp(url.c_str(), "http:", 5) == 0 || strncasecmp(url.c_str(), "https:", 6) == 0)
		http = true;
	else if (strncasecmp(url.c_str(), "file:", 5) == 0) {
		http = false;
		url = url.substr(5);
	} else
		http = false;
	write = 0;
	rewind = 0;
	close = 0;
	install = 0;
	remove = 0;
	fd = 0;
	{
		Lock lock(&mutex);
		if (req->info.album.length() == 0) {
			ret = DL_ERR_NO_ALBUM;
			goto end;
		}
	}
	{
		string album;
		string tmp_file;

		{
			Lock lock(&mutex);
			album = req->info.album;
			tmp_file = req->tmp_file;
			type = req->info.type;
			created = req->info.created;
			free_size = req->free_size;
		}
		ret = download_LocalFileOpen(url, album, tmp_file, fd, type, created, write, rewind, close, install,
		    remove, free_size);
		{
			Lock lock(&mutex);
			req->info.album = album;
			req->tmp_file = tmp_file;
			req->info.type = type;
			req->info.created = created;
			req->free_size = free_size;
		}
		if (ret < 0)
			goto end;
	}
	if (http) {
		sceHttpFileRequestArg arg;
		int cookies;

		memset(&arg, 0, sizeof(arg));
		{
			Lock lock(&mutex);
			arg.user_data = (int)job;
			arg.done_flag = &cookies;
			arg.progress_cb = (int)DownloadProgress;
			arg.fd = fd;
			arg.write_cb = (int)write;
			arg.done_cb = (void (*)(int))rewind;
			req->phase = PHASE_RECEIVE;
			arg.ct_buf = req->content_type;
			arg.ct_len = sizeof(req->content_type);
		}
		HttpFile file;
		status = file.Request(url, 0, 0, &arg);
		if (cookies)
			file.save_cookie();
	} else {
		unsigned char buf[COPY_BLOCK];
		int src;
		int size;
		int n;
		int written;

		src = BBopenCPP(url.c_str(), O_RDONLY);
		if (src < 0) {
			printf("src file open error (%s)\n", url.c_str());
			status = DL_ERR_SRC_OPEN;
		} else {
			size = BBlseekCPP(src, 0, SEEK_END);
			BBlseekCPP(src, 0, SEEK_SET);
			if (size <= 0) {
				printf("src file lseek error (%s)\n", url.c_str());
				status = DL_ERR_SRC_SIZE;
			} else {
				{
					Lock lock(&mutex);
					job->m_int[DL_JOB_SIZE] = size;
					req->phase = PHASE_RECEIVE;
				}
				for (;;) {
					n = BBreadCPP(src, buf, COPY_BLOCK);
					if (n < 0) {
						printf("src file read error (%s)\n", url.c_str());
						status = DL_ERR_SRC_READ;
						goto copied;
					}
					written = write(fd, buf, n);
					if (written < n) {
						printf("dst file write error\n");
						status = DL_ERR_DST_WRITE;
						goto copied;
					}
					{
						Lock lock(&mutex);
						job->m_int[DL_JOB_RECEIVED] += written;
						if (req->abort) {
							status = SCE_HTTP_ERR_ABORTED;
							goto copied;
						}
					}
					if (n < COPY_BLOCK) {
						status = HTTP_OK;
						goto copied;
					}
				}
			}
		}
copied:
		if (src >= 0)
			BBcloseCPP(src);
	}
	if (close)
		close(fd);
	fd = -1;
	if (status == HTTP_OK) {
		int size;

		{
			Lock lock(&mutex);
			req->phase = PHASE_WAIT_TITLE;
		}
		printf("now waiting for set titile.\n");
		for (;;) {
			{
				Lock lock(&mutex);
				if (req->phase != PHASE_WAIT_TITLE)
					break;
			}
			usleep(100000);
		}
		printf("set titile.\n");
		{
			Lock lock(&mutex);
			req->phase = PHASE_INSTALL;
			size = job->m_int[DL_JOB_SIZE];
		}
		if (install) {
			string tmp_file;
			string title;
			string album;
			string path;
			bool created;

			{
				Lock lock(&mutex);
				tmp_file = req->tmp_file;
				title = req->info.title;
				album = req->info.album;
				path = req->info.path;
				created = req->info.created;
			}
			ret = install(tmp_file, title, album, path, created, size);
			{
				Lock lock(&mutex);
				req->tmp_file = tmp_file;
				req->info.title = title;
				req->info.album = album;
				req->info.path = path;
				req->info.created = created;
			}
			if (ret < 0)
				goto end;
		}
		ret = HTTP_OK;
	} else {
		printf("Downloader : error %d\n", status);
		string tmp_file;

		{
			Lock lock(&mutex);
			tmp_file = req->tmp_file;
		}
		remove(tmp_file.c_str());
		ret = status;
	}
end:
	if (fd > 0 && close)
		close(fd);
	{
		Lock lock(&mutex);
		job->m_int[DL_JOB_RESPONSE] = ret;
	}
	{
		Lock lock(&mutex);
		printf("Downloader : finished. ret = %d\n", job->m_int[DL_JOB_RESPONSE]);
		if (job->m_int[DL_JOB_RESPONSE] == HTTP_OK)
			req->phase = PHASE_DONE;
		else
			req->phase = PHASE_FAILED;
	}
}

/*
 * Second job callback (main thread, once the download is over; user is the AMX): stores the result and the data of
 * the download in the DownloadLocalData of the script and ends the job.
 */
static bool DownloadDone(thJob *job, void *user)
{
	Lock lock(&mutex);
	DownloadRequest *req = (DownloadRequest *)job->m_ptr[0];
	DownloadLocalData *data = AmxDownload((AMX *)user);
	int response = job->m_int[DL_JOB_RESPONSE];

	data->state = response == HTTP_OK ? DOWNLOAD_DONE : DOWNLOAD_FAILED;
	data->response = response;
	data->info = req->info;
	data->ReleaseThread();
	return true;
}

/* Third job callback (when the job is deleted): frees the request. */
static void DownloadFree(thJob *job)
{
	DownloadRequest *req = (DownloadRequest *)job->m_ptr[0];

	if (req)
		delete req;
}

/*
 * downloadStart(url[], title[], album[]): starts downloading url into the album album, with the title title, in a
 * job thread. A download still running for the script is aborted.
 */
static cell AMX_NATIVE_CALL n_downloadStart(AMX *amx, cell *params)
{
	Lock lock(&mutex);
	DownloadLocalData *data = new DownloadLocalData;
	DownloadLocalData *old = (DownloadLocalData *)AmxScript(amx)->SetUserData(TAG_DWN, data);

	if (old)
		delete old;
	AmxScript(amx)->SetCallback(Script::CALLBACK_ON_DESTROY, TAG_DWN, DownloadDelete);
	data->url = CellToString(amx, params[1]);
	cout << "downloadStart : " << data->url << endl;
	if (data->url.length() == 0)
		return 0;

	DownloadRequest *req = new DownloadRequest;

	req->info.title = CellToString(amx, params[2]);
	req->info.album = CellToString(amx, params[3]);
	data->thread = new thJob(amx, DownloadRun, DownloadDone, DownloadFree);
	data->thread->m_name = "downloadStart";
	data->thread->m_str[0] = data->url;
	data->thread->m_ptr[0] = req;
	data->thread->start();
	return 0;
}

/*
 * downloadSync(&phase, &received, &size, &space): the progress of the download; space is 0 when the content
 * partition has no room for the file. Returns 0 while it runs, 1 when it is done, -1 when it failed
 * (downloadGetError), was never started or its result was already taken.
 */
static cell AMX_NATIVE_CALL n_downloadSync(AMX *amx, cell *params)
{
	Lock lock(&mutex);
	DownloadLocalData *data = AmxDownload(amx);
	DownloadRequest *req = data && data->thread ? (DownloadRequest *)data->thread->m_ptr[0] : 0;
	cell phase = PHASE_PREPARE;
	cell received = 0;
	cell size = 0;
	cell space = 1;
	cell *addr;

	if (data && data->thread) {
		if (req)
			phase = req->phase;
		received = data->thread->m_int[DL_JOB_RECEIVED];
		size = data->thread->m_int[DL_JOB_SIZE];
	}
	if (req && req->phase > PHASE_PREPARE && req->free_size < size + FREE_SPACE_MARGIN) {
		printf("Downloader : not enough hdd space  %d + margin > %d\n", size, (int)req->free_size);
		space = 0;
	}
	if (amx_GetAddr(amx, params[1], &addr) == AMX_ERR_NONE)
		*addr = phase;
	if (amx_GetAddr(amx, params[2], &addr) == AMX_ERR_NONE)
		*addr = received;
	if (amx_GetAddr(amx, params[3], &addr) == AMX_ERR_NONE)
		*addr = size;
	if (amx_GetAddr(amx, params[4], &addr) == AMX_ERR_NONE)
		*addr = space;
	if (data == 0)
		return -1;
	if (data->thread)
		return 0;
	if (data->state != DOWNLOAD_DONE) {
		cout << "ERROR : cannot download " << data->url << endl;
		cout << "response = " << data->response << endl;
		data->state = DOWNLOAD_NONE;
		return -1;
	}
	data->state = DOWNLOAD_NONE;
	return 1;
}

/* downloadGetError(): the result of the last download, HTTP_OK or an error. */
static cell AMX_NATIVE_CALL n_downloadGetError(AMX *amx, cell *params)
{
	Lock lock(&mutex);
	DownloadLocalData *data = AmxDownload(amx);

	if (data == 0) {
		amx_RaiseError(amx, AMX_ERR_NATIVE);
		return 0;
	}
	return data->response;
}

/* downloadAbort(): aborts the download. */
static cell AMX_NATIVE_CALL n_downloadAbort(AMX *amx, cell *params)
{
	Lock lock(&mutex);
	DownloadLocalData *data = AmxDownload(amx);

	if (data == 0) {
		amx_RaiseError(amx, AMX_ERR_NATIVE);
		return 0;
	}
	data->Abort();
	return 0;
}

/* downloadSuspend(suspend): stops (suspend true) or resumes the download thread. */
static cell AMX_NATIVE_CALL n_downloadSuspend(AMX *amx, cell *params)
{
	Lock lock(&mutex);
	DownloadLocalData *data = AmxDownload(amx);

	if (data == 0) {
		amx_RaiseError(amx, AMX_ERR_NATIVE);
		return 0;
	}
	if (data->thread && data->thread->m_tid) {
		if (params[1]) {
			printf("Downloader : suspended.\n");
			pthread_kill(data->thread->m_tid, SIGSTOP);
		} else {
			printf("Downloader : resumed.\n");
			pthread_kill(data->thread->m_tid, SIGCONT);
		}
	}
	return 0;
}

/*
 * downloadGetData(what, buf[], maxlength): copies the item what (DL_*) of the download into buf, as a packed string
 * cut short to fit maxlength cells, or as a number in buf[0].
 */
static cell AMX_NATIVE_CALL n_downloadGetData(AMX *amx, cell *params)
{
	Lock lock(&mutex);
	DownloadLocalData *data = AmxDownload(amx);

	if (data == 0) {
		amx_RaiseError(amx, AMX_ERR_NATIVE);
		return 0;
	}

	int is_string = 0;
	string str;
	cell value = 0;
	DownloadRequest *req;

	switch (params[1]) {
	case DL_FILE:
		is_string = 1;
		{
			BBUrl url;

			url.setPathString(data->info.path);
			str = url.getUrlString();
		}
		break;
	case DL_TITLE:
		is_string = 1;
		str = data->info.title;
		break;
	case DL_ALBUM:
		is_string = 1;
		str = data->info.album;
		break;
	case DL_CREATED:
		value = data->info.created;
		break;
	case DL_TYPE:
		if (data->thread && data->thread->m_ptr[0])
			value = ((DownloadRequest *)data->thread->m_ptr[0])->info.type;
		else
			value = data->info.type;
		break;
	case DL_TMP_FILE:
		if (data->thread && (req = (DownloadRequest *)data->thread->m_ptr[0]) != 0) {
			is_string = 1;

			BBUrl url;

			url.setPathString(req->tmp_file);
			str = url.getUrlString();
		}
		break;
	default:
		amx_RaiseError(amx, AMX_ERR_NATIVE);
		return 0;
	}
	if (is_string) {
		cell *dest;

		if (params[3] * sizeof(cell) < str.length() + 1)
			str = str.substr(0, params[3] * sizeof(cell) - 1);
		if (!amx_addr_ok(amx, params[2], str.length() + params[2])) {
			amx_RaiseError(amx, AMX_ERR_MEMACCESS);
			return 0;
		}
		amx_GetAddr(amx, params[2], &dest);
		amx_SetString(dest, (char *)str.c_str(), 1);
	} else {
		cell *dest;

		if (amx_GetAddr(amx, params[2], &dest) == AMX_ERR_NONE)
			*dest = value;
	}
	return 0;
}

/* downloadSetData(what, value[]): sets the title (DL_TITLE) of a download waiting for it, which then goes on. */
static cell AMX_NATIVE_CALL n_downloadSetData(AMX *amx, cell *params)
{
	Lock lock(&mutex);
	DownloadLocalData *data = AmxDownload(amx);

	if (data && params[1] == DL_TITLE) {
		if (data->thread) {
			DownloadRequest *req = (DownloadRequest *)data->thread->m_ptr[0];

			if (req && req->phase == PHASE_WAIT_TITLE) {
				string title = CellToString(amx, params[2]);

				req->info.title = title;
				req->phase = PHASE_INSTALL;
			}
		}
		return 0;
	}
	amx_RaiseError(amx, AMX_ERR_NATIVE);
	return 0;
}

AMX_NATIVE_INFO FuncTable[] = {
	{ "downloadStart", n_downloadStart },
	{ "downloadSync", n_downloadSync },
	{ "downloadGetError", n_downloadGetError },
	{ "downloadSuspend", n_downloadSuspend },
	{ "downloadAbort", n_downloadAbort },
	{ "downloadGetData", n_downloadGetData },
	{ "downloadSetData", n_downloadSetData },
	{ 0, 0 },
};
