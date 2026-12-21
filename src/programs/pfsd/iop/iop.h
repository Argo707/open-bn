/*
 * IOP services used by the HDD and PFS drivers, and the entry points of the drivers.
 */

#ifndef IOP_H
#define IOP_H

typedef struct SemaParam {
	int attr;
	int option;
	int initCount;
	int maxCount;
} SemaParam;

typedef struct {
	unsigned char stat, second, minute, hour, pad, day, month, year;
} sceCdCLOCK;

typedef struct {
	int exists;
	int has_packet;
	unsigned int total_sectors;
	int security_status;
} ata_devinfo_t;

typedef struct {
	const char *name;
	unsigned int version;
} ModuleInfo;

#define SA_THPRI 1 /* waiting threads are woken by priority */
#define ATA_DIR_READ 0
#define ATA_DIR_WRITE 1
#define ATA_PASSWORD_SIZE 32
#define ALLOC_FIRST 0 /* AllocSysMemory() mode: the lowest free block */
/* what the entry point of a driver returns */
#define RESIDENT_END 0
#define NO_RESIDENT_END 1

int hdd_main(int argc, char **argv);
int pfs_main(int argc, char **argv);

int CreateSema(SemaParam *param);
int DeleteSema(int id);
int SignalSema(int id);
int WaitSema(int id);
int sceAtaDmaTransfer(int unit, void *buf, unsigned int lba, unsigned int count, int dir);
int sceAtaIdle(int unit, int period);
void Dev9CardStop(void);
int sceAtaSmartSaveAttr(int unit);
int sceAtaSmartReturnStatus(int unit);
int sceCdReadClock(sceCdCLOCK *clock);
int _sceCdRI(unsigned char *id, unsigned int *status);
int sceAtaSecurityUnLock(int unit, void *password);
int sceAtaFlushCache(int unit);
int sceAtaIdleImmediate(int unit);
int sceAtaStandbyImmediate(int unit);
int sceAtaSleep(int unit);
int CpuSuspendIntr(int *state);
int CpuResumeIntr(int state);
void *AllocSysMemory(int mode, int size, void *addr);
int FreeSysMemory(void *ptr);
ata_devinfo_t *sceAtaInit(int unit);
int sceAtaGetSceId(int unit, void *id);

#endif
