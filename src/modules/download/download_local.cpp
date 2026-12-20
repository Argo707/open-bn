/*
 * The local side of a download: the buffered writing of the temporary file, and the installation of the
 * downloaded movies and photos into the content partition and the media databases (movie.db and photo.db).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <pthread.h>
#include <list>
#include <string>
#include "fs/bbfile.h"
#include "thread/commandinfo.h"
#include "thread/thposixthread.h"
#include "app/bnmisc.h"
#include "app/stringutil.h"
#include "modules/download/download.h"

/*
 * DL_TRACE(val) formats the name and value of val into two buffers for a log and yields val; the formatting,
 * DL_TRACE_FMT, is empty in this build. DL_ASSERT(e) is a release assert: under NDEBUG e is only type-checked.
 */
#define DL_TRACE_FMT(name, value, val)
#define DL_TRACE(val) (*({ char dl_name_[64]; char dl_value_[64]; DL_TRACE_FMT(dl_name_, dl_value_, val); &(val); }))
#ifdef NDEBUG
#define DL_ASSERT(e) ((void) sizeof(e))
#else
#define DL_ASSERT(e) assert(e)
#endif

/* Case-insensitive compare of ext with pat, as ExtCmp in natives_play.cpp. */
static inline int ExtCmp(const string &ext, StringUtil pat)
{
	StringUtil head(ext);
	head.MakeUpper();
	pat.MakeUpper();
	return head.compare(pat);
}

/* Whether ext, as url_file_ext gives it, is no extension at all; unused. */
static inline int ExtNone(const string &ext)
{
	return ext == "";
}

#include "app/strutil.h"
#include "fs/thfileoperation.h"
#include "fs/thdbaccess.h"
#include "app/systemoptions.h"

/*
 * Blocks the signal sig while the object lives, so that the SIGUSR1 of an abort cannot interrupt the work on a
 * file. Every use in this file is a temporary, which unblocks the signal at once.
 */
class SignalBlock {
public:
	SignalBlock(int sig) : m_sig(sig)
	{
		sigemptyset(&m_set);
		sigaddset(&m_set, m_sig);
		pthread_sigmask(SIG_BLOCK, &m_set, &m_old);
	}
	~SignalBlock()
	{
		sigemptyset(&m_set);
		sigaddset(&m_set, m_sig);
		pthread_sigmask(SIG_UNBLOCK, &m_set, &m_old);
	}

	/* 0x000 */ sigset_t m_set;
	/* 0x080 */ sigset_t m_old;
	/* 0x100 */ int m_sig;
}; /* size = 0x104 */

/* content_attr of the rows of sce_movie: a movie, or an album. */
enum {
	MOVIE_ATTR_MOVIE = 0,
	MOVIE_ATTR_ALBUM = 128
};

/* content_type of the rows of sce_movie (CONTENT_* of moviedb.inc). */
enum {
	MOVIE_CONTENT_REAL = 0x103, /* RealMedia */
	MOVIE_CONTENT_PSS = 0x104   /* a .pss or .psm movie */
};

/* The columns of the rows of sce_movie and sce_photo (thDBAccess::getValue). */
enum {
	MOVIE_COL_URI = 3,
	MOVIE_COL_ALBUM_ID = 4,
	PHOTO_COL_ALBUM_URI = 5
};

/* table_version of the rows of sce_movie. */
#define MOVIE_TABLE_VERSION 512

/* An album holds at most MAX_MOVIES movies (MAX_ITEMS of moviedb.inc). */
#define MAX_MOVIES 999

/* An album holds at most MAX_PHOTOS photos, and a database at most MAX_ALBUMS albums (MAX_ITEMS of the .inc files). */
#define MAX_PHOTOS 999
#define MAX_ALBUMS 999

/* Data written to the local file, collected in sBuf and written in blocks of WRITE_BLOCK bytes. */
#define WRITE_BLOCK 0x10000

/* The buffers of an SQL statement and of a time stamp. */
#define SQL_SIZE 1024
#define STAMP_SIZE 64

