/*
 * The ISP settings module (/opt0/bn/modules/ispconf.so): the Small natives "ispConf*", which download the settings
 * of an ISP through DNAS and install them in /opt0/bn/sysconf on a thread of the module.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <signal.h>
#include <pthread.h>
#include <semaphore.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <iostream.h>
#include <string>
#include "amx.h"
#include "ui/navimenu.h"
#include "fs/bbfile.h"
#include "http/httpfile.h"
#include "dnas/dnas_err.h"
#include "dnas/scednas2.h"
#include "lib/resuid.h"
#include "lib/scepfsd.h"
#include "natives/xmlextension.h"
#include "script/script_abort_entry.h"
#include <vector>
#include <map>

/* The settings of the ISP, from the downloaded file of the ISP. */
typedef struct {
	/* 0x00 */ string id;
	/* 0x04 */ string user; /* the user and password of the server of the configuration file */
	/* 0x08 */ string password;
	/* 0x0C */ string url; /* the configuration file */
} ISP_INFO; /* size = 0x10 */

/* The DNAS slots of an ISP, from its slot file. */
typedef struct {
	/* 0x00 */ int count;
	/* 0x04 */ int pos;   /* the slots read so far */
	/* 0x08 */ int *slot; /* the ids of the data that make up the file of the ISP */
} DNAS_SLOT; /* size = 0xC */

/* The results of __get_error, for an error page sent by the configuration server. */
enum {
	ISPCONF_ERR_SERVER_80 = -40000,  /* the page holds the error -80 */
	ISPCONF_ERR_SERVER_82 = -40001,  /* the page holds the error -82 */
	ISPCONF_ERR_SERVER = -40002,     /* any other page */
	ISPCONF_ERR_BAD_REQUEST = -40003 /* the page holds the status 400 */
};

/* The size of the buffer of the data downloaded from the DNAS slots. */
#define DNAS_DATA_SIZE 0x19000

/* The pass phrase and the encrypted authentication data of the DNAS server of the ISP settings. */
static unsigned char pass_phrase[8] = {
#include "../../../assets/modules/ispconf/pass_phrase.inc"
};
static unsigned char encrypted_auth_data[65856] = {
#include "../../../assets/modules/ispconf/encrypted_auth_data.inc"
};

static const char *_system_url = "/opt0/bn/sysconf/BNUPDATE"; /* the file of the system update server (SYSTEM) */
static const char *_text_html = "text/html"; /* the content type of an error page */
static const char *_ispch_path = "/opt0/bn/sysconf/ispch";
static const char *_script_keys_path = "/opt0/bn/sysconf/SCRIPT_KEYS";
static const char *_server_id_path = "/opt0/bn/sysconf/SERVER_ID";

static ISP_INFO isp;
static string config_icon; /* ICON of the configuration file */
static map<string, string> isp_values;
static vector<string> script_keys; /* written to _script_keys_path */
static vector<string> server_ids;  /* written to _server_id_path */
static DNAS_SLOT dnas;

/* The thread of the module, which runs one operation (cmd_func) at a time. */
static pthread_t cmd_tid;
static int cmd_started;        /* cmd_tid is a thread, to join at the end */
static sem_t cmd_sem;          /* posted for each operation */
static int (*cmd_func)(void *); /* the operation that runs, 0 when idle */
static int cmd_alive;          /* the thread loops while it is set */
static volatile int cmd_dead;  /* the thread did not start or stopped at its start: no operation runs */
static int cmd_rslt;           /* the result of the last operation */
static void *cmd_arg;          /* the argument of cmd_func */
static int cmd_abort;          /* set by ispConfCancel: the DNAS download is aborted */
static HttpFile *http_file;         /* the HTTP request that runs, 0 when none */
static volatile int cmd_total; /* the steps of ispConfInstall */
static volatile int cmd_done;  /* the steps done so far */

/*
 * The thread cannot run operations: refuses the next ones. An operation accepted before is left in cmd_func, where
 * ispConfSync and ispConfCancel ignore it.
 */
static void *_thread_failed()
{
	cmd_rslt = -1;
	cmd_dead = 1;
	return NULL;
}

