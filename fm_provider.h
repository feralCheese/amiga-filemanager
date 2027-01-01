// fm_provider - filesystem provider abstraction (design D3/D4).
//
// All browsing and file operations go through this interface; the UI never
// contains provider-specific branches. The header (and everything built on
// it) MUST stay free of AmigaDOS- and ZIP-specific members so a future LHA
// provider can slot in unchanged (tasks.md LHA-contract requirement).
//
// Conventions:
//   - A location is a NUL-terminated path string understood by exactly one
//     provider, e.g. "DF0:Work" (amigados) or "DF0:Games.zip/level1.bin"
//     (zip). Providers own the parsing of their prefixes.
//   - Listing is always streamed (readdir one entry at a time); no provider
//     caches a whole directory (design D5 / 512K budget).
//   - Return convention: 0 = success, negative = -FM_ERR_*.

#pragma once

#include <exec/types.h>

#define FM_MAX_PATH 256 // 255 characters: the most AmigaDOS takes (a BSTR)
#define FM_MAX_NAME 108 // an object's full name with its NUL (fib_FileName)
#define FM_VOL_NAME 32  // a volume's, assign's or drive's name
// A name that must not be used ends in one of these characters, and
// fm_path_join() refuses it: it was cut, and could be another object's.
#define FM_NAME_CUT  1  // longer than FM_MAX_NAME - 1 (in an archive)
#define FM_NAME_LOST 2  // no memory to keep it (fm_name)
// Levels of drawers in each other that a command goes through, the one it
// starts with included. It holds a listing open for each (change
// deep-drawers); one more is where it stands.
#define FM_MAX_DEPTH 32
#define FM_MAX_DEV 8   // device name of a root ("DF0"), see roots()
#define FM_MAX_COMMENT 80 // an object's comment with its NUL (fib_Comment)

// --- Amiga protection bits: the PRIMARY attribute vocabulary (design D4).
// Bit positions match AmigaDOS fib_Protection (FIBB_*); h (hidden) is bit 7,
// the eighth column of the KS1.3 List command ("hsparwed").
// Logic is POSITIVE for every bit: set = the flag/permission is present (the
// letter shows in "hsparwed"). AmigaDOS stores r/w/e/d inverted (set =
// denied), so the AmigaDOS provider flips bits 0-3 on the way in and out;
// other providers never see that quirk.
#define FM_PROT_DELETE  (1L << 0) // d
#define FM_PROT_EXECUTE (1L << 1) // e
#define FM_PROT_WRITE   (1L << 2) // w
#define FM_PROT_READ    (1L << 3) // r
#define FM_PROT_ARCHIVE (1L << 4) // a
#define FM_PROT_PURE    (1L << 5) // p
#define FM_PROT_SCRIPT  (1L << 6) // s
#define FM_PROT_HIDDEN  (1L << 7)  // h
// Everything a user may edit in the attribute dialog; round-trips losslessly
// for AmigaDOS entries.
#define FM_PROT_ALL (FM_PROT_DELETE | FM_PROT_EXECUTE | FM_PROT_WRITE | \
                     FM_PROT_READ | FM_PROT_ARCHIVE | FM_PROT_PURE | \
                     FM_PROT_SCRIPT | FM_PROT_HIDDEN)

// --- Attribute support: what a provider can show/edit (spec: attribute
// dialogs filter by this mask).
#define FM_ATTR_SIZE   (1L << 0)
#define FM_ATTR_DATE   (1L << 1)
#define FM_ATTR_PROT   (1L << 2) // protection bits present
#define FM_ATTR_PROTSET (1L << 3) // protection bits editable
#define FM_ATTR_WRITE  (1L << 4) // write/open supported (drag & drop target)
// Locations are real system paths: other programs, a CLI and icon.library
// can use them directly (run a program, CLI Here, .info lookup). Archive
// contents are not.
#define FM_ATTR_NATIVE (1L << 5)

// --- Entry kinds.
#define FM_TYPE_DIR  1
#define FM_TYPE_FILE 2