/* Whether the last command run by db failed. */
#define DB_FAILED(db) ((db)->m_resultStatus != THDB_COMMAND_OK && (db)->m_resultStatus != THDB_TUPLES_OK)

unsigned int sBufSize = 0;
const char *ext_list_movie[] = { "pss", "psm", 0 };
int type_list_movie[] = { MOVIE_CONTENT_PSS, MOVIE_CONTENT_PSS, MOVIE_CONTENT_REAL, 0 }; /* REAL has no extension */
const char *ext_list_photo[] = { "jpg", "jpeg", "png", "gif", "tiff", "tif", "bmp", 0 };
unsigned char sBuf[0x14000] __attribute__((aligned(64)));

static string url_path(string url);
static string url_dir(string url);
static string url_file_name(string url);
static string url_file_ext(string url);
static string url_file_base(string url);
static int precheck_movie_db(const string &album, bool &created);
static int precheck_photo_db(const string &album, bool &created);
static int install_movie(const string &src, const string &title, const string &album, string &uri, bool &created,
    int size);
static int install_photo(const string &src, const string &title, const string &album, string &uri, bool &created,
    int size);
static int local_file_write(int fd, unsigned char *buf, unsigned int size);
static int local_file_rewind(int fd);
static int local_file_close(int fd);
static int local_file_remove(const char *path);
static int reset_dlcontents_tmp_dir();
static void local_time(time_t *t);

/*
 * Copies src into dst for a quoted SQL string, doubling its single quotes; a longer src is cut short to fit size
 * bytes. Returns 0, or -1 when a doubled quote leaves room only for the NUL.
 */
int replace_sql_str(char *dst, const char *src, int size)
{
	int len = strlen(src);
	int i;
	int j;

	for (i = 0, j = 0; i < len && j < size - 2; i++) {
		if (src[i] == '\'') {
			dst[j++] = '\'';
			dst[j++] = '\'';
		} else {
			dst[j++] = src[i];
		}
	}
	dst[j++] = 0;
	return j < size ? 0 : -1;
}

/*
 * Prepares the download of url into album: the kind of content (type) from the extension of url, the temporary
 * file (tmp_file, fd) and the functions that write and install it, the free space of the content partition
 * (free_size), and created when album is not in the database yet. Returns 0 or a negative error.
 */
int download_LocalFileOpen(const string &url, const string &album, string &tmp_file, int &fd, int &type, bool &created,
    int (*&write)(int, unsigned char *, unsigned int), int (*&rewind)(int), int (*&close)(int),
    int (*&install)(const string &, const string &, const string &, string &, bool &, int),
    int (*&remove)(const char *), unsigned long long &free_size)
{
	int movie;
	int photo;
	int ret;
	int i;

	sBufSize = 0;

	StringUtil ext = url_file_ext(url);

	movie = 0;
	for (i = 0; ext_list_movie[i] != 0; i++) {
		if (ExtCmp(ext, ext_list_movie[i]) == 0) {
			movie = 1;
			break;
		}
	}
	if (movie) {
		printf("Downloader : movie file.\n");
		SignalBlock(SIGUSR1); /* NOTE: bug: a temporary, the signal is unblocked at once */
		type = CONTENT_MOVIE;
		tmp_file = "pfs:__contents/dlcontents/tmp/" + url_file_name(url);
		write = local_file_write;
		rewind = local_file_rewind;
		close = local_file_close;
		install = install_movie;
		remove = local_file_remove;
		ret = BBgetPFSPartitionFreeSizeCPP("pfs:/__contents", &free_size);
		if (ret != 0) {
			printf("Downloader : BBgetPFSPartitionFreeSize failed. code = %d\n", ret);
			return ret;
		}
		ret = precheck_movie_db(album, created);
		if (ret != 0) {
			printf("Downloader : precheck_db failed. code = %d\n", ret);
			return ret;
		}
		ret = reset_dlcontents_tmp_dir();
		if (ret != 0) {
			printf("Downloader : reset_dlcontents_tmp_dir failed. code = %d\n", ret);
			return ret;
		}
		fd = BBopenCPP(tmp_file.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0664);
		if (fd < 0)
			return DL_ERR_TMP_FILE;
		return 0;
	}

	photo = 0;
	for (i = 0; ext_list_photo[i] != 0; i++) {
		if (ExtCmp(ext, ext_list_photo[i]) == 0) {
			photo = 1;
			break;
		}
	}
	if (photo) {
		printf("Downloader : photo file.\n");
		SignalBlock(SIGUSR1); /* NOTE: bug: a temporary, the signal is unblocked at once */
		type = CONTENT_PHOTO;
		tmp_file = "pfs:__contents/dlcontents/tmp/" + url_file_name(url);
		write = local_file_write;
		rewind = local_file_rewind;
		close = local_file_close;
		install = install_photo;
		remove = local_file_remove;
		ret = BBgetPFSPartitionFreeSizeCPP("pfs:/__contents", &free_size);
		if (ret != 0) {
			printf("Downloader : BBgetPFSPartitionFreeSize failed. code = %d\n", ret);
			return ret;
		}
		ret = precheck_photo_db(album, created);
		if (ret != 0) {
			printf("Downloader : precheck_db failed. code = %d\n", ret);
			return ret;
		}
		ret = reset_dlcontents_tmp_dir();
		if (ret != 0) {
			printf("Downloader : reset_dlcontents_tmp_dir failed. code = %d\n", ret);
			return ret;
		}
		fd = BBopenCPP(tmp_file.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0664);
		if (fd < 0)
			return DL_ERR_TMP_FILE;
		return 0;
	}
	return DL_ERR_FILE_TYPE;
}

