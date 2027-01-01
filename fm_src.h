// fm_src - reading an archive file (change deep-drawers): what fm_zip and
// fm_lha have in common.
//
// Unpacking a tree holds one listing for each level of drawers, plus the
// entry being read. All of them read the same file through one handle (there
// are FM_ADOS_MAX_FILES). Each reads through a window; there are a few, and
// whoever needs one takes it from the reader that has been still the longest
// (a listing further up: it fills one again when its turn comes).
#pragma once

#include "fm_provider.h"

#define FM_SRC_BUF 512

struct fm_src_file {
	struct fm_src_file *next;
	const struct fm_provider_ops *u; // the archive file's provider
	struct fm_file *f;
	ULONG size;
	ULONG fpos;  // position of the file
	UWORD refs;
	char arch[FM_MAX_PATH];
};

struct fm_src;
struct fm_src_win {
	struct fm_src *owner;
	ULONG used;  // when, for finding the oldest
	ULONG base;  // buf holds bytes [base, base + len)
	UWORD len;
	UBYTE buf[FM_SRC_BUF];
};

struct fm_src {
	struct fm_src_file *h;
	ULONG size;  // archive file size
	struct fm_src_win *w; // its window, if that is still its own
};

// Open the archive file arch for the provider self (which cannot hold it: no
// archives inside archives). 0 or FM_ERR_*; fm_src_close either way.
int fm_src_open(struct fm_src *s, const char *arch,
		const struct fm_provider_ops *self);
void fm_src_close(struct fm_src *s);
// The file has changed: what has been read of it does not count.
void fm_src_forget(struct fm_src *s);
// Load the window (s->w) with the bytes from off on.
int fm_src_fill(struct fm_src *s, ULONG off);
// Copy n bytes at off into dst (headers and names).
int fm_src_get(struct fm_src *s, ULONG off, UBYTE *dst, ULONG n);
// Read up to n data bytes at off; big reads bypass the window.
LONG fm_src_read(struct fm_src *s, ULONG off, UBYTE *dst, ULONG n);