// --- Errors.
enum fm_err {
	FM_ERR_IO = -1,
	FM_ERR_NOTFOUND = -2,
	FM_ERR_EXISTS = -3,
	FM_ERR_PROT = -4,    // protection bit conflict (e.g. delete with d unset)
	FM_ERR_NOMEM = -5,
	FM_ERR_NOTSUP = -6,
	FM_ERR_BADARCHIVE = -7,
	FM_ERR_CANCEL = -8,   // progress hook asked to stop
	FM_ERR_XDEV = -9,     // rename across volumes/providers: copy+delete
	FM_ERR_NOTEMPTY = -10, // directory not empty
	FM_ERR_FULL = -11,    // destination full
	FM_ERR_INUSE = -12,   // object in use (e.g. a drawer held by an assign)
	FM_ERR_LONG = -14,    // a name or path longer than can be used
	FM_ERR_DISK = -13,    // another disk is where the path leads (fm_volume)
	FM_ERR_WPROT = -16,   // the disk is write-protected
	FM_ERR_ROOM = -15,    // no room to write an archive anew: it takes
	                      // fm_arc_need_kb of free space
	FM_ERR_DEEP = -17,    // more than FM_MAX_DEPTH drawers in each other
};

struct fm_provider; // opaque; registered implementations (amigados, zip, ...)

// Common entry: native protection bits + size + date, per the spec.
struct fm_entry {
	UBYTE  name[FM_MAX_NAME]; // NUL-terminated
	ULONG  type;              // FM_TYPE_DIR / FM_TYPE_FILE
	ULONG  prot;              // FM_PROT_* (providers fill what they support)
	ULONG  size;              // bytes (FM_ATTR_SIZE)
	ULONG  disk_size;         // bytes it occupies where it is stored (on
	                          // the volume, or packed in an archive);
	                          // 0 = unknown
	UWORD  year;              // full year, e.g. 1988 (FM_ATTR_DATE)
	UBYTE  month;             // 1-12
	UBYTE  day;               // 1-31
	UBYTE  hour;              // 0-23
	UBYTE  minute;            // 0-59
	UBYTE  is_dir;            // convenience mirror of type == FM_TYPE_DIR
	UBYTE  second;            // 0-59 (change keep-file-dates); 0 in an
	                          // entry rebuilt from the pane's cache
};

// Open file/stream handle (opaque to callers).
struct fm_file;

// File access modes for open().
#define FM_OPEN_READ  1
#define FM_OPEN_WRITE 2
#define FM_OPEN_CHANGE 3  // read and write an existing file, which keeps
                          // what is in it (providers with FM_ATTR_NATIVE);
                          // FM_ERR_WPROT, not a requester, if it cannot be
#define FM_OPEN_REPLACE 4 // archives: write an entry that takes the place of
                          // the one with that name when it is complete

// How far finishing an archive has got, in bytes. Not 0 = cancel.
typedef int (*fm_flush_step)(void *ctx, ULONG done, ULONG total);

// Provider operation table. Every function is mandatory except where a
// comment says a provider may return -FM_ERR_NOTSUP.
struct fm_provider_ops {
	const char *name;       // "amigados", "zip", "lha", ...
	ULONG       attributes; // FM_ATTR_* this provider supports
	ULONG       prot_bits;  // FM_PROT_* bits it stores: the attribute
	                        // editor offers only these (spec)
	// Archive providers that create archives: the file name extension
	// that makes copying into "<name><ext>/" create one (".zip"). NULL if
	// the provider creates none.
	const char *archive_ext;

	// How strongly this provider claims path: 0 = not at all, higher wins.
	// NULL = default provider, used when nothing else claims the path.
	int (*claims)(const char *path);
	// FM_ERR_* explaining the last NULL from opendir()/open().
	int (*error)(void);

	// Stream the entries of a directory-like location (volume root, folder,
	// or archive). Returns the handle or NULL.
	struct fm_file *(*opendir)(const char *path);
	// Next entry; fills *e. 1 = got one, 0 = end of listing, <0 = error.
	LONG (*readdir)(struct fm_file *d, struct fm_entry *e);
	int (*closedir)(struct fm_file *d);

	// Stat a single location.
	int (*stat)(const char *path, struct fm_entry *e);

	// Byte-level file access (streaming; bounded buffers, design D5).
	struct fm_file *(*open)(const char *path, ULONG mode);
	LONG (*read)(struct fm_file *f, void *buf, ULONG len);
	LONG (*write)(struct fm_file *f, const void *buf, ULONG len);
	int (*close)(struct fm_file *f);
	// Optional (may be NULL): move f's position to pos bytes from the
	// start. Returns 0 or FM_ERR_*. Archive providers need it to reach a
	// directory kept at the end of the archive file.
	int (*seek)(struct fm_file *f, ULONG pos);