/* url without its query ("?..."). */
static string url_path(string url)
{
	unsigned int pos = url.find_first_of("?");

	if (pos != string::npos)
		return url.substr(0, pos);
	return url;
}

/* The directory part of the path of url, before its last "/" ("noname" if it has none). */
static string url_dir(string url)
{
	string path = url_path(url);
	unsigned int pos = path.find_last_of("/");

	if (pos != string::npos)
		return path.substr(0, pos);
	return "noname";
}

/* The file name of the path of url, after its last "/" ("noname" if it has none). */
static string url_file_name(string url)
{
	string path = url_path(url);
	unsigned int pos = path.find_last_of("/");

	if (pos != string::npos)
		return path.substr(pos + 1);
	return "noname";
}

/* The extension of the file name of url, after its last "." ("" if it has none). */
static string url_file_ext(string url)
{
	string name = url_file_name(url);
	unsigned int pos = name.find_last_of(".");

	if (pos != string::npos)
		return name.substr(pos + 1);
	return "";
}

/* The file name of url without its extension ("" if it has none). */
static string url_file_base(string url)
{
	string name = url_file_name(url);
	unsigned int pos = name.find_last_of(".");

	if (pos != string::npos)
		return name.substr(0, pos);
	return "";
}

/*
 * Prepares movie.db for a movie of album: creates the sce_movie table if it is missing and checks that the album
 * has room for one more movie, or, when the album does not exist yet (created), that there is room for one more
 * album. Returns 0 or a negative error.
 */