/*
 * The thread of the module: switches to root, runs the operations of _send_command until Exit, then restores the user
 * ids.
 */
static void *_thread_main(void *)
{
	uid_t ruid, euid, suid;
	int ret;

	ret = getresuid(&ruid, &euid, &suid);
	if (ret == 0)
		ret = setresuid(0, 0, 0);
	if (ret < 0)
		return _thread_failed();
	nice(15);
	while (cmd_alive) {
		sem_wait(&cmd_sem);
		if (cmd_func != 0) {
			cmd_rslt = cmd_func(cmd_arg);
			cmd_func = 0;
		}
	}
	setresuid(ruid, euid, suid);
	return NULL;
}

/*
 * Removes the files of the settings of the ISPs: the files of _ispch_path, which is created if it does not exist,
 * _script_keys_path and _server_id_path. Returns 0, or the error of BBmkdirCPP.
 */
static int _clear_isp()
{
	struct stat st;
	struct dirent *ent;
	int ret, dir;

	ret = BBlstatCPP(_ispch_path, &st);
	if (ret < 0) {
		ret = BBmkdirCPP(_ispch_path, 0777);
		if (ret < 0)
			return ret;
	} else {
		dir = BBopendirCPP(_ispch_path);
		if (dir >= 0) {
			while ((ent = BBreaddirCPP(dir)) != NULL) {
				if (strcmp(ent->d_name, ".") == 0)
					continue;
				if (strcmp(ent->d_name, "..") == 0)
					continue;
				string path = string(_ispch_path) + "/" + ent->d_name;
				BBremoveCPP(path.c_str());
			}
			BBclosedirCPP(dir);
		}
	}
	BBremoveCPP(_script_keys_path);
	BBremoveCPP(_server_id_path);
	return ret;
}

/*
 * Writes the file of the ISP in _ispch_path, named after its ID: the line of the ID, then the pairs of isp_values.
 * Returns 0 or -1.
 */
static int _write_isp()
{
	int fd, ret;

	ret = -1;
	string str = string(_ispch_path) + "/" + isp.id;
	fd = BBopenCPP(str.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0664);
	if (fd >= 0) {
		str = string("ID=") + isp.id + "\r\n";
		if (BBwriteCPP(fd, str.c_str(), str.length()) == str.length()) {
			for (map<string, string>::iterator it = isp_values.begin();; it++) {
				if (it == isp_values.end()) {
					ret = 0;
					break;
				}
				str = (*it).first + "=" + (*it).second + "\r\n";
				if (BBwriteCPP(fd, str.c_str(), str.length()) != str.length())
					break;
			}
		}
		BBcloseCPP(fd);
	}
	return ret;
}

/* Writes the strings of list to the file path, one per line; returns 0 or -1. */
static int _write_list(const char *path, vector<string> &list)
{
	vector<string>::iterator it;
	int fd, ret;

	ret = -1;
	fd = BBopenCPP(path, O_WRONLY | O_CREAT | O_TRUNC, 0664);
	if (fd >= 0) {
		for (it = list.begin();; it++) {
			if (it == list.end()) {
				ret = 0;
				break;
			}
			string str = *it + "\r\n";
			if (BBwriteCPP(fd, str.c_str(), str.length()) != str.length())
				break;
		}
		BBcloseCPP(fd);
	}
	return ret;
}

/*
 * Decodes the base64 text of buf in place, up to the first character that is not of the alphabet, and stores the
 * size of the result in size. Returns the number of characters decoded.
 */
static int _decode_base64(char *buf, int *size)
{
	char *src, *dst;
	int shift, prev, c, v;

	dst = src = buf;
	shift = 0;
	for (;;) {
		c = *src;
		if (c >= 'A' && c <= 'Z')
			v = c - 'A';
		else if (c >= 'a' && c <= 'z')
			v = c - 'a' + 26;
		else if (c >= '0' && c <= '9')
			v = c - '0' + 52;
		else if (c == '+')
			v = 62;
		else if (c == '/')
			v = 63;
		else
			v = -1;
		if (v < 0)
			break;
		if (shift != 0)
			*dst++ = prev << shift | v >> (6 - shift);
		prev = v;
		src++;
		shift = (shift + 2) & 7;
	}
	*size = dst - buf;
	return src - buf;
}

