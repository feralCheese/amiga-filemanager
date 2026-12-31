// fm_amigados - AmigaDOS provider: streamed directories (task 2.2), files and
// name-level operations (task 2.3).
//
// opendir() takes a shared lock and Examine()s it; each readdir() is one
// ExNext() converted into an fm_entry, so a listing never holds more than one
// FileInfoBlock per open directory, however large the directory is.
// File and name-level operations (task 2.3) enforce the protection bits
// themselves: the KS1.3 filesystems only enforce d, not r/w.
#include "support/gcc8_c_support.h"
#include "fm_amigados.h"
#include "fm_sys.h"
#include "fm_doslist.h"
#include "fm_volume.h"
#include "fm_str.h"

#include <exec/types.h>
#include <exec/memory.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <inline/dos.h>

// AmigaDOS stores r/w/e/d as "denied" bits; fm_entry uses positive logic.
#define ADOS_INVERTED_BITS (FM_PROT_READ | FM_PROT_WRITE | FM_PROT_EXECUTE \
                            | FM_PROT_DELETE)

struct ados_dir {
	BPTR lock; // 0 = slot free
	// The FIB must be longword aligned for dos.library (the m68k ABI only
	// aligns LONGs to 2).
	struct FileInfoBlock fib __attribute__((aligned(4)));
};

static struct ados_dir dirs[FM_ADOS_MAX_DIRS] __attribute__((aligned(4)));
static struct FileInfoBlock stat_fib __attribute__((aligned(4)));
static struct FileInfoBlock link_fib __attribute__((aligned(4)));
static BPTR files[FM_ADOS_MAX_FILES]; // open file handles, 0 = slot free
static LONG last_error;  // AmigaDOS IoErr() of the last failure
static int last_fm_err;  // FM_ERR_* of the last failure

LONG fm_ados_last_error(void) {
	return last_error;
}

static int ados_error(void) {
	return last_fm_err;
}

// Record a failure from the current IoErr() and map it to FM_ERR_*.
static int fail_ioerr(void) {
	int e;

	last_error = IoErr();
	switch (last_error) {
	case ERROR_OBJECT_NOT_FOUND:      e = FM_ERR_NOTFOUND; break;
	case ERROR_OBJECT_EXISTS:         e = FM_ERR_EXISTS; break;
	case ERROR_DELETE_PROTECTED:
	case ERROR_WRITE_PROTECTED:
	case ERROR_READ_PROTECTED:
	case ERROR_DISK_WRITE_PROTECTED:  e = FM_ERR_PROT; break;
	case ERROR_RENAME_ACROSS_DEVICES: e = FM_ERR_XDEV; break;
	case ERROR_DIRECTORY_NOT_EMPTY:   e = FM_ERR_NOTEMPTY; break;
	case ERROR_DISK_FULL:             e = FM_ERR_FULL; break;
	case ERROR_NO_FREE_STORE:         e = FM_ERR_NOMEM; break;
	case ERROR_OBJECT_IN_USE:         e = FM_ERR_INUSE; break;
	default:                          e = FM_ERR_IO; break;
	}
	last_fm_err = e;
	return e;
}

static int fail(int e) {
	last_error = 0;
	last_fm_err = e;
	return e;
}

// DateStamp days since 1978-01-01 -> calendar date.
static void days_to_date(LONG days, struct fm_entry *e) {
	static const UBYTE mdays[12] = { 31, 28, 31, 30, 31, 30,
					 31, 31, 30, 31, 30, 31 };
	UWORD y = 1978;
	UBYTE m = 0;

	if (days < 0)
		days = 0;
	for (;;) {
		LONG ylen = (y & 3) == 0 ? 366 : 365; // valid 1901-2099
		if (days < ylen)
			break;
		days -= ylen;
		y++;
	}
	for (;;) {
		LONG ml = mdays[m] + (m == 1 && (y & 3) == 0 ? 1 : 0);
		if (days < ml || m == 11)
			break;
		days -= ml;
		m++;
	}
	e->year = y;
	e->month = (UBYTE)(m + 1);
	e->day = (UBYTE)(days + 1);
}