	// Name-level operations. unlink() enforces FM_PROT_DELETE (returns
	// FM_ERR_PROT) unless force is set; directories must be empty.
	// rename() returns FM_ERR_XDEV when the target is on another volume.
	// set_prot(): new = (old & ~(clear & mask)) | (set & mask), restricted
	// to the bits the provider supports.
	// open() enforces FM_PROT_READ / FM_PROT_WRITE (an existing file is
	// replaced on FM_OPEN_WRITE).
	int (*unlink)(const char *path, int force);
	int (*rename)(const char *oldpath, const char *newpath);
	int (*mkdir)(const char *path);
	int (*set_prot)(const char *path, ULONG mask, ULONG setbits, ULONG clearbits);
	// Optional (may be NULL): give path the date and time in e (its other
	// fields are ignored; the caller has checked fm_date_usable()). A date
	// the target cannot store becomes the nearest one it can. Returns 0
	// or FM_ERR_*; no requester (change keep-file-dates).
	int (*set_date)(const char *path, const struct fm_entry *e);
	// Comments (change keep-file-comments); each may be NULL. Not part of
	// fm_entry: 80 bytes more in every directory walk.
	// get_comment(): path's comment into out (FM_MAX_COMMENT bytes), ""
	// if it has none. Cheap straight after stat() of the same path.
	// set_comment(): give a finished object its comment; no requester.
	// next_comment(): the comment of the entry that the next open() for
	// writing or mkdir() creates - for archives, whose headers are
	// written before the data and cannot grow. Used up by that call,
	// also when it fails.
	int (*get_comment)(const char *path, char *out);
	int (*set_comment)(const char *path, const char *text);
	void (*next_comment)(const char *text);

	// Optional (may be NULL): free and total space, in KB, of the volume
	// holding path - for the status bar. Returns 0 or FM_ERR_*.
	int (*volinfo)(const char *path, ULONG *free_kb, ULONG *total_kb);

	// Optional (may be NULL: no limit but FM_MAX_NAME): how many characters
	// a name in the drawer path may have. AmigaDOS cuts a longer one and
	// says nothing. May make a file there and delete it, to find out.
	int (*name_max)(const char *path);

	// Optional (may be NULL): finish writes made under the location path
	// (a batch of copies into it is complete). Archive providers write
	// their index here; until then a new archive is incomplete. Callers
	// flush the destination after every batch, also after an error or
	// cancel, which they pass on in err. Something deleted, renamed or
	// replaced in an archive takes effect here, or not at all: with err,
	// it is dropped. Returns 0 if everything reported as done is there,
	// else FM_ERR_*. step (may be NULL) is called while an archive is
	// written anew.
	int (*flush)(const char *path, int err, fm_flush_step step, void *ctx);
	// Archives only (NULL elsewhere; change changing-archives):
	// unlink_tree(): delete path with everything in it at once. Nothing
	//   is deleted if any of it is protected (FM_ERR_PROT), unless force.
	// added(): was path written since the last flush()?
	// can_change(): could something be deleted from the archive path is
	//   in, with bytes less free space on its disk? 0 or FM_ERR_*.
	// In an archive, a listing that was opened before a change goes on
	// to show the archive as it was.
	int (*unlink_tree)(const char *path, int force);
	int (*added)(const char *path);
	int (*can_change)(const char *path, ULONG bytes);
	// Optional (may be NULL): no command is running. Give back memory
	// that was kept for the length of a command (change memory-and-long-
	// names: unpacking takes 33K, half of what a 512K Amiga has free).
	void (*idle)(void);

	// Optional (may be NULL): the provider's top-level locations, the
	// children of the "Computer" root. name[i] is the root's name; its
	// location is "<name>:" (the Amiga path namespace). dev[i] is the
	// drive or device serving it ("DF0"), or "". Returns the count or
	// FM_ERR_*.
	// Of two disks that share a name, each has its drive as its name
	// (fm_volume.h). id[i] tells disks apart, 0 = unknown.
	int (*roots)(char name[][FM_VOL_NAME], char dev[][FM_MAX_DEV],
		     ULONG id[], int max);

	// Optional (may be NULL): what kind of drive dev (a roots() dev[]
	// entry, "DF0") is - FM_DRIVE_* - from what the drive reports, not
	// its name; no disk is read (change drive-icons).
	int (*drive_kind)(const char *dev);

	// Optional (may be NULL): drives with no usable disk (change
	// tree-improvements): dev[i] ("DF1"), state[i] FM_DISK_* (never
	// FM_DISK_OK). Reads no disk and mounts nothing. Returns the count.
	int (*empty_drives)(char dev[][FM_MAX_DEV], UBYTE state[], int max);

