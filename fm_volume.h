// fm_volume - which disk a location is on (change same-name-disks).
//
// A location starts with its disk's name ("Work:Docs"). If two mounted disks
// share a name, each one's location starts with its drive instead
// ("DF1:Docs"): fm_provider_roots() gives a disk's name for locations. A
// location that is remembered (history, clipboard) is kept with the disk's
// id, made of its name and creation date, by which AmigaDOS tells disks
// apart too.
#pragma once

#include "fm_provider.h"

// The id of the mounted disk path is on; 0 if unknown (an assign, no disk).
ULONG fm_volume_id(const char *path);

// Where path, remembered with id, is now: into out (FM_MAX_PATH bytes).
#define FM_VOL_OK    1 // the disk is mounted: out leads to it
#define FM_VOL_AWAY  0 // it is not inserted; out = path. AmigaDOS asks for it
#define FM_VOL_OTHER (-1) // path would lead to another disk: do not use it
int fm_volume_find(ULONG id, const char *path, char *out);

// The volume's own name, given its drive ("DF1") - the tree's label for a
// disk whose location is the drive. 0 if there is none.
int fm_volume_name(const char *dev, char *out);

// A root's name as a label: "Work:", or "DF1: (Twin)". max bytes.
void fm_volume_label(const char *root, char *out, int max);

// path was made from lock with the disk's name (NameFromLock): make it start
// with the disk's location. lock is a BPTR.
void fm_volume_fix(LONG lock, char *path);

// path with the disk's own name in front, also for a disk reached by its
// drive: under this the drawer's view is remembered (FileManager.prefs).
const char *fm_volume_pref_path(const char *path);
