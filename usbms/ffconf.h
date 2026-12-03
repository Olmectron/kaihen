/* (nx2 fork, experimental) FatFs R0.16 configuration for usbms: READ-ONLY.
 * Nothing is ever written to the drive (no f_write, no f_mkfs, no FSINFO
 * update), so a bug here cannot damage what the drive holds. */
#define FFCONF_DEF	80386

#define FF_FS_READONLY	1
#define FF_FS_MINIMIZE	0
#define FF_USE_FIND		0
#define FF_USE_MKFS		0
#define FF_USE_FASTSEEK	1	/* cluster link map: fast seeks in a big FAT32 file */
#define FF_USE_EXPAND	0
#define FF_USE_CHMOD	0
#define FF_USE_LABEL	0
#define FF_USE_FORWARD	0
#define FF_USE_STRFUNC	0
#define FF_PRINT_LLI	0
#define FF_PRINT_FLOAT	0
#define FF_STRF_ENCODE	0

#define FF_CODE_PAGE	437
#define FF_USE_LFN		1	/* static buffer: usbms serialises every call */
#define FF_MAX_LFN		255
#define FF_LFN_UNICODE	2	/* UTF-8 paths */
#define FF_LFN_BUF		765
#define FF_SFN_BUF		12
#define FF_FS_RPATH		0
#define FF_PATH_DEPTH	10

#define FF_VOLUMES		1
#define FF_STR_VOLUME_ID	0
#define FF_VOLUME_STRS		"USB"
#define FF_MULTI_PARTITION	0	/* usbms finds the partition and shifts LBAs itself */
#define FF_MIN_SS		512
#define FF_MAX_SS		4096
#define FF_LBA64		0
#define FF_MIN_GPT		0x10000000
#define FF_USE_TRIM		0

#define FF_FS_TINY		0
#define FF_FS_EXFAT		1
#define FF_FS_NORTC		1
#define FF_NORTC_MON	1
#define FF_NORTC_MDAY	1
#define FF_NORTC_YEAR	2026
#define FF_FS_CRTIME	0
#define FF_FS_NOFSINFO	0
#define FF_FS_LOCK		0
#define FF_FS_REENTRANT	0
#define FF_FS_TIMEOUT	1000
#define FF_SYNC_t		void*