	// Optional (may be NULL): in, a full location as typed ("SYS:Prefs",
	// "DF0:", "Work:a.lha/sub"), as the path the browser uses (volume
	// name, "Workbench:Prefs"): drive and assign names become the volume
	// path; a part past what exists (inside an archive) is kept as typed.
	// Quiet (no requesters). Returns 0 or FM_ERR_NOTFOUND (change
	// address-toolbar).
	int (*canonical)(const char *in, char *out);
};

// Drive kinds for volume icons (change drive-icons). Unknown drives are
// FM_DRIVE_HD.
enum fm_drive_kind {
	FM_DRIVE_HD, FM_DRIVE_FLOPPY, FM_DRIVE_RAM, FM_DRIVE_CD, FM_DRIVE_NET
};

// A drive's disk (change tree-improvements): OK is a mounted volume; the
// others are drives shown by their own name with this status.
enum fm_disk_state {
	FM_DISK_OK, FM_DISK_NONE, FM_DISK_NOTDOS, FM_DISK_BAD, FM_DISK_BUSY
};
// "No disk", "Not a DOS disk", "Unreadable disk", "Not mounted"; "" for OK.
const char *fm_disk_state_text(int state);

// One child of the computer root (fm_provider_computer).
struct fm_root {
	char name[FM_VOL_NAME]; // the volume, or the drive ("DF1") without a disk
	char dev[FM_MAX_DEV];   // the drive serving it, "" if none is known
	ULONG id;               // the disk (see roots()), 0 = none
	UBYTE kind;             // FM_DRIVE_*
	UBYTE state;            // FM_DISK_*
};

// 1 if e holds a real date and time (an archive entry may store none, or
// nonsense).
int fm_date_usable(const struct fm_entry *e);
// e's date and time as MS-DOS stores them in ZIP and LHA headers (date in
// the high word, 2-second steps). Years outside 1980-2107 become the
// nearest end of that range.
ULONG fm_dos_stamp(const struct fm_entry *e);

// For archive providers: stat() has just read path's header, so it leaves
// the comment here, and get_comment() need not search the archive again.
// Recalling forgets it. fm_comment_recall() returns 0 if it is not path's.
void fm_comment_remember(const char *path, const char *text);
int fm_comment_recall(const char *path, char *out);
// Copy at most n bytes of a comment, up to a NUL and to what AmigaDOS
// allows; out holds FM_MAX_COMMENT bytes.
void fm_comment_copy(char *out, const UBYTE *src, ULONG n);

// --- Registry: locations are routed to providers by their claims() score;
// the provider registered with claims == NULL takes everything else.
// Registered once at startup into a fixed table (FM_MAX_PROVIDERS).
#define FM_MAX_PROVIDERS 4
void fm_provider_register(const struct fm_provider_ops *ops);
// Returns the provider with the highest claims() score, else the default.
const struct fm_provider_ops *fm_provider_for_path(const char *path);
// Iterate all registered providers (index 0..n-1); returns count.
int fm_provider_list(const struct fm_provider_ops **out, int max);
// Tell every provider that no command is running (see idle()).
void fm_provider_idle(void);

// Locations inside a file: an archive's contents are named "<file>/..."
// ("DF0:Games.zip/" is the archive root, "DF0:Games.zip" the file itself).
// 1 if some provider other than the one holding the file browses path/
// as a directory-like location. The UI uses this to treat such files like
// drawers without knowing any format.
int fm_provider_browsable(const char *path);

// The kind of drive dev is (FM_DRIVE_*), from the first provider that
// knows; FM_DRIVE_HD when none does.
int fm_provider_drive_kind(const char *dev);

// A typed location as the browser's path (see canonical()), by the first
// provider that offers it. Returns 0 or FM_ERR_NOTFOUND.
int fm_provider_canonical(const char *in, char *out);

// All providers' roots (see roots()), in registration order; returns the
// count (at most max).
int fm_provider_roots(char name[][FM_VOL_NAME], char dev[][FM_MAX_DEV],
		      ULONG id[], int max);

// The computer root's children in the order the tree and the pane show
// them: mounted volumes and drives without a usable disk, by kind - RAM
// disk, floppies, hard disks (and unknown drives), CD/DVD, network/host -
// then by drive name with numbers by value (DH2 before DH10); volumes no
// drive is known for come last in their kind, by name. Returns the count.
int fm_provider_computer(struct fm_root out[], int max);

// The k-th registered provider (k = 0, 1, ...) that creates archives
// (archive_ext set), or NULL past the last: the UI offers one create
// command per such provider, named after it.
const struct fm_provider_ops *fm_provider_archiver(int k);