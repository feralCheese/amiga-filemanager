// fm_arc - changing an archive (change changing-archives): what fm_zip and
// fm_lha have in common. One archive is changed at a time.
//
// A session starts with fm_arc_begin() and ends with fm_arc_flush(). Asking
// about names starts one, too (fm_arc_look), so that a command searches an
// archive on the disk only once. It changes an archive in one of two ways:
//   append   new entries go behind the old ones in the same file; the old
//            bytes stay as they are.
//   rewrite  as soon as something has to go or to be renamed: a second file
//            beside the archive gets the new entries, then (in flush())
//            everything that stays, and takes the archive's place. Until
//            then the archive is not touched.
// An archive that does not exist is created by the first write into it.
//
// While a session runs there is an index of all entries in memory, so that
// questions about names need no search on the disk.
#pragma once

#include "fm_provider.h"

#define FM_ARC_NONE 0xFFFFFFFFUL

// An entry, or a drawer that exists only as part of an entry's path.
struct fm_arc_rec {
	ULONG hash;    // of the full name, without case
	ULONG parent;  // ... of the drawer it is in
	ULONG at;      // its header: the format's own offset
	UWORD flags;
};
#define FM_ARC_NEW  1  // at is in the file being written, not in the old one
#define FM_ARC_SUB  2  // only a drawer on the way to the entry at
#define FM_ARC_HID  4  // not listed (a symbolic link); kept with the rest
#define FM_ARC_GONE 8  // deleted or replaced
#define FM_ARC_MOVED 16 // renamed itself (not only a drawer above it)
#define FM_ARC_TAG  32 // fm_arc: a mark of the moment
#define FM_ARC_WAS  64 // replaced by the entry written last (see fm_arc_cut)

#define FM_ARC_BLOCK 52
struct fm_arc_blk {
	struct fm_arc_blk *next;
	UWORD n;
	struct fm_arc_rec r[FM_ARC_BLOCK];
};

// What a format tells about the entry at rec->at.
struct fm_arc_info {
	char name[FM_MAX_PATH]; // full, without a '/' at the end
	ULONG prot, csize;
	UBYTE dir;
};

struct fm_arc_fmt {
	const struct fm_provider_ops *ops;
	// Split a path into the archive's own and what follows in it.
	int (*split)(const char *path, char *arch, const char **rel);
	// Open the old archive, check all of it that can be checked quickly,
	// and fm_arc_add() its entries in the order they are stored.
	int (*scan)(void);
	void (*unscan)(void);
	int (*info)(const struct fm_arc_rec *rec, struct fm_arc_info *i);
	// Read from the old archive: a count, 0 at its end, or FM_ERR_*.
	LONG (*oread)(ULONG off, UBYTE *buf, ULONG n);
	// The archive is open for changing: set pos, where new entries go,
	// and make sure that the end can be written whatever happens.
	int (*extend)(void);
	int (*mkdir)(const char *rel);
	// Write what stays of the old archive (rewrite) and the end.
	int (*finish)(void);
	// Does the archive at path read well, with count entries?
	int (*check)(const char *path, ULONG count);
	int (*pack)(void);       // take the packer's memory
	void (*unpack)(void);    // give it back
};

enum { FM_ARC_OFF, FM_ARC_KEEP, FM_ARC_CREATE, FM_ARC_APPEND, FM_ARC_REWRITE };

struct fm_arc_ren;

struct fm_arc {
	const struct fm_arc_fmt *fmt;
	const struct fm_provider_ops *u; // the provider the archive file is in
	struct fm_file *f;    // the file being written
	ULONG fpos;           // its position
	ULONG pos;            // end of the last complete entry in it
	ULONG high;           // its size: the highest byte written so far
	ULONG last;           // the entry written last (FM_ARC_NONE: none)
	ULONG added;          // entries at or behind this offset of the old
	                      // archive were added by this command
	ULONG hold_at;        // this byte is written as 0 until the end
	ULONG old_size, old_date, old_prot;
	ULONG gone;           // packed bytes of what was deleted
	ULONG nold, nnew;     // entries: old ones, new ones
	struct fm_arc_blk *first, *tail;
	struct fm_arc_ren *rens, *newest;
	char *tmp;            // 2 * FM_MAX_PATH: the new file, the old one aside
	UBYTE *buf;           // for copying
	ULONG bufsize, buffed, bufat;
	fm_flush_step step;
	void *ctx;
	ULONG done;           // bytes copied
	int failed;           // FM_ERR_* of a write that failed
	int lost;             // ... after which something that had been
	                      // reported as done is not there
	UBYTE mode, writing, packing, replace;
	UBYTE hold;           // what belongs at hold_at
	// The entry being written, for the formats.
	ULONG cur, data, crc, usize, csize;
	ULONG dostime;        // the time of the command, in MS-DOS form
	char arch[FM_MAX_PATH];
};
extern struct fm_arc fm_arc;