/* Returns the index of key in the table of n keys, -1 if it is not there. */
static int _find_id(const char *key, const char **tbl, int n)
{
	int i;

	for (i = 0; i < n; i++) {
		if (strcmp(key, tbl[i]) == 0)
			return i;
	}
	return -1;
}

/*
 * Parses the lines "key=value" of buf: for each key of the table of n keys, calls its function on the value, and
 * keeps the other keys in isp_values. Returns -1 at the first function that fails, 0 otherwise.
 */
static int _parse_main(char *buf, const char **tbl, int (**func)(const char *), int n)
{
	char *line;
	char *key;
	int id;

	while ((line = strsep(&buf, "\r\n")) != NULL) {
		key = strsep(&line, "=");
		if (key == NULL || line == NULL)
			continue;
		id = _find_id(key, tbl, n);
		if (id >= 0) {
			if (func[id](line) < 0)
				return -1;
		} else {
			isp_values[key] = line;
		}
	}
	return 0;
}

/* COUNT=: allocates the slots, cleared; returns -1 if there are none. */
static int _func_dnas_count(const char *value)
{
	int ret;

	if (atoi(value) <= 0)
		return -1;
	free(dnas.slot);
	dnas.count = atoi(value);
	dnas.pos = 0;
	dnas.slot = (int *)malloc(dnas.count * sizeof(int));
	if (dnas.slot == NULL) {
		ret = SCE_HTTP_ERR_NOMEM;
	} else {
		memset(dnas.slot, 0, dnas.count * sizeof(int));
		ret = 0;
	}
	return ret;
}

/* SLOT=: the next slot; the ones beyond COUNT are ignored, and -1 is returned before COUNT. */
static int _func_dnas_slot(const char *value)
{
	if (dnas.slot != NULL) {
		if (dnas.pos < dnas.count)
			dnas.slot[dnas.pos++] = atoi(value);
		return 0;
	}
	return -1;
}

/* Parses the DNAS file. */
static int _parse_dnas(char *buf)
{
	static const char *tbl[] = { "COUNT", "SLOT" };
	static int (*func[])(const char *) = { _func_dnas_count, _func_dnas_slot };

	return _parse_main(buf, tbl, func, 2);
}

/*
 * SYSTEM=: the contents of the BNUPDATE file in base64, decoded in place and written to _system_url. Returns the bytes
 * written, -1 if the file cannot be opened, 0 if the value is empty.
 */
static int _func_isp_sysurl(const char *value)
{
	int size, fd, ret;

	ret = _decode_base64((char *)value, &size);
	if (ret > 0) {
		fd = open(_system_url, O_WRONLY | O_CREAT | O_TRUNC, 0664);
		if (fd >= 0) {
			ret = write(fd, value, size);
			close(fd);
		} else {
			ret = -1;
		}
	}
	return ret;
}

/*
 * SERVER=key,host: adds "host,key" to script_keys, the line in which bn looks up the script key of a host
 * (bnEnumSysconf, src/app/bnsysconf.cpp).
 */
static int _func_isp_server(const char *value)
{
	char *key;

	key = strsep((char **)&value, ",");
	if (key == NULL)
		return -1;
	script_keys.push_back(string(value) + "," + key);
	return 0;
}

/* SERVER_ID=name,value: adds "name,value" to server_ids, a replace word of the pages (XmlExtension_UpdateReplaceWord). */
static int _func_isp_server_id(const char *value)
{
	char *key;

	key = strsep((char **)&value, ",");
	if (key == NULL)
		return -1;
	server_ids.push_back(string(key) + "," + value);
	return 0;
}

static int _func_isp_id(const char *value)
{
	isp.id = value;
	return 0;
}

static int _func_isp_user(const char *value)
{
	isp.user = value;
	return 0;
}

static int _func_isp_password(const char *value)
{
	isp.password = value;
	return 0;
}

static int _func_isp_url(const char *value)
{
	isp.url = value;
	return 0;
}

