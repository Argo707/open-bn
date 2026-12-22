/*
 * sceDNAS2*: start of the DNAS2 module thread, sceDNAS2Init, the sceDNAS2Auth* calls,
 * Shutdown, Abort, GetStatus and the proxy settings.
 */

#ifndef SCEDNAS2_H
#define SCEDNAS2_H

/* First argument of sceDNAS2Init: the pass phrase and the authentication data. */
typedef struct {
	/* 0x00 */ int flags; /* bit 0: copied to bit 0 of state offset 0x10678 */
	/* 0x04 */ char *pass_phrase;
	/* 0x08 */ int pass_phrase_len;
	/* 0x0C */ void *auth_data;
	/* 0x10 */ int auth_data_len;
} DNAS2InitConf; /* size = 0x14 */

/* State filled by sceDNAS2GetStatus. */
typedef struct {
	/* 0x00 */ int code;
	/* 0x04 */ int sub_code;
	/* 0x08 */ int progress;
	/* 0x0C */ int reserved; /* left as the caller set it */
} DNAS2Status; /* size = 0x10 */

/* The code of DNAS2Status: the operation the DNAS thread runs, or how the last one ended. */
#define SCE_DNAS2_STATUS_STOPPED 2    /* none: after sceDNAS2Init, or stopped by sceDNAS2Abort */
#define SCE_DNAS2_STATUS_INSTALL 3    /* sceDNAS2AuthInstall runs */
#define SCE_DNAS2_STATUS_DOWNLOAD 4   /* sceDNAS2AuthDataDownload runs */
#define SCE_DNAS2_STATUS_DONE 5       /* the operation ended; sub_code tells which one */
#define SCE_DNAS2_STATUS_ERROR 6      /* an error of DNAS or of its server, in sub_code */
#define SCE_DNAS2_STATUS_NET_ERROR 7  /* an error of the network layer or of the system, in sub_code */
#define SCE_DNAS2_STATUS_DATA_READY 8 /* a download ended and the thread waits for the next one */
#define SCE_DNAS2_STATUS_UNIQUE_ID 9  /* sceDNAS2AuthGetUniqueID runs */

/* The request of sceDNAS2AuthDataDownload: the data of one ID slot of the DNAS server. */
typedef struct {
	/* 0x00 */ unsigned int slot; /* at most 0xFFFF */
	/* 0x04 */ int unk_04;
	/* 0x08 */ int unk_08;
	/* 0x0C */ void *buf; /* receives the data */
	/* 0x10 */ int *size; /* receives the size of the data */
} DNAS2DownloadReq; /* size = 0x14 */

/* The callers of sceDNAS2Init keep its parameter and the status of sceDNAS2GetStatus in one buffer. */
typedef union {
	DNAS2InitConf param;
	DNAS2Status status;
} DnasAuthWork;

#ifdef __cplusplus
extern "C" {
#endif

int sceDNAS2Abort(void);
int sceDNAS2AuthDataDownload(DNAS2DownloadReq *req);
int sceDNAS2AuthDataDownload2(DNAS2DownloadReq *req, int flag);
int sceDNAS2AuthGetUniqueID(void *buf);
int sceDNAS2AuthInstall(void);
int sceDNAS2GetStatus(DNAS2Status *out);
int sceDNAS2Init(DNAS2InitConf *conf, int priority, int stackSize, int server, int err);
int sceDNAS2Shutdown(void);

#ifdef __cplusplus
}
#endif

#endif