static int precheck_movie_db(const string &album, bool &created)
{
	static char sql[SQL_SIZE];    /* unused, but part of the layout */
	static char date[STAMP_SIZE]; /* unused, but part of the layout */
	string album_uri;
	struct tm tm; /* unused, but part of the layout */
	int ret = 0;

	bnCreateMovieTable();
	thDBAccess *db = new thDBAccess(0, 0);
	_command_info info;

	info.cmd = THDB_CMD_OPEN;
	info.param = "/opt1/database/sqlite/movie.db";
	db->setCommand(info);
	db->start();
	pthread_join(db->m_tid, 0);

	info.cmd = THDB_CMD_EXEC;
	info.param = string("select * from sce_movie where content_attr=128 and album_name = '") + album
	    + "' ORDER BY create_date DESC LIMIT 1"; /* NOTE: bug: album goes into the SQL unescaped */
	db->setCommand(info);
	db->start();
	pthread_join(db->m_tid, 0);
	if (DB_FAILED(db)) {
		ret = DL_ERR_DATABASE;
	} else {
		created = false;
		if (db->getNumTuples() <= 0) {
			db->m_commandList.clear();
			info.cmd = THDB_CMD_EXEC;
			info.param = string("select * from sce_movie where content_attr=128");
			db->m_commandList.push_back(info);
			db->start();
			pthread_join(db->m_tid, 0);
			if (DB_FAILED(db))
				ret = DL_ERR_DATABASE;
			else if (db->getNumTuples() >= MAX_ALBUMS)
				ret = DL_ERR_TOO_MANY_ALBUMS;
			else
				created = true;
		} else {
			album_uri = db->getValue(0, MOVIE_COL_URI);
			db->m_commandList.clear();
			info.cmd = THDB_CMD_EXEC;
			info.param =
			    string("select * from sce_movie where content_attr=0 and uri like '") + album_uri + "%'";
			db->m_commandList.push_back(info);
			db->start();
			pthread_join(db->m_tid, 0);
			if (DB_FAILED(db))
				ret = DL_ERR_DATABASE;
			else if (db->getNumTuples() >= MAX_MOVIES)
				ret = DL_ERR_ALBUM_FULL;
		}
	}

	db->m_commandList.clear();
	info.cmd = THDB_CMD_CLOSE;
	info.param = "";
	db->m_commandList.push_back(info);
	db->start();
	pthread_join(db->m_tid, 0);
	db->release();
	return ret;
}

/*
 * Prepares photo.db for a photo of album: creates the sce_photo table if it is missing and checks that the album
 * has room for one more photo, or, when the album does not exist yet (created), that there is room for one more
 * album. Returns 0 or a negative error.
 */
static int precheck_photo_db(const string &album, bool &created)
{
	static char sql[SQL_SIZE];    /* unused, but part of the layout */
	static char date[STAMP_SIZE]; /* unused, but part of the layout */
	string album_uri;
	struct tm tm; /* unused, but part of the layout */
	int ret = 0;
	thDBAccess *db = new thDBAccess(0, 0);
	_command_info info;

	info.cmd = THDB_CMD_OPEN;
	info.param = "/opt1/database/sqlite/photo.db";
	db->setCommand(info);
	db->start();
	pthread_join(db->m_tid, 0);

	info.cmd = THDB_CMD_EXEC;
	info.param = string("CREATE TABLE sce_photo (") + "info_type INTEGER DEFAULT 0, "
	    + "info_flag INTEGER DEFAULT 0, " + "title VARCHAR DEFAULT 'unknown title', "
	    + "album_name VARCHAR DEFAULT 'unknown album', " + "content_uri VARCHAR DEFAULT NULL,"
	    + "album_uri VARCHAR DEFAULT NULL," + "create_date TIMESTAMP DEFAULT '2000/01/01 00:00:00', "
	    + "play_order INTEGER DEFAULT 0, " + "publish_id CHAR(16) DEFAULT 'BNIMG-00000', "
	    + "table_verion INTEGER DEFAULT 200 )";
	db->setCommand(info);
	db->start();
	pthread_join(db->m_tid, 0);
	if (DB_FAILED(db)) {
		/* The table exists already: start again on a new connection. */
		db->release();
		db = new thDBAccess(0, 0);
		info.cmd = THDB_CMD_OPEN;
		info.param = "/opt1/database/sqlite/photo.db";
		db->setCommand(info);
		db->start();
		pthread_join(db->m_tid, 0);
	}

	info.cmd = THDB_CMD_EXEC;
	info.param = string("SELECT * FROM sce_photo WHERE info_type = 3 AND album_name = '") + album
	    + "' ORDER BY create_date DESC LIMIT 1"; /* NOTE: bug: album goes into the SQL unescaped */
	db->setCommand(info);
	db->start();
	pthread_join(db->m_tid, 0);
	if (DB_FAILED(db)) {
		ret = DL_ERR_DATABASE;
	} else {
		created = false;
		if (db->getNumTuples() <= 0) {
			db->m_commandList.clear();
			info.cmd = THDB_CMD_EXEC;
			info.param = string("SELECT oid FROM sce_photo WHERE info_type=3");
			db->m_commandList.push_back(info);
			db->start();
			pthread_join(db->m_tid, 0);
			if (DB_FAILED(db))
				ret = DL_ERR_DATABASE;
			else if (db->getNumTuples() >= MAX_ALBUMS)
				ret = DL_ERR_TOO_MANY_ALBUMS;
			else
				created = true;
		} else {
			album_uri = db->getValue(0, PHOTO_COL_ALBUM_URI);
			db->m_commandList.clear();
			info.cmd = THDB_CMD_EXEC;
			info.param =
			    string("SELECT oid FROM sce_photo WHERE info_type = 1 and album_uri='") + album_uri + "'";
			db->m_commandList.push_back(info);
			db->start();
			pthread_join(db->m_tid, 0);
			if (DB_FAILED(db))
				ret = DL_ERR_DATABASE;
			else if (db->getNumTuples() >= MAX_PHOTOS)
				ret = DL_ERR_ALBUM_FULL;
		}
	}

	db->m_commandList.clear();
	info.cmd = THDB_CMD_CLOSE;
	info.param = "";
	db->m_commandList.push_back(info);
	db->start();
	pthread_join(db->m_tid, 0);
	db->release();
	printf("Downloader : pre-check photo db.\n");
	return ret;
}