/* Parses the file of the ISP. */
static int _parse_isp(char *buf)
{
	static const char *tbl[] = { "SYSTEM", "ID", "USER", "PASSWORD", "URL", "SERVER", "SERVER_ID" };
	static int (*func[])(const char *) = { _func_isp_sysurl, _func_isp_id, _func_isp_user, _func_isp_password,
		_func_isp_url, _func_isp_server, _func_isp_server_id };

	return _parse_main(buf, tbl, func, 7);
}

static int _func_config_icon(const char *value)
{
	config_icon = value;
	return 0;
}

/* Parses the configuration file. */
static int _parse_config(char *buf)
{
	static const char *tbl[] = { "ICON" };
	static int (*func[])(const char *) = { _func_config_icon };

	return _parse_main(buf, tbl, func, 1);
}

/* Returns the ISPCONF_ERR_* result of the error page body of len bytes, which holds an error number. */
static int __get_error(const void *body, int len)
{
	char buf[16];

	if (len < (int)sizeof(buf) - 1) {
		memcpy(buf, body, len);
		buf[len] = '\0';
		switch (strtol(buf, NULL, 10)) {
		case 400:
			return ISPCONF_ERR_BAD_REQUEST;
		case -80:
			return ISPCONF_ERR_SERVER_80;
		case -82:
			return ISPCONF_ERR_SERVER_82;
		}
	}
	return ISPCONF_ERR_SERVER;
}

/*
 * Downloads the configuration file from url, decodes it with Script__Abort and parses it. 401/407 retry once with
 * user and pass. Returns the HTTP status, the result of an error page, or a negative result of the decoding or the
 * parsing.
 */
static int _download_config(const char *url, const char *user, const char *pass)
{
	const char *auth_user = NULL;
	const char *auth_pass = NULL;
	int ret = SCE_HTTP_ERR_NOMEM;
	char ctype[128];
	sceHttpFileRequestArg arg;
	int done;
	int size;
	char *buf;
	HttpFile *req;
	int status;

	http_file = new HttpFile;
	if (http_file != NULL) {
retry:
		ctype[0] = '\0';
		memset(&arg, 0, sizeof(arg));
		arg.no_accept = 0;
		arg.done_flag = &done;
		arg.user = (char *)auth_user;
		arg.pass = (char *)auth_pass;
		arg.keep_resp = 1;
		arg.ct_buf = ctype;
		arg.ct_len = sizeof(ctype);
		status = ret = http_file->Request(url, 0, 0, &arg);
		if (ret == 200) {
			if (strncmp(ctype, _text_html, strlen(_text_html)) != 0) {
				buf = (char *)malloc(arg.length + 1);
				if (buf != NULL) {
					memcpy(buf, (void *)arg.body, arg.length);
					ret = Script__Abort(arg.length, buf, &size);
					if (ret >= 0) {
						buf[size] = '\0';
						ret = _parse_config(buf);
						if (ret >= 0)
							ret = status;
						cmd_done++;
					}
					free(buf);
				} else {
					ret = SCE_HTTP_ERR_NOMEM;
				}
			} else {
				ret = __get_error((void *)arg.body, arg.length);
			}
		} else if (ret == 401 || ret == 407) {
			if (auth_user == NULL && auth_pass == NULL && user != NULL && pass != NULL) {
				auth_user = user;
				auth_pass = pass;
				goto retry;
			}
		}
		req = http_file;
		http_file = NULL;
		delete req;
	}
	return ret;
}

/* The steps of _download_dnas. */
enum {
	DNAS_STEP_END,
	DNAS_STEP_INIT,     /* sceDNAS2Init */
	DNAS_STEP_SHUTDOWN, /* sceDNAS2Shutdown, or a new request after a retry */
	DNAS_STEP_REQUEST,  /* sceDNAS2AuthDataDownload */
	DNAS_STEP_WAIT      /* the status, until the download ends */
};

/*
 * Downloads the data of the DNAS ID slot into buf, authenticating with the pass phrase and the authentication data. Returns the
 * size of the data, or DNAS_RESULT of the DNAS error.
 */
