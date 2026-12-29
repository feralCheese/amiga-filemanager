// fm_diskcopy - Disk Copy (change disk-copy): a floppy copied track by
// track through its drive's exec device (trackdisk.device or a compatible
// one), so the bootblock, non-DOS disks and unknown file systems come
// across exactly. Both drives are taken from AmigaDOS (ACTION_INHIBIT,
// any Kickstart) for the whole copy and given back on every way out.
// With one drive, as many tracks as fit in free memory (keeping a
// reserve) are read, then the target is asked for, until the disk is
// done. The UI is reached only through struct fm_dc_ui: questions and
// progress, so this module opens no window of its own.
#pragma once

#include "fm_doslist.h"

// What fm_dc_ui.ask is asked. drive is "DF0", name the volume name for
// FM_DC_OVERWRITE, n the swap count (PLAN) or the track number.
enum fm_dc_ask {
	FM_DC_PLAN,      // a one-drive copy takes n disk swaps: start?
	FM_DC_SOURCE,    // insert the source disk into drive
	FM_DC_TARGET,    // insert the target disk into drive
	FM_DC_WRONG,     // that is not the source disk: insert the source
	FM_DC_SAME,      // the disk was not changed: insert the other one
	FM_DC_OVERWRITE, // the target holds the AmigaDOS disk name: go on?
	FM_DC_PROTECTED, // the target is write-protected: retry?
	FM_DC_READERR,   // track n of the source cannot be read: retry?
	FM_DC_SKIP,      // skip track n (write what could be read)? 0 cancels
	FM_DC_WRITEERR,  // track n cannot be written: retry?
	FM_DC_VERIFYERR  // track n reads back differently: write it again?
};

struct fm_dc_ui {
	// 1 = yes / continue / retry, 0 = no / cancel.
	int (*ask)(void *user, int what, const char *drive, const char *name,
		   ULONG n);
	// Before each step: phase 0 reading, 1 writing, 2 verifying track;
	// done of total tracks have been written. Nonzero cancels: the copy
	// stops before the next step.
	int (*step)(void *user, int phase, ULONG track, ULONG done,
		    ULONG total);
	void *user;
};

// Copy src's disk to dst's (src == dst, or the same name, for one drive).
// verify reads every written track back. Returns 0, FM_ERR_CANCEL,
// FM_ERR_NOMEM (not even one track buffer), FM_ERR_NOTSUP (the drives'
// geometries differ) or FM_ERR_IO (a device would not open).
// *written gets the tracks written to the target: after a failure or a
// cancel, a nonzero count means the target disk is incomplete.
int fm_diskcopy(const struct fm_drive_dev *src, const struct fm_drive_dev *dst,
		int verify, const struct fm_dc_ui *ui, ULONG *written);

// ---- Format (change format-disk) ----------------------------------------------
// Sharing Disk Copy's drive plumbing (exec device, inhibit rules).

struct fm_fmt_ui {
	// Before each track of a full format, and before reading it back
	// (verifying = 1): done of total tracks. Nonzero cancels.
	int (*step)(void *user, ULONG done, ULONG total, int verifying);
	void *user;
};
#define FM_FMT_QUICK  1 // no track pass: the file system writes anew
#define FM_FMT_VERIFY 2 // read every formatted track back
#define FM_FMT_BOOT   4 // write a boot block (floppies)

// Format the disk in d as volume name with dostype ("DOS\0" etc.).
// Floppies: a full format writes every track (TD_FORMAT), then the file
// system is set up - Format() on 2.0+, ACTION_FORMAT on 1.3, or on a 1.3
// floppy whose file system lacks it, the OFS root and bitmap written
// here. Other drives: quick only. Returns 0, FM_ERR_PROT (write-
// protected), FM_ERR_NOTFOUND (no disk, or it was changed), FM_ERR_INUSE
// (1.3: the file system would not let go of the drive), FM_ERR_CANCEL,
// FM_ERR_NOMEM, FM_ERR_NOTSUP, or FM_ERR_IO (fm_format_bad_track() says
// which track, or (ULONG)-1 when the file system could not be set up).
int fm_format(const struct fm_drive_dev *d, const char *name, ULONG dostype,
	      int flags, const struct fm_fmt_ui *ui);
ULONG fm_format_bad_track(void);

// After fm_diskcopy: 1 if a drive was not taken from AmigaDOS because its
// file system had not mounted the disk in it (Kickstart 1.3 does not
// answer ACTION_INHIBIT then). Its new contents show once the disk is
// taken out and put back.
int fm_diskcopy_left_alone(void);