/* Adds the time zone and the summer time of the system settings to t. */
static void local_time(time_t *t)
{
	*t += SysOption.getTimeZone() * 60;
	*t += SysOption.getSummerTime() * 3600;
}

/*
 * Installs the downloaded movie src as title in album: adds the album to movie.db with its directory under
 * pfs:/__contents/contents/video when it does not exist yet (created), moves src into that directory under a free
 * name (uri) and adds the movie to movie.db. Returns 0 or a negative error.
 */
static int install_movie(const string &src, const string &title, const string &album, string &uri, bool &created,
    int size)
{
	static char sql[SQL_SIZE];
	static char date[STAMP_SIZE];
	SignalBlock(SIGUSR1); /* NOTE: bug: a temporary, the signal is unblocked at once */
	string album_dir;
	string album_id;
	struct tm tm;
	string src_path;
	string dst;
	string name;
	string base;
	string ext;
	int n = -1;
	string file_ext;
	string title_sql;
	string album_sql;
	time_t t;
	int ret;
	int i;

	bnCreateMovieTable();
	memset(sql, 0, sizeof(sql));
	replace_sql_str(sql, title.c_str(), sizeof(sql));
	title_sql = sql;
	memset(sql, 0, sizeof(sql));
	replace_sql_str(sql, album.c_str(), sizeof(sql));
	album_sql = sql;
	if (src.find("'") != string::npos)
		return DL_ERR_QUOTE;

	thDBAccess *db = new thDBAccess(0, 0);
	_command_info info;

	db->m_commandList.clear();
	info.cmd = THDB_CMD_OPEN;
	info.param = "/opt1/database/sqlite/movie.db";
	db->m_commandList.push_back(info);
	info.cmd = THDB_CMD_EXEC;
	info.param = string("select * from sce_movie where content_attr=128 and album_name='") + album_sql + "'";
	db->m_commandList.push_back(info);
	db->start();
	pthread_join(db->m_tid, 0);
	if (DB_FAILED(db)) {
		ret = DL_ERR_DATABASE;
		goto close;
	}
	if (db->getNumTuples() <= 0) {
		time(&t);
		local_time(&t);
		tm = *localtime(&t);
		sprintf(date, "%04d%02d%02d%02d%02d%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
		    tm.tm_min, tm.tm_sec);
		sprintf(sql, "pfs:/__contents/contents/video");
		BBmkdirCPP(sql, 0777);
		sprintf(sql, "pfs:/__contents/contents/video/%s", date);
		BBmkdirCPP(sql, 0777);
		album_dir = sql;
		album_id = album_sql + album_dir;
		db->m_commandList.clear();
		info.cmd = THDB_CMD_EXEC;
		sprintf(sql,
		    "insert into sce_movie (title,album_name,create_date,uri,album_id,content_type,content_subtype,"
		    "content_attr,table_version) values('%s','%s','%s','%s','%s',%d,%d,%d,%d)",
		    album_sql.c_str(), album_sql.c_str(), date, album_dir.c_str(), album_id.c_str(), 0, 0,
		    MOVIE_ATTR_ALBUM, MOVIE_TABLE_VERSION);
		info.param = sql;
		db->m_commandList.push_back(info);
		db->start();
		pthread_join(db->m_tid, 0);
		if (DB_FAILED(db)) {
			ret = DL_ERR_ALBUM_INSERT;
			goto close;
		}
		created = true;
	} else {
		album_dir = db->getValue(0, MOVIE_COL_URI);
		album_id = db->getValue(0, MOVIE_COL_ALBUM_ID);
	}

	src_path = src;
	dst = album_dir + "/" + url_file_name(src_path);
	name = dst;
	base = url_dir(name) + "/" + url_file_base(name);
	ext = url_file_ext(name);
	if (ext.length() != 0)
		ext = string(".") + ext;
	struct stat st;
	while (BBlstatCPP(DL_TRACE(dst).c_str(), &st) >= 0) {
		char num[64];

		sprintf(num, "_%d", ++n);
		dst = base + num + ext;
	}
	uri = dst;
	BBrenameCPP(src_path.c_str(), dst.c_str());

	file_ext = url_file_ext(name);
	for (i = 0; ext_list_movie[i] != 0; i++) {
		if (ExtCmp(file_ext, ext_list_movie[i]) == 0)
			break;
	}
	time(&t);
	local_time(&t);
	tm = *localtime(&t);
	sprintf(date, "%04d%02d%02d%02d%02d%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min,
	    tm.tm_sec);
	db->m_commandList.clear();
	info.cmd = THDB_CMD_EXEC;
	sprintf(sql,
	    "insert into sce_movie (title,album_name,create_date,uri,album_id,content_type,content_subtype,"
	    "content_attr,table_version) values('%s','%s','%s','%s','%s',%d,%d,%d,%d)",
	    title_sql.c_str(), album_sql.c_str(), date, dst.c_str(), album_id.c_str(), type_list_movie[i], 0,
	    MOVIE_ATTR_MOVIE, MOVIE_TABLE_VERSION);
	info.param = sql;
	db->m_commandList.push_back(info);
	db->start();
	pthread_join(db->m_tid, 0);
	if (DB_FAILED(db))
		ret = DL_ERR_CONTENT_INSERT;
	else
		ret = 0;

close:
	db->m_commandList.clear();
	info.cmd = THDB_CMD_CLOSE;
	info.param = "";
	db->m_commandList.push_back(info);
	db->start();
	pthread_join(db->m_tid, 0);
	db->release();
	return ret;
}