static int _download_dnas(void *buf, int slot, void *phrase, int phrase_len, void *auth, int auth_len)
{
	DNAS2DownloadReq req;
	DnasAuthWork w;
	int size;
	int retry = 0;
	int ret, state;

	if ((ret = scepfsInit()) < 0)
		return ret;
	state = DNAS_STEP_INIT;
	do {
		switch (state) {
		case DNAS_STEP_INIT:
			memset(&w.param, 0, sizeof(w.param));
			w.param.flags = 1;
			w.param.pass_phrase = (char *)phrase;
			w.param.pass_phrase_len = phrase_len;
			w.param.auth_data = auth;
			w.param.auth_data_len = auth_len;
			ret = sceDNAS2Init(&w.param, 48, 0x8000, 0, 0);
			if (ret < 0)
				state = DNAS_STEP_END;
			else
				state = DNAS_STEP_REQUEST;
			break;
		case DNAS_STEP_REQUEST:
			memset(&req, 0, sizeof(req));
			req.slot = slot;
			req.buf = buf;
			req.size = &size;
			ret = sceDNAS2AuthDataDownload(&req);
			if (ret < 0)
				state = DNAS_STEP_SHUTDOWN;
			else
				state = DNAS_STEP_WAIT;
			break;
		case DNAS_STEP_WAIT:
			memset(&w.status, 0, sizeof(w.status));
			if ((ret = sceDNAS2GetStatus(&w.status)) >= 0 && w.status.code != SCE_DNAS2_STATUS_DONE
			    && w.status.code != SCE_DNAS2_STATUS_DATA_READY) {
				if (w.status.code == SCE_DNAS2_STATUS_ERROR
				    && w.status.sub_code == SCE_DNAS_ERR_DIFFERENT_HDD) {
					retry = 1;
				} else if (w.status.code == SCE_DNAS2_STATUS_ERROR
				    || w.status.code == SCE_DNAS2_STATUS_NET_ERROR) {
					ret = w.status.sub_code;
				} else if (w.status.code == SCE_DNAS2_STATUS_STOPPED) {
					ret = SCE_DNAS_ERR_ABORTED;
				} else {
					if (cmd_abort) {
						sceDNAS2Abort();
						cmd_abort = 0;
					} else {
						usleep(63);
					}
					break;
				}
			}
			/* the end of the wait continues as DNAS_STEP_SHUTDOWN */
		case DNAS_STEP_SHUTDOWN:
			if (retry) {
				retry = 0;
				state = DNAS_STEP_REQUEST;
			} else {
				sceDNAS2Shutdown();
				state = DNAS_STEP_END;
			}
			break;
		}
	} while (state != DNAS_STEP_END);
	if (ret >= 0)
		cmd_done++;
	scepfsExit();
	return ret < 0 ? DNAS_RESULT(ret) : size;
}

/* The steps of _download_isp. */
enum {
	ISP_STEP_END,
	ISP_STEP_DECODE_AUTH, /* the authentication data of the slots */
	ISP_STEP_FREE_AUTH,
	ISP_STEP_FREE_BUF,
	ISP_STEP_ALLOC_BUF, /* the buffer of the data of the slots */
	ISP_STEP_SLOTS,     /* the data of the slots, one per step */
	ISP_STEP_FILE       /* the file of the ISP, with the authentication data of the slots */
};

/*
 * Downloads the file of the ISP: the data of the count DNAS slots, decoded with Script__Abort, are the pass phrase and
 * the authentication data of the DNAS data 0, which decoded is the file. Frees slot.
 */
