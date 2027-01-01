// fm_ops - provider-neutral file operations (task 2.3): copy, move, delete,
// rename, create-directory, with protection-bit checks and progress hooks.
// Everything goes through fm_provider_for_path(), so the same code works on
// any provider (AmigaDOS now, ZIP/LHA later) and across providers.
#pragma once

#include "fm_provider.h"

// Progress hook state, owned by the caller (the progress dialog in 4.1).
// The ops layer fills op/item/bytes and bumps items_done; items_total is
// the caller's own estimate (0 = unknown).
struct fm_progress {
	const char *op;    // "Copy", "Move", "Delete"
	const char *item;  // path of the current item (valid during update)
	ULONG bytes_done;  // of the current item
	ULONG bytes_total;
	ULONG bytes_all;   // bytes copied in the whole operation so far
	ULONG items_done;  // items completed so far
	ULONG items_total; // caller's estimate, 0 = unknown
	UBYTE no_items;    // set by fm_op_move: its delete half counts nothing
	// Called at the start of each item, after every buffer, and when an
	// item completes. Return nonzero to cancel: the operation stops, the
	// partially written file is removed, completed items stay (spec).
	int (*update)(struct fm_progress *p);
	void *user;
	// A name clash (change replace-existing): the file at dst (old) is
	// in the way of src. Return FM_CLASH_REPLACE, _SKIP or _CANCEL. Only
	// asked for a file meeting a file whose d bit allows it to go (and,
	// in an archive, that this command has not put there); a drawer
	// meeting a drawer is merged.
	// NULL: a clash fails the item with FM_ERR_EXISTS (no merging).
	int (*clash)(struct fm_progress *p, const char *dst,
		     const struct fm_entry *src, const struct fm_entry *old);
	ULONG skipped;     // items left as they were because of a clash
	int skip_err;      // why the last one was (FM_ERR_EXISTS, _PROT)
	ULONG comments_lost; // comments the destination would not take
	ULONG shortened;   // names too long for the destination
	// Changes to an archive that is written anew (change changing-
	// archives) take effect in fm_op_flush(), all or none.
	UBYTE held;        // there are some since fm_ops set this
	ULONG undone;      // moved items that are still in their old place
	ULONG bytes_sum;   // from the caller: bytes in all, 0 = unknown
};

#define FM_CLASH_REPLACE 1
#define FM_CLASH_SKIP    2
#define FM_CLASH_CANCEL  3
#define FM_CLASH_NOMEM   4 // could not ask: stops the operation
// fm_op_copy / fm_op_move: the item was skipped as a whole (counted in
// pr->skipped). Not an error: a batch goes on.
#define FM_SKIPPED 1

// Bytes moved per read/write step; carved once from FM_POOL_SCRATCH.
#define FM_OPS_BUFSIZE 4096

// Call once after fm_pool_init(). Returns 1 on success.
int fm_ops_init(void);

// Copy a file or a whole directory tree to dst (the full new path, not
// the destination directory). Protection bits, dates and comments are
// preserved (one the destination refuses is no error; refused comments
// are counted in pr->comments_lost). A name
// already taken at the destination: see pr->clash (without it, or
// without pr, FM_ERR_EXISTS rather than overwrite). A replaced file is
// written under a temporary name first and swapped in only when it is
// complete, so a failed copy leaves the old file. pr may be NULL.
int fm_op_copy(const char *src, const char *dst, struct fm_progress *pr);

// Move: rename when source and destination share a volume, otherwise copy
// then delete the source (into or out of an archive: in fm_op_flush()).
// A source whose d bit is clear is refused up
// front (FM_ERR_PROT) so nothing is copied. Clashes as for fm_op_copy;
// merging moves the drawer's entries one by one, and what was skipped
// stays at the source (so does its drawer).
int fm_op_move(const char *src, const char *dst, struct fm_progress *pr);

// Delete a file or a directory tree. Entries whose d bit is clear stop the
// operation with FM_ERR_PROT unless force is set.
int fm_op_delete(const char *path, int force, struct fm_progress *pr);

// Totals of a drawer's contents for the Properties card, walked a few
// entries per step (the card stays responsive and can stop it). Archives
// inside count as files. Goes FM_MAX_DEPTH levels below the drawer.
struct fm_tally {
	ULONG files, dirs; // everything below the drawer
	ULONG bytes;       // sum of file sizes
	ULONG disk;        // sum of sizes on disk (files and drawers)
	UBYTE partial;     // some levels/drawers could not be read
	UBYTE deep;        // FM_MAX_DEPTH levels are not enough for it
};
// Start at the drawer path: 0 or FM_ERR_*.
int fm_tally_begin(const char *path);
// Count up to a few entries into t: 1 = more to do, 0 = finished.
int fm_tally_step(struct fm_tally *t);
// Close what is still open (finished or not).
void fm_tally_end(void);

// The end of a command: after all copies, moves, deletes and renames, also
// after an error or cancel (err). An archive that was changed is completed
// here, and what was moved into or out of one is deleted from its old place.
// Returns err or what went wrong here. pr->held: since fm_ops set it, nothing
// has happened after all; pr->undone: so many moved objects are still in
// their old place as well. pr may be NULL.
int fm_op_flush(int err, struct fm_progress *pr);
// 1 if fm_op_flush() will have to change an archive, 2 if one is written anew.
// (Call it in any case: it also closes an archive that was only looked at.)
int fm_op_archives(void);
// 1 if both paths are inside the same archive.
int fm_op_same_archive(const char *a, const char *b);
// 1 if path is inside an archive.
int fm_op_in_archive(const char *path);

// Integrity test: read every file under the location path (an archive's
// contents, "X.zip/") to its end, so the provider's checks (ZIP: CRC-32
// and size of each entry) run. *files counts the files read. Returns 0,
// or the first FM_ERR_* with fm_op_failed_item() naming the entry.
int fm_op_test(const char *path, ULONG *files, struct fm_progress *pr);

// The path of the object src (called name) in the drawer dir: dir/name, or
// with a shorter name if dir's disk does not take one that long. out:
// FM_MAX_PATH bytes, may be dir. fm_op_copy and fm_op_move do the same for
// what is inside a drawer. 0 or FM_ERR_*.
int fm_op_dest(const char *src, const char *dir, const char *name, char *out,
	       struct fm_progress *pr);
// Before and after a command that copies or moves: forget those names.
void fm_op_names_reset(void);
// How many characters a name in dir may have, or FM_ERR_*.
int fm_op_name_max(const char *dir);

int fm_op_rename(const char *oldpath, const char *newpath);
int fm_op_mkdir(const char *path);

// Path of the item the last failing operation stopped at ("" if none).
const char *fm_op_failed_item(void);

// Join dir and name into out (FM_MAX_PATH bytes), adding '/' unless dir
// ends in ':' or '/'. Returns 0, FM_ERR_LONG when it is too long, or what
// is wrong with a name that was cut (FM_NAME_CUT, FM_NAME_LOST).
int fm_path_join(char *out, const char *dir, const char *name);

// 1 if two paths name the same location (AmigaDOS names ignore case).
int fm_path_same(const char *a, const char *b);

// Protection bits as the 8 KS1.3 List columns "hsparwed" (letter = set,
// '-' = clear); out needs 9 bytes.
void fm_prot_string(ULONG prot, char *out);

// Short user-facing text for an FM_ERR_* code ("in use", "disk full", ...).
const char *fm_err_text(int err);