// 1 if a session of fmt is changing the archive arch.
int fm_arc_active(const struct fm_arc_fmt *fmt, const char *arch);
// ... and its file is being written. (Before a rewrite takes its place the old
// one can still be listed and read, as it was.)
int fm_arc_writing(const struct fm_arc_fmt *fmt, const char *arch);
// Start a session for arch, or go on with it. 0 or FM_ERR_*.
int fm_arc_begin(const struct fm_arc_fmt *fmt, const char *arch);
// The same for the archive path is in. *rel: what it is in the archive.
int fm_arc_session(const struct fm_arc_fmt *fmt, const char *path,
		   const char **rel);
// For questions about arch: a session, unless another archive is being changed
// or the memory is short. 1 = there is one.
int fm_arc_look(const struct fm_arc_fmt *fmt, const char *arch);
// The user is asked something, and may take the disk out meanwhile: close an
// archive that was only looked at.
void fm_arc_let_go(void);
// 1 if path is in the archive of a running session of fmt.
int fm_arc_inside(const struct fm_arc_fmt *fmt, const char *path,
		  const char **rel);
// Operations of the providers, by path. 0 or FM_ERR_*; ASK_ADDED: 1 = yes.
enum { FM_ARC_DEL, FM_ARC_TREE, FM_ARC_FORCE, FM_ARC_ASK_ADDED };
int fm_arc_at(const struct fm_arc_fmt *fmt, const char *path, int what);
int fm_arc_move(const struct fm_arc_fmt *fmt, const char *from, const char *to);
int fm_arc_can_change(const struct fm_arc_fmt *fmt, const char *path,
		      ULONG bytes);
// Take the packer's memory, unless that has been done.
int fm_arc_pack(void);
// Something will be written: open the file for it.
int fm_arc_out(void);
// Something has to go: change over to rewriting.
int fm_arc_rewrite(void);

// The object rel in the archive as it will be: 1 file, 2 drawer, 0 not
// there, FM_ERR_*. *rec and *i may be NULL.
int fm_arc_find(const char *rel, struct fm_arc_rec **rec, struct fm_arc_info *i);
int fm_arc_add(const char *name, ULONG at, UWORD flags);
int fm_arc_unlink(const char *rel);
int fm_arc_unlink_tree(const char *rel, int force);
int fm_arc_rename(const char *rel, const char *to);
int fm_arc_added(const char *rel);
// The replaced entry goes now that the one written for it is complete.
int fm_arc_replaced(void);
// Take back the entry written last; what it replaced is there again.
void fm_arc_cut(void);
// Writing the header of the finished entry at failed (err): it goes, with
// all after it, and fm_arc_flush() will say so. Returns err.
int fm_arc_broken(ULONG at, int err);
int fm_arc_flush(int err, fm_flush_step step, void *ctx);

// The name an old entry gets. 1 = another one than name (which is changed),
// 0 = the same, FM_ERR_LONG.
int fm_arc_newname(char *name);

// Is there room for the archive once more, and extra bytes? 0 or FM_ERR_ROOM.
int fm_arc_room(const struct fm_provider_ops *u, const char *arch, ULONG bytes);

// The file being written.
int fm_arc_put(ULONG off, const UBYTE *buf, ULONG n);
int fm_arc_get(ULONG off, UBYTE *buf, ULONG n);
// Copy n bytes at off of the old archive to pos, and move pos on.
int fm_arc_copy(ULONG off, ULONG n);
// Many small pieces one after the other, from pos on; emit(0, 0) writes
// what is left. pos moves on.
int fm_arc_emit(const UBYTE *buf, ULONG n);

extern ULONG fm_arc_need_kb; // see FM_ERR_ROOM
int fm_arc_len(const char *rel); // without '/' at the end
int fm_arc_same_ci(const char *a, const char *b);
int fm_arc_prefix_ci(const char *s, const char *p, int n);
ULONG fm_arc_hash(const char *s, int n);

// Each record in turn: for (b = fm_arc.first, i = 0; (rec = fm_arc_each(&b, &i));)
struct fm_arc_rec *fm_arc_each(struct fm_arc_blk **b, UWORD *i);