void fm_sys_now(struct fm_entry *e) {
	struct DateStamp ds;
	DateStamp(&ds);
	days_to_date(ds.ds_Days, e);
	e->hour = (UBYTE)(ds.ds_Minute / 60);
	e->minute = (UBYTE)(ds.ds_Minute % 60);
	e->second = (UBYTE)(ds.ds_Tick / TICKS_PER_SECOND);
}

// The reverse: a calendar date as a DateStamp. Dates before 1978 become
// its first moment (change keep-file-dates).
static void entry_to_stamp(const struct fm_entry *e, struct DateStamp *ds) {
	static const UWORD before[12] = { 0, 31, 59, 90, 120, 151,
					  181, 212, 243, 273, 304, 334 };
	UWORD y;
	LONG days;

	ds->ds_Days = ds->ds_Minute = ds->ds_Tick = 0;
	if (e->year < 1978)
		return;
	days = before[e->month - 1] + e->day - 1;
	if (e->month > 2 && (e->year & 3) == 0)
		days++;
	for (y = 1978; y < e->year; y++)
		days += (y & 3) == 0 ? 366 : 365; // valid 1901-2099
	ds->ds_Days = days;
	ds->ds_Minute = e->hour * 60 + e->minute;
	ds->ds_Tick = e->second * TICKS_PER_SECOND;
}

static void fib_to_entry(const struct FileInfoBlock *fib, struct fm_entry *e) {
	const UBYTE *src = (const UBYTE *)fib->fib_FileName;
	int i;

	for (i = 0; i < FM_MAX_NAME - 1 && src[i]; i++)
		e->name[i] = src[i];
	e->name[i] = 0;
	e->is_dir = fib->fib_DirEntryType > 0;
	e->type = e->is_dir ? FM_TYPE_DIR : FM_TYPE_FILE;
	e->prot = (ULONG)fib->fib_Protection ^ ADOS_INVERTED_BITS;
	e->size = e->is_dir ? 0 : (ULONG)fib->fib_Size;
	// Size on disk: the header block, the data blocks and, past 72 data
	// blocks, one extension block per 72 more (OFS/FFS, 512-byte blocks).
	{
		ULONG data = fib->fib_NumBlocks > 0 ? (ULONG)fib->fib_NumBlocks : 0;
		ULONG ext = data > 72 ? (data - 72 + 71) / 72 : 0;
		e->disk_size = (1 + data + ext) * 512;
	}
	days_to_date(fib->fib_Date.ds_Days, e);
	e->hour = (UBYTE)(fib->fib_Date.ds_Minute / 60);
	e->minute = (UBYTE)(fib->fib_Date.ds_Minute % 60);
	e->second = (UBYTE)(fib->fib_Date.ds_Tick / TICKS_PER_SECOND);
}

struct fm_file *fm_ados_opendir(const char *path) {
	struct ados_dir *d = 0;
	int i;

	for (i = 0; i < FM_ADOS_MAX_DIRS; i++)
		if (!dirs[i].lock) {
			d = &dirs[i];
			break;
		}
	if (!d) {
		fail(FM_ERR_NOMEM); // handle table full
		return 0;
	}
	d->lock = Lock((CONST_STRPTR)path, ACCESS_READ);
	if (!d->lock) {
		fail_ioerr();
		return 0;
	}
	// Examine() the lock itself; it must be a directory to list it.
	{
		int bad = 0;
		if (!Examine(d->lock, &d->fib))
			bad = fail_ioerr();
		else if (d->fib.fib_DirEntryType <= 0)
			bad = fail(FM_ERR_NOTSUP); // a file, not a directory
		if (!bad)
			return (struct fm_file *)d;
		UnLock(d->lock);
		d->lock = 0;
		return 0;
	}
}