static int _download_isp(int count, int *slot)
{
	char *auth, *buf, *p;
	int auth_size;
	int size;
	int len = sizeof(encrypted_auth_data);
	int i, ret, state;

	BBFileAccessExitCPP();
	state = ISP_STEP_DECODE_AUTH;
	do {
		switch (state) {
		case ISP_STEP_DECODE_AUTH:
			auth = (char *)malloc(len);
			if (auth != NULL) {
				memcpy(auth, encrypted_auth_data, len);
				ret = Script__Abort(len, auth, &auth_size);
				if (ret < 0)
					state = ISP_STEP_FREE_AUTH;
				else
					state = ISP_STEP_ALLOC_BUF;
			} else {
				ret = SCE_HTTP_ERR_NOMEM;
				state = ISP_STEP_END;
			}
			break;
		case ISP_STEP_ALLOC_BUF:
			buf = (char *)malloc(DNAS_DATA_SIZE);
			if (buf != NULL) {
				p = buf;
				size = 0;
				i = 0;
				state = ISP_STEP_SLOTS;
			} else {
				ret = SCE_HTTP_ERR_NOMEM;
				state = ISP_STEP_FREE_AUTH;
			}
			break;
		case ISP_STEP_SLOTS:
			ret = _download_dnas(p, slot[i], pass_phrase, sizeof(pass_phrase), auth, auth_size);
			if (ret < 0) {
				state = ISP_STEP_FREE_BUF;
				break;
			}
			size += ret;
			if (++i >= count) {
				p = auth;
				auth = buf;
				buf = p;
				ret = Script__Abort(size, auth, &size);
				if (ret < 0) {
					state = ISP_STEP_FREE_BUF;
				} else {
					auth_size = size - sizeof(pass_phrase);
					state = ISP_STEP_FILE;
				}
			} else {
				p += ret;
			}
			break;
		case ISP_STEP_FILE:
			ret = _download_dnas(buf, 0, auth, sizeof(pass_phrase), auth + sizeof(pass_phrase), auth_size);
			if (ret >= 0) {
				ret = Script__Abort(ret, buf, &size);
				if (ret >= 0) {
					buf[size] = '\0';
					ret = _parse_isp(buf);
				}
			}
			/* fall through */
		case ISP_STEP_FREE_BUF:
			free(buf);
			/* fall through */
		case ISP_STEP_FREE_AUTH:
			free(auth);
			state = ISP_STEP_END;
			break;
		}
	} while (state != ISP_STEP_END);
	BBFileAccessInitCPP();
	free(slot);
	return ret;
}

/* Forgets the settings of the last installation, which would mix with those of the next one. */
static void _reset()
{
	isp.id = isp.user = isp.password = isp.url = "";
	config_icon = "";
	isp_values.clear();
	script_keys.clear();
	server_ids.clear();
	memset(&dnas, 0, sizeof(dnas));
}

/*
 * Reads the slot file path into dnas: its contents, decoded with Script__Abort, are parsed by _parse_dnas. Returns 0
 * with at least one slot, or a negative error with none.
 */
static int _read_dnas_slot(const char *path)
{
	struct stat st;
	char *buf;
	int fd, ret, size;

	if ((ret = BBlstatCPP(path, &st)) >= 0) {
		buf = (char *)malloc(st.st_size + 1);
		if (buf != NULL) {
			if ((ret = fd = BBopenCPP(path, O_RDONLY)) >= 0) {
				if ((ret = BBreadCPP(fd, buf, st.st_size)) >= 0) {
					if ((ret = Script__Abort(ret, buf, &size)) >= 0) {
						buf[size] = '\0';
						ret = _parse_dnas(buf);
					}
				}
				BBcloseCPP(fd);
			}
			free(buf);
			if (ret >= 0 && dnas.slot == NULL)
				ret = -1;
			if (ret < 0) {
				free(dnas.slot);
				dnas.slot = NULL;
			}
		} else {
			ret = SCE_HTTP_ERR_NOMEM;
		}
	}
	return ret;
}

static int _remove_dnas_slot(const char *path)
{
	return BBremoveCPP(path);
}

/* Removes the file path if it exists. */
static int _remove_file(const char *path)
{
	struct stat st;
	int ret;

	ret = 0;
	if (lstat(path, &st) == 0)
		ret = remove(path);
	return ret;
}

/*
 * Starts func(arg) on the thread of the module; returns -1 while another operation runs, or when the thread cannot run
 * operations (ispConfSync then gives -1).
 */
static int _send_command(int (*func)(void *), void *arg)
{
	if (cmd_func != 0 || cmd_dead != 0)
		return -1;
	cmd_func = func;
	cmd_arg = arg;
	cmd_abort = 0;
	sem_post(&cmd_sem);
	return 0;
}

