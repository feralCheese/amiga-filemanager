// fm_doslist - AmigaDOS volume/device enumeration from DosList (task 2.1).
//
// Kickstart 1.3 has no LockDosList() (2.04+); the head is reached the
// documented 1.3 way, DOSBase->dl_Root->rn_Info->di_DevInfo, walked under
// Forbid(). The head is cached after the first lookup.
#pragma once

#include "fm_provider.h"

// Kinds the AmigaDOS provider presents as tree roots.
#define FM_DOSL_DEVICE  DLT_DEVICE  // handler/device node (0)
#define FM_DOSL_ASSIGN  DLT_DIRECTORY // assign (1)
#define FM_DOSL_VOLUME  DLT_VOLUME  // volume node (2)

// Locate the DosList head (call under Forbid, before every walk: the head
// changes as disks come and go). Returns 1 on success, 0 if absent.
int fm_doslist_find(void);

// Byte address of the head node found last, 0 when not found (debug aid).
LONG fm_doslist_head_offset(void);

// Enumerate device/assign/volume nodes. Fills kind[] and path[] (the node
// name with ':' appended, e.g. "DF0:") for up to max entries; returns the
// count, or a negative FM_ERR_* on failure. Duplicate names are listed
// once. Volumes (e.g. "Workbench1.3:") are separate entries from the
// devices ("DF0:") that hold them.
int fm_doslist_enumerate(UBYTE kind[], char path[][FM_VOL_NAME + 1], int max);

// Enumerate and print the volume list to the console (Write(Output()));
// no-op without a console. Used for task verification (task 2.1).
void fm_doslist_report_console(void);

// Device-name buffer size for fm_doslist_volumes ("DF0", "DH0", ...).
#define FM_DEV_NAME FM_MAX_DEV

// Mounted volumes (disk inserted), the treeview's children of the computer
// root: name[i] is the volume name without ':' ("Workbench1.3"), dev[i] the
// drive serving it without ':' ("DF1"), or "" if none matches. A volume that
// shares its name with another gets its drive as its name too (see
// fm_volume.h). id[i] tells disks apart (name and creation date), never 0.
// Returns the count, or a negative FM_ERR_* on failure.
int fm_doslist_volumes(char name[][FM_VOL_NAME], char dev[][FM_DEV_NAME],
		       ULONG id[], int max);
// The own name of the volume in drive dev (no ':'); 0 if there is none.
int fm_doslist_volume_in(const char *dev, char *out);
// The id of the volume lock (a BPTR) is on, and its drive; 0 if unknown.
ULONG fm_doslist_lock_id(LONG lock, char *dev);
// 1 if "name:" is the name of some mounted volume or, with drives, a drive.
int fm_doslist_is_drive(const char *name); // "DF1": a device node
int fm_doslist_leads_somewhere(const char *name, int drives);

// What kind of drive dev ("DF0", "DH0", no ':') is, FM_DRIVE_*, from its
// device node: the device driver and DosType in its startup message, its
// handler's name, and only last its name. Reads no disk; unknown drives
// are FM_DRIVE_HD (change drive-icons).
int fm_doslist_drive_kind(const char *dev);

// Disk drives that have no mounted volume (change tree-improvements):
// no disk, or a disk AmigaDOS cannot use. dev[i] is the drive ("DF1", no
// ':'), state[i] FM_DISK_*. Only drives whose handler is already running
// are asked (ACTION_DISK_INFO, which the handler answers from what it
// knows): nothing is mounted on demand, no disk is read, no requester.
// Returns the count.
int fm_doslist_empty_drives(char dev[][FM_DEV_NAME], UBYTE state[], int max);

// A floppy drive as an exec device, for Disk Copy (change disk-copy).
struct fm_drive_dev {
	char name[FM_DEV_NAME];  // the drive, "DF0"
	char device[32];         // its exec device, "trackdisk.device"
	ULONG unit, flags;       // for OpenDevice
	ULONG low_cyl, cyls;     // first cylinder and how many
	ULONG heads, secs;       // surfaces, blocks per track
	ULONG block;             // bytes per block (512)
	struct MsgPort *handler; // its file system, NULL if not running
	ULONG dostype;           // its DosEnvec DOS type ("DOS\0" if none)
	UBYTE floppy;            // a floppy drive (fm_doslist_drive_dev's kind)
};
// dev ("DF0", no ':') if it is a floppy drive Disk Copy can use: a
// FileSysStartupMsg naming an exec device, and a floppy's geometry (2
// heads, 11 or 22 blocks of 512 bytes, 80 cylinders). Returns 1 and
// fills out; 0 otherwise. Reads no disk.
int fm_doslist_drive_dev(const char *dev, struct fm_drive_dev *out);
// The drives fm_doslist_drive_dev accepts, in DOS list order (at most
// max); returns the count.
int fm_doslist_floppies(char name[][FM_DEV_NAME], int max);
// dev if Format can work on it (change format-disk): a floppy as
// fm_doslist_drive_dev, or another disk drive behind an exec device with
// a DosEnvec (a hard-disk partition, RAD:). Not RAM:, CDs, network file
// systems or emulator host folders. Returns 1 and fills out. Reads no disk.
int fm_doslist_format_dev(const char *dev, struct fm_drive_dev *out);
// 1 if the volume now in the drive served by handler is the one SYS: is
// assigned to: the disk the system booted from. By volume, not by drive:
// with that disk taken out, the drive is no boot disk. name (may be NULL,
// FM_VOL_NAME bytes) gets the volume's name. Reads no disk, no requester.
int fm_doslist_boot_disk(struct MsgPort *handler, char *name);
// The disk of the file system at handler: FM_DISK_OK when it has a
// mounted volume, else as fm_doslist_empty_drives says (ACTION_DISK_INFO;
// no disk is read). FM_DISK_BUSY is an AmigaDOS disk it has not mounted -
// on Kickstart 1.3, a twin of a mounted disk: such a file system does not
// answer ACTION_INHIBIT, so Disk Copy leaves it alone (change disk-copy).
int fm_doslist_handler_disk(struct MsgPort *handler);

// Send a packet to a handler and wait for its answer (DoPkt, which 1.3
// lacks): Res1, or 0 if port is NULL. *res2 (may be NULL) gets Res2.
LONG fm_doslist_packet(struct MsgPort *port, LONG type, LONG arg1,
		       LONG *res2);
// The same with a second argument (ACTION_FORMAT: name and DOS type).
LONG fm_doslist_packet2(struct MsgPort *port, LONG type, LONG arg1,
			LONG arg2, LONG *res2);
// With all four arguments (ACTION_SET_DATE: 0, lock, name, DateStamp).
LONG fm_doslist_packet4(struct MsgPort *port, LONG type, LONG arg1,
			LONG arg2, LONG arg3, LONG arg4, LONG *res2);

// Test builds (FM_REPORT): one line per device node with what it reports
// (device, unit, DosType, handler) and the kind chosen.
void fm_doslist_report_drives(void);