LONG fm_ados_readdir(struct fm_file *f, struct fm_entry *e) {
	struct ados_dir *d = (struct ados_dir *)f;

	if (!d || !d->lock)
		return FM_ERR_IO;
	if (!ExNext(d->lock, &d->fib)) {
		if (IoErr() == ERROR_NO_MORE_ENTRIES)
			return 0;
		return fail_ioerr();
	}
	fib_to_entry(&d->fib, e);
	// A soft link (ST_SOFTLINK, a positive type whatever it points to)
	// is what it points to: Lock follows it. RAM:Disk.info on Workbench
	// 3.x is one (-> ENVARC:Sys/def_RAM.info), and was shown as a drawer.
	// The entry keeps the link's name; a link whose target is missing
	// (or on a disk that is not there - no requester) counts as a file.
	if (d->fib.fib_DirEntryType == ST_SOFTLINK) {
		APTR old = fm_sys_quiet();
		BPTR was = CurrentDir(d->lock); // the name is relative to it
		BPTR l = Lock((CONST_STRPTR)d->fib.fib_FileName, ACCESS_READ);
		CurrentDir(was);
		if (l && Examine(l, &link_fib)) {
			e->is_dir = link_fib.fib_DirEntryType > 0;
			e->size = e->is_dir ? 0 : (ULONG)link_fib.fib_Size;
		} else {
			e->is_dir = 0;
			e->size = 0;
		}
		e->type = e->is_dir ? FM_TYPE_DIR : FM_TYPE_FILE;
		if (l)
			UnLock(l);
		fm_sys_loud(old);
	}
	return 1;
}

int fm_ados_closedir(struct fm_file *f) {
	struct ados_dir *d = (struct ados_dir *)f;

	if (!d || !d->lock)
		return FM_ERR_IO;
	UnLock(d->lock);
	d->lock = 0;
	return 0;
}

int fm_ados_stat(const char *path, struct fm_entry *e) {
	BPTR lock = Lock((CONST_STRPTR)path, ACCESS_READ);
	int ok;

	if (!lock)
		return fail_ioerr();
	ok = Examine(lock, &stat_fib);
	if (!ok)
		fail_ioerr();
	UnLock(lock);
	if (!ok)
		return last_fm_err;
	fib_to_entry(&stat_fib, e);
	return 0;
}

// ---- files ------------------------------------------------------------------

// Is the disk path is on write-protected?
static int disk_locked(const char *path) {
	static struct InfoData info __attribute__((aligned(4)));
	BPTR lock = Lock((CONST_STRPTR)path, ACCESS_READ);
	int r = lock && Info(lock, &info)
		&& info.id_DiskState == ID_WRITE_PROTECTED;
	if (lock)
		UnLock(lock);
	return r;
}

struct fm_file *fm_ados_open(const char *path, ULONG mode) {
	struct fm_entry e;
	int slot, have = fm_ados_stat(path, &e) == 0;

	for (slot = 0; slot < FM_ADOS_MAX_FILES; slot++)
		if (!files[slot])
			break;
	if (slot == FM_ADOS_MAX_FILES) {
		fail(FM_ERR_NOMEM);
		return 0;
	}
	if (have && e.is_dir) {
		fail(FM_ERR_NOTSUP);
		return 0;
	}
	if (mode == FM_OPEN_READ) {
		if (!have) {
			fail(FM_ERR_NOTFOUND);
			return 0;
		}
		if (!(e.prot & FM_PROT_READ)) {
			fail(FM_ERR_PROT);
			return 0;
		}
		files[slot] = Open((CONST_STRPTR)path, MODE_OLDFILE);
	} else if (mode == FM_OPEN_CHANGE && !have) {
		fail(FM_ERR_NOTFOUND);
		return 0;
	} else {
		if (have && !(e.prot & FM_PROT_WRITE)) {
			fail(FM_ERR_PROT);
			return 0;
		}
		if (mode == FM_OPEN_CHANGE && disk_locked(path)) {
			fail(FM_ERR_WPROT);
			return 0;
		}
		files[slot] = Open((CONST_STRPTR)path, mode == FM_OPEN_CHANGE
						       ? MODE_OLDFILE : MODE_NEWFILE);
	}
	if (!files[slot]) {
		fail_ioerr();
		return 0;
	}
	// Handles are slot index + 1 so NULL stays "no handle".
	return (struct fm_file *)(ULONG)(slot + 1);
}