/* Entry points that bn resolves by name after dlopen (app/module.cpp). */
extern "C" void Init()
{
	NaviMenu::Enable(false);
	sem_init(&cmd_sem, 0, 0);
	cmd_alive = 1;
	cmd_func = 0;
	cmd_dead = 0;
	http_file = NULL;
	cmd_started = pthread_create(&cmd_tid, NULL, _thread_main, NULL) == 0;
	if (!cmd_started)
		_thread_failed();
}

extern "C" void Exit()
{
	cmd_alive = 0;
	sem_post(&cmd_sem);
	if (cmd_started)
		pthread_join(cmd_tid, NULL);
}

/* ispConfInit() */
static cell AMX_NATIVE_CALL _ispConfInit(AMX *amx, cell *params)
{
	return 0;
}

/* ispConfExit() */
static cell AMX_NATIVE_CALL _ispConfExit(AMX *amx, cell *params)
{
	return 0;
}

/*
 * Installs the ISP of the slot file arg: downloads the file of the ISP and its configuration file, writes the ISP
 * settings to /opt0/bn/sysconf and removes the slot file.
 */
static int _ispConfInstall_async(void *arg)
{
	const char *path = (const char *)arg;
	int ret;

	_reset();
	if ((ret = _read_dnas_slot(path)) < 0)
		return ret;
	if ((ret = _remove_file(_system_url)) < 0) {
		free(dnas.slot);
		return ret;
	}
	if ((ret = _clear_isp()) < 0) {
		free(dnas.slot);
		return ret;
	}
	cmd_total = dnas.count + 2;
	if ((ret = _download_isp(dnas.count, dnas.slot)) < 0)
		return ret;
	ret = _download_config(isp.url.c_str(), isp.user.empty() ? NULL : isp.user.c_str(),
	    isp.password.empty() ? NULL : isp.password.c_str());
	if (ret != 200)
		return ret;
	if ((ret = _write_isp()) < 0)
		return ret;
	if ((ret = _write_list(_script_keys_path, script_keys)) < 0)
		return ret;
	if ((ret = _write_list(_server_id_path, server_ids)) < 0)
		return ret;
	sync();
	if ((ret = _remove_dnas_slot(path)) < 0)
		return ret;
	XmlExtension_UpdateReplaceWord();
	return 0;
}

/* ispConfInstall(path[]) */
static cell AMX_NATIVE_CALL _ispConfInstall(AMX *amx, cell *params)
{
	static char name[256];
	cell *cstr;
	int len;

	if (cmd_func != 0) /* name is in use */
		return -1;
	if (amx_GetAddr(amx, params[1], &cstr) != AMX_ERR_NONE)
		return -1;
	if (amx_StrLen(cstr, &len) != AMX_ERR_NONE || len >= (int)sizeof(name))
		return -1;
	amx_GetString(name, cstr);
	cmd_done = 0;
	return _send_command(_ispConfInstall_async, name);
}

/* ispConfSync(&progress): 1 while the operation runs, with its progress in percent; else 0, with its result. */
static cell AMX_NATIVE_CALL _ispConfSync(AMX *amx, cell *params)
{
	cell *progress;
	int busy = cmd_func != 0 && cmd_dead == 0;

	if (amx_GetAddr(amx, params[1], &progress) != AMX_ERR_NONE)
		return busy;
	if (busy) {
		*progress = cmd_total != 0 ? cmd_done * 100 / cmd_total : 0;
	} else {
		*progress = cmd_rslt;
	}
	return busy;
}

/* ispConfCancel(): aborts the DNAS download, and interrupts the HTTP request that runs. */
static cell AMX_NATIVE_CALL _ispConfCancel(AMX *amx, cell *params)
{
	if (cmd_func != 0 && cmd_dead == 0) {
		cmd_abort = 1;
		if (http_file != NULL)
			pthread_kill(cmd_tid, SIGUSR1);
	}
	return 0;
}

AMX_NATIVE_INFO FuncTable[] = {
	{ "ispConfInit", _ispConfInit },
	{ "ispConfExit", _ispConfExit },
	{ "ispConfSync", _ispConfSync },
	{ "ispConfInstall", _ispConfInstall },
	{ "ispConfCancel", _ispConfCancel },
	{ 0, 0 },
};