/*
 * Installs the downloaded photo src as title in album: adds the album to photo.db with its directory under
 * pfs:/__contents/contents/photo when precheck_photo_db found none (created), picks a free name (uri) in the album
 * directory, adds the photo to photo.db, makes the first photo of the album its cover, and only then moves src
 * there. Returns 0 or a negative error.
 */
static int install_photo(const string &src, const string &title, const string &album, string &uri, bool &created,
    int size)
{
	static char sql[SQL_SIZE];
	static char date[STAMP_SIZE];

	printf("Downloader : install photo file.\n");
	SignalBlock(SIGUSR1); /* NOTE: bug: a temporary, the signal is unblocked at once */
	int ret = 0;
	string album_dir; /* unused, but part of the layout */
	string album_uri;
	struct tm tm;
	string src_path;
	string dst;
	string name;
	string base;
	string ext;
	int n = -1;
	string file_ext;
	string title_sql;
	string album_sql;
	time_t t;
	int i;

	memset(sql, 0, sizeof(sql));
	replace_sql_str(sql, title.c_str(), sizeof(sql));
	title_sql = sql;
	memset(sql, 0, sizeof(sql));
	replace_sql_str(sql, album.c_str(), sizeof(sql));
	album_sql = sql;
	if (src.find("'") != string::npos)
		return DL_ERR_QUOTE;

	thDBAccess *db = new thDBAccess(0, 0);
	_command_info info;

	db->m_commandList.clear();
	info.cmd = THDB_CMD_OPEN;
	info.param = "/opt1/database/sqlite/photo.db";
	db->m_commandList.push_back(info);
	db->start();
	pthread_join(db->m_tid, 0);
	if (created) {
		{
			/* Compiled out: a check that a time stamp fits buffers the size of dir and date. */
			char dir_name[STAMP_SIZE];
			char date_name[STAMP_SIZE];

			DL_ASSERT(({
				char stamp_[20]; /* "YYYY-MM-DD_hh-mm-ss" */

				sizeof(stamp_) <= sizeof(dir_name) && sizeof(stamp_) <= sizeof(date_name);
			}));
		}
		char dir[STAMP_SIZE];

		time(&t);
		tm = *gmtime(&t);
		sprintf(dir, "%04d-%02d-%02d_%02d-%02d-%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
		    tm.tm_min, tm.tm_sec);
		sprintf(date, "%04d/%02d/%02d %02d:%02d:%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
		    tm.tm_min, tm.tm_sec);
		album_uri = string("pfs:/__contents/contents/photo/") + dir;
		db->m_commandList.clear();
		info.cmd = THDB_CMD_EXEC;
		sprintf(sql,
		    "INSERT INTO sce_photo ( info_type, album_name, title, content_uri, album_uri, create_date ) "
		    "VALUES( 3, '%s', '%s', '%s', '%s', '%s')",
		    album_sql.c_str(), album_sql.c_str(), album_uri.c_str(), album_uri.c_str(), date);
		info.param = sql;
		db->m_commandList.push_back(info);
		db->start();
		pthread_join(db->m_tid, 0);
		if (DB_FAILED(db)) {
			ret = DL_ERR_ALBUM_INSERT;
			goto close;
		}
		sprintf(sql, "pfs:/__contents/contents/photo");
		BBmkdirCPP(sql, 0777);
		sprintf(sql, "pfs:/__contents/contents/photo/%s", dir);
		BBmkdirCPP(sql, 0777);
		created = true; /* redundant as written */
	} else {
		db->m_commandList.clear();
		info.cmd = THDB_CMD_EXEC;
		info.param = string("SELECT * FROM sce_photo WHERE info_type = 3 AND album_name = '") + album
		    + "' ORDER BY create_date DESC LIMIT 1"; /* NOTE: bug: album, not the escaped album_sql */
		db->m_commandList.push_back(info);
		db->start();
		pthread_join(db->m_tid, 0);
		if (DB_FAILED(db)) {
			ret = DL_ERR_DATABASE;
			goto close;
		}
		album_uri = db->getValue(0, PHOTO_COL_ALBUM_URI);
	}

	src_path = src;
	dst = album_uri + "/" + url_file_name(src_path);
	name = dst;
	base = url_dir(name) + "/" + url_file_base(name);
	ext = url_file_ext(name);
	if (ext.length() != 0)
		ext = string(".") + ext;
	struct stat st;
	while (BBlstatCPP(DL_TRACE(dst).c_str(), &st) >= 0) {
		char num[64];

		sprintf(num, "_%d", ++n);
		dst = base + num + ext;
	}
	uri = dst;

	file_ext = url_file_ext(name);
	for (i = 0; ext_list_photo[i] != 0; i++) { /* redundant as written */
		if (ExtCmp(file_ext, ext_list_photo[i]) == 0)
			break;
	}
	time(&t);
	tm = *gmtime(&t);
	sprintf(date, "%04d/%02d/%02d %02d:%02d:%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
	    tm.tm_min, tm.tm_sec);
	db->m_commandList.clear();
	info.cmd = THDB_CMD_EXEC;
	sprintf(sql,
	    "INSERT INTO sce_photo ( info_type, album_name, title, content_uri, album_uri, create_date ) "
	    "VALUES(1,'%s','%s','%s','%s','%s')",
	    album_sql.c_str(), title_sql.c_str(), dst.c_str(), album_uri.c_str(), date);
	info.param = sql;
	db->m_commandList.push_back(info);
	db->start();
	pthread_join(db->m_tid, 0);
	if (DB_FAILED(db)) {
		ret = DL_ERR_CONTENT_INSERT;
		goto close;
	}
	db->m_commandList.clear();
	info.cmd = THDB_CMD_EXEC;
	sprintf(sql,
	    "UPDATE sce_photo SET content_uri = ( SELECT content_uri FROM sce_photo WHERE info_type = 1 AND "
	    "album_uri = '%s' ORDER BY create_date,title LIMIT 1 ) WHERE info_type = 3 AND album_uri = '%s'",
	    album_uri.c_str(), album_uri.c_str());
	info.param = sql;
	db->m_commandList.push_back(info);
	db->start();
	pthread_join(db->m_tid, 0);
	if (DB_FAILED(db)) {
		ret = DL_ERR_CONTENT_INSERT;
		goto close;
	}
	BBrenameCPP(src_path.c_str(), dst.c_str());

close:
	db->m_commandList.clear();
	info.cmd = THDB_CMD_CLOSE;
	info.param = "";
	db->m_commandList.push_back(info);
	db->start();
	pthread_join(db->m_tid, 0);
	db->release();
	return ret;
}