static BPTR file_of(struct fm_file *f) {
	ULONG i = (ULONG)f;
	return (i >= 1 && i <= FM_ADOS_MAX_FILES) ? files[i - 1] : 0;
}

LONG fm_ados_read(struct fm_file *f, void *buf, ULONG len) {
	BPTR fh = file_of(f);
	LONG n;

	if (!fh)
		return fail(FM_ERR_IO);
	n = Read(fh, buf, (LONG)len);
	return n < 0 ? fail_ioerr() : n;
}

LONG fm_ados_write(struct fm_file *f, const void *buf, ULONG len) {
	BPTR fh = file_of(f);
	LONG n;

	if (!fh)
		return fail(FM_ERR_IO);
	n = Write(fh, (APTR)buf, (LONG)len);
	if (n != (LONG)len)
		return fail_ioerr(); // short write: usually disk full
	return n;
}

int fm_ados_close(struct fm_file *f) {
	ULONG i = (ULONG)f;

	if (i < 1 || i > FM_ADOS_MAX_FILES || !files[i - 1])
		return fail(FM_ERR_IO);
	Close(files[i - 1]);
	files[i - 1] = 0;
	return 0;
}

int fm_ados_seek(struct fm_file *f, ULONG pos) {
	BPTR fh = file_of(f);

	if (!fh)
		return fail(FM_ERR_IO);
	if (Seek(fh, (LONG)pos, OFFSET_BEGINNING) < 0)
		return fail_ioerr();
	return 0;
}

// ---- name-level operations ----------------------------------------------------

int fm_ados_set_prot(const char *path, ULONG mask, ULONG setbits,
		     ULONG clearbits) {
	struct fm_entry e;
	ULONG prot;
	int r = fm_ados_stat(path, &e);

	if (r)
		return r;
	prot = (e.prot & ~(clearbits & mask)) | (setbits & mask);
	if (!SetProtection((CONST_STRPTR)path,
			   (LONG)(prot ^ ADOS_INVERTED_BITS)))
		return fail_ioerr();
	return 0;
}

// SetFileDate() needs 2.0; the packet behind it works on every Kickstart
// (WB1.3's SetDate command uses it). It names the object relative to a
// lock on its drawer, which also finds the handler behind an assign.
int fm_ados_set_date(const char *path, const struct fm_entry *e) {
	static struct DateStamp ds __attribute__((aligned(4)));
	static UBYTE name[FM_MAX_PATH + 1] __attribute__((aligned(4))); // BSTR
	char dir[FM_MAX_PATH];
	int len = (int)strlen(path), cut, i;
	LONG ok, err = 0;
	BPTR lock;

	for (cut = len; cut > 0 && path[cut - 1] != '/' && path[cut - 1] != ':';
	     cut--)
		;
	if (!cut || cut == len || len >= FM_MAX_PATH)
		return fail(FM_ERR_NOTSUP); // no name: a volume
	name[0] = (UBYTE)(len - cut);
	for (i = cut; i < len; i++)
		name[1 + i - cut] = (UBYTE)path[i];
	i = path[cut - 1] == ':' ? cut : cut - 1; // "Vol:" but "Vol:dir"
	memcpy(dir, path, (unsigned long)i);
	dir[i] = 0;
	entry_to_stamp(e, &ds);
	lock = Lock((CONST_STRPTR)dir, ACCESS_READ);
	if (!lock)
		return fail_ioerr();
	ok = fm_doslist_packet4(((struct FileLock *)BADDR(lock))->fl_Task,
				ACTION_SET_DATE, 0, (LONG)lock,
				(LONG)((ULONG)name >> 2), (LONG)&ds, &err);
	UnLock(lock);
	if (!ok) {
		fail(FM_ERR_IO);
		last_error = err;
		return FM_ERR_IO;
	}
	return 0;
}

int fm_ados_get_comment(const char *path, char *out) {
	struct fm_entry e;
	int r = fm_ados_stat(path, &e);

	out[0] = 0;
	if (!r)
		fm_comment_copy(out, (const UBYTE *)stat_fib.fib_Comment,
				FM_MAX_COMMENT);
	return r;
}

int fm_ados_set_comment(const char *path, const char *text) {
	APTR old = fm_sys_quiet();
	int r = 0;

	if (!SetComment((CONST_STRPTR)path, (CONST_STRPTR)text))
		r = fail_ioerr();
	fm_sys_loud(old);
	return r;
}

int fm_ados_unlink(const char *path, int force) {
	struct fm_entry e;
	int r = fm_ados_stat(path, &e);

	if (r)
		return r;
	if (!(e.prot & FM_PROT_DELETE)) {
		if (!force)
			return fail(FM_ERR_PROT);
		r = fm_ados_set_prot(path, FM_PROT_DELETE, FM_PROT_DELETE, 0);
		if (r)
			return r;
	}
	if (!DeleteFile((CONST_STRPTR)path))
		return fail_ioerr();
	return 0;
}

int fm_ados_rename(const char *oldpath, const char *newpath) {
	if (!Rename((CONST_STRPTR)oldpath, (CONST_STRPTR)newpath))
		return fail_ioerr();
	return 0;
}

int fm_ados_mkdir(const char *path) {
	struct fm_entry e;
	BPTR l;

	// The KS1.3 RAM: handler "succeeds" on an existing name, so check
	// first to report the same FM_ERR_EXISTS on every filesystem.
	if (fm_ados_stat(path, &e) == 0)
		return fail(FM_ERR_EXISTS);
	l = CreateDir((CONST_STRPTR)path);
	if (!l)
		return fail_ioerr();
	UnLock(l);
	return 0;
}

int fm_ados_volinfo(const char *path, ULONG *free_kb, ULONG *total_kb) {
	static struct InfoData info __attribute__((aligned(4)));
	char dev[FM_DEV_NAME];
	int ram = 0;
	BPTR lock = Lock((CONST_STRPTR)path, ACCESS_READ);
	ULONG kb_per_block;
	int ok;

	if (!lock)
		return fail_ioerr();
	ok = Info(lock, &info);
	if (!ok)
		fail_ioerr();
	dev[0] = 0;
	if (ok && info.id_NumBlocksUsed >= info.id_NumBlocks)
		ram = fm_doslist_lock_id(lock, dev) && dev[0]
		      && fm_doslist_drive_kind(dev) == FM_DRIVE_RAM;
	UnLock(lock);
	if (!ok)
		return last_fm_err;
	// Work in KB so multi-gigabyte volumes cannot overflow a ULONG.
	kb_per_block = (ULONG)info.id_BytesPerBlock / 1024;
	if (kb_per_block) {
		*total_kb = (ULONG)info.id_NumBlocks * kb_per_block;
		*free_kb = (ULONG)(info.id_NumBlocks - info.id_NumBlocksUsed)
			   * kb_per_block;
	} else { // blocks smaller than 1K (e.g. 512-byte OFS data blocks)
		ULONG bpb = (ULONG)info.id_BytesPerBlock;
		*total_kb = (ULONG)info.id_NumBlocks / (1024 / (bpb ? bpb : 512));
		*free_kb = (ULONG)(info.id_NumBlocks - info.id_NumBlocksUsed)
			   / (1024 / (bpb ? bpb : 512));
	}
	if (ram) { // KS1.3's RAM: always says that it is full
		*free_kb = AvailMem(MEMF_PUBLIC) >> 10;
		*total_kb += *free_kb;
	}
	return 0;
}

// ---- typed locations (change address-toolbar) -------------------------------
// The longest leading part of the text that AmigaDOS can Lock (whole text,
// then cut back at each '/', then just "NAME:") is turned into its volume
// path - NameFromLock on 2.0+, a ParentDir/Examine walk on 1.3 - and the
// rest (inside an archive) is appended as typed.

