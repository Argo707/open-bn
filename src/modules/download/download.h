/*
 * The download module (/opt0/bn/modules/download.so): what the natives of download.cpp share with the local side of
 * download_local.cpp, which writes the downloaded file and installs it in the content partition.
 */

#ifndef DOWNLOAD_H
#define DOWNLOAD_H

#include <string>

/* The errors of a download, besides those of the HTTP library and of HttpFile (downloadGetError). */
enum {
	DL_ERR_TMP_FILE = -51002,        /* the temporary file cannot be created */
	DL_ERR_FILE_TYPE = -51003,       /* the extension is not one of a movie or a photo */
	DL_ERR_DATABASE = -51005,        /* the database thread failed a query */
	DL_ERR_ALBUM_INSERT = -51006,    /* the album cannot be added to the database */
	DL_ERR_CONTENT_INSERT = -51007,  /* the content cannot be added to the database */
	DL_ERR_TOO_MANY_ALBUMS = -51008, /* there is no room for one more album */
	DL_ERR_ALBUM_FULL = -51009,      /* the album has as many contents as it can */
	DL_ERR_NO_ALBUM = -51010,        /* no album was given */
	DL_ERR_SRC_OPEN = -51011,        /* the local source file cannot be opened */
	DL_ERR_SRC_SIZE = -51012,        /* the local source file is empty or cannot be measured */
	DL_ERR_SRC_READ = -51013,        /* the local source file cannot be read */
	DL_ERR_DST_WRITE = -51014,       /* the temporary file cannot be written */
	DL_ERR_QUOTE = -51017            /* the path of the file has a quote, which cannot go into an SQL string */
};

/* The kinds of content (DownloadData::type, DL_TYPE of the scripts). */
enum {
	CONTENT_MOVIE = 1,
	CONTENT_PHOTO = 2
};

int replace_sql_str(char *dst, const char *src, int size);
int download_LocalFileOpen(const string &url, const string &album, string &tmp_file, int &fd, int &type, bool &created,
    int (*&write)(int, unsigned char *, unsigned int), int (*&rewind)(int), int (*&close)(int),
    int (*&install)(const string &, const string &, const string &, string &, bool &, int),
    int (*&remove)(const char *), unsigned long long &free_size);

#endif