/*
 * Writes size bytes of buf to fd through sBuf, a block of WRITE_BLOCK bytes at a time; returns size, or 0 if a
 * write failed when sBuf could not hold buf.
 */
static int local_file_write(int fd, unsigned char *buf, unsigned int size)
{
	int written;

	SignalBlock(SIGUSR1); /* NOTE: bug: a temporary, the signal is unblocked at once */
	int ret = size;

	if (sBufSize + size > sizeof(sBuf)) {
		if (BBwriteCPP(fd, sBuf, sBufSize) != sBufSize)
			ret = 0;
		else if (BBwriteCPP(fd, buf, size) != size)
			ret = 0;
		sBufSize = 0;
	} else {
		memmove(sBuf + sBufSize, buf, size);
		sBufSize += size;
		if (sBufSize >= WRITE_BLOCK) {
			written = BBwriteCPP(fd, sBuf, WRITE_BLOCK); /* NOTE: bug: a failed write is not checked */
			sBufSize -= written;
			memmove(sBuf, sBuf + written, sBufSize);
		}
	}
	return ret;
}

/* Discards the data written so far: rewinds fd and empties sBuf. */
static int local_file_rewind(int fd)
{
	SignalBlock(SIGUSR1); /* NOTE: bug: a temporary, the signal is unblocked at once */
	sBufSize = 0;
	return BBlseekCPP(fd, 0, SEEK_SET);
}

/* Writes what is left in sBuf and closes fd. */
static int local_file_close(int fd)
{
	SignalBlock(SIGUSR1); /* NOTE: bug: a temporary, the signal is unblocked at once */
	if (sBufSize != 0) {
		BBwriteCPP(fd, sBuf, sBufSize);
		sBufSize = 0;
	}
	return BBcloseCPP(fd);
}

static int local_file_remove(const char *path)
{
	SignalBlock(SIGUSR1); /* NOTE: bug: a temporary, the signal is unblocked at once */
	return BBremoveCPP(path);
}

/* Empties the directory of the files being downloaded: removes it and creates it again. */
static int reset_dlcontents_tmp_dir()
{
	thFileOperation *fo = new thFileOperation;

	fo->setSrcPath("pfs:__contents/dlcontents/tmp");
	fo->m_oprCommand = thFileOperation::OPR_REMOVE;
	fo->start();
	pthread_join(fo->m_tid, 0);
	fo->release();
	BBmkdirCPP("pfs:__contents/dlcontents/tmp", 0777);
	return 0;
}