static int lock_path(BPTR lock, char *out) {
	struct FileInfoBlock *fib;
	char tmp[FM_MAX_PATH];
	BPTR l, parent;
	int len = 0, ok = 1;

	if (DOSBase->dl_lib.lib_Version >= 36)
		return NameFromLock(lock, (STRPTR)out, FM_MAX_PATH) ? 0
								   : FM_ERR_NOTFOUND;
	fib = (struct FileInfoBlock *)AllocMem(sizeof(*fib), MEMF_PUBLIC);
	if (!fib)
		return FM_ERR_NOMEM;
	out[0] = 0;
	l = DupLock(lock);
	while (l && ok) {
		int nl, i;
		if (!Examine(l, fib)) {
			ok = 0;
			break;
		}
		parent = ParentDir(l);
		nl = (int)strlen((const char *)fib->fib_FileName);
		// out = name + (':' at the top, else '/') + out
		if (nl + 1 + len >= FM_MAX_PATH) {
			ok = 0;
			UnLock(parent);
			break;
		}
		memcpy(tmp, out, (unsigned long)len + 1);
		memcpy(out, fib->fib_FileName, (unsigned long)nl);
		out[nl] = parent ? '/' : ':';
		for (i = 0; i <= len; i++)
			out[nl + 1 + i] = tmp[i];
		len += nl + 1;
		UnLock(l);
		l = parent;
	}
	if (l)
		UnLock(l);
	FreeMem(fib, sizeof(*fib));
	if (ok && len > 1 && out[len - 1] == '/')
		out[--len] = 0; // "Vol:dir/" -> "Vol:dir"
	return ok ? 0 : FM_ERR_NOTFOUND;
}

// The disk's location, which is not always its name (fm_volume.h). typed: what
// the lock was made from. AmigaDOS does not mount an exact copy of a mounted
// disk and takes "DF1:" for the disk it copies, in another drive: that is
// not what was asked for.
static int lock_location(const char *typed, BPTR lock, char *out) {
	char p[FM_VOL_NAME], dev[FM_MAX_DEV];
	int i, r = lock_path(lock, out);
	if (r)
		return r;
	for (i = 0; typed[i] && typed[i] != ':' && i < FM_VOL_NAME - 1; i++)
		p[i] = typed[i];
	p[i] = 0;
	if (fm_doslist_is_drive(p) && fm_doslist_lock_id((LONG)lock, dev)
	    && dev[0] && fm_name_cmp(p, dev) != 0)
		return FM_ERR_NOTFOUND;
	fm_volume_fix((LONG)lock, out);
	return 0;
}

// A floppy's type tells. Others may lie: RAM: and a PC folder say they are
// old AmigaDOS disks and take 107. There, a file with the longest name shows
// what is left of it.
static int fm_ados_name_max(const char *path) {
	static struct InfoData inf __attribute__((aligned(4)));
	static char t[FM_MAX_PATH];
	char dev[FM_MAX_DEV];
	int n, i, r = 0;
	APTR old = fm_sys_quiet();
	BPTR l = Lock((CONST_STRPTR)path, ACCESS_READ), f;

	if (!l) {
		fm_sys_loud(old);
		return fail_ioerr();
	}
	if (fm_doslist_lock_id((LONG)l, dev) && dev[0]
	    && fm_doslist_drive_kind(dev) == FM_DRIVE_FLOPPY)
		r = Info(l, &inf) && (inf.id_DiskType & 0xFF) >= 6 ? 106 : 30;
	UnLock(l);
	if (!r) {
		r = 30; // when it cannot be found out, what every disk takes
		for (n = 0; path[n] && path[n] != ':'; n++)
			;
		n++; // at the top of the volume: a deep path leaves no room
		memcpy(t, path, (unsigned long)n);
		i = fm_append(t, n, sizeof(t), "FileManager.name-test.");
		while (i < n + FM_MAX_NAME - 1)
			t[i++] = 'x';
		t[i] = 0;
		f = Open((CONST_STRPTR)t, MODE_NEWFILE);
		if (f) {
			Close(f);
			l = Lock((CONST_STRPTR)t, ACCESS_READ);
			if (l && Examine(l, &stat_fib))
				r = (int)strlen((const char *)stat_fib.fib_FileName);
			if (l)
				UnLock(l);
			DeleteFile((CONST_STRPTR)t);
		}
	}
	fm_sys_loud(old);
	return r;
}

static int fm_ados_canonical(const char *in, char *out) {
	char t[FM_MAX_PATH];
	int len = 0, colon = -1, k, err = FM_ERR_NOTFOUND;
	APTR old;

	for (k = 0; in[k] && len < FM_MAX_PATH - 1; k++)
		if (in[k] >= ' ') { // (an Esc typed on 1.3)
			if (in[k] == ':' && colon < 0)
				colon = len;
			t[len++] = in[k];
		}
	while (len && t[len - 1] == ' ')
		len--;
	t[len] = 0;
	if (colon < 1)
		return FM_ERR_NOTFOUND; // a full location: NAME:...
	old = fm_sys_quiet();
	for (k = len; k > colon; k--) {
		BPTR l;
		char save;
		if (k < len && t[k] != '/')
			continue;
		save = t[k];
		t[k] = 0;
		l = Lock((CONST_STRPTR)t, ACCESS_READ);
		t[k] = save;
		if (!l)
			continue;
		err = lock_location(t, l, out);
		UnLock(l);
		if (!err && k < len) { // append the rest ("/sub" after an archive)
			int ol = (int)strlen(out), j = k;
			if (t[j] == '/' && ol && out[ol - 1] == ':')
				j++; // "Vol:" + "/a" -> "Vol:a"; else keep the '/'
			while (t[j] && ol < FM_MAX_PATH - 1)
				out[ol++] = t[j++];
			out[ol] = 0;
		}
		break;
	}
	if (err && k == colon) { // nothing locked: try just "NAME:"
		BPTR l;
		char save = t[colon + 1];
		t[colon + 1] = 0;
		l = Lock((CONST_STRPTR)t, ACCESS_READ);
		t[colon + 1] = save;
		if (l) {
			err = lock_location(t, l, out);
			UnLock(l);
			if (!err) {
				int ol = (int)strlen(out), j = colon + 1;
				if (t[j] == '/')
					j++;
				while (t[j] && ol < FM_MAX_PATH - 1)
					out[ol++] = t[j++];
				out[ol] = 0;
			}
		}
	}
	fm_sys_loud(old);
	return err;
}

static int fm_ados_roots(char name[][FM_VOL_NAME], char dev[][FM_MAX_DEV],
			 ULONG id[], int max) {
	return fm_doslist_volumes(name, dev, id, max);
}

static int fm_ados_empty_drives(char dev[][FM_MAX_DEV], UBYTE state[],
				int max) {
	return fm_doslist_empty_drives(dev, state, max);
}

const struct fm_provider_ops fm_amigados_ops = {
	.name = "amigados",
	.attributes = FM_ATTR_SIZE | FM_ATTR_DATE | FM_ATTR_PROT
		      | FM_ATTR_PROTSET | FM_ATTR_WRITE | FM_ATTR_NATIVE,
	.prot_bits = FM_PROT_ALL, // all of hsparwed round-trip losslessly
	.claims = 0, // default provider: every path no other provider claims
	.error = ados_error,
	.opendir = fm_ados_opendir,
	.readdir = fm_ados_readdir,
	.closedir = fm_ados_closedir,
	.stat = fm_ados_stat,
	.open = fm_ados_open,
	.read = fm_ados_read,
	.write = fm_ados_write,
	.close = fm_ados_close,
	.seek = fm_ados_seek,
	.unlink = fm_ados_unlink,
	.rename = fm_ados_rename,
	.mkdir = fm_ados_mkdir,
	.set_prot = fm_ados_set_prot,
	.set_date = fm_ados_set_date,
	.get_comment = fm_ados_get_comment,
	.set_comment = fm_ados_set_comment,
	.volinfo = fm_ados_volinfo,
	.name_max = fm_ados_name_max,
	.roots = fm_ados_roots, // mounted volumes from the DosList
	.empty_drives = fm_ados_empty_drives,
	.drive_kind = fm_doslist_drive_kind, // from the drive's device node
	.canonical = fm_ados_canonical, // typed locations as volume paths
};
