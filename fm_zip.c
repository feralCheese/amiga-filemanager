// fm_zip - ZIP archive provider (tasks 6.x). See fm_zip.h.
//
// Format notes (PKWARE APPNOTE): the End Of Central Directory record (EOCD,
// "PK\5\6", 22 bytes + comment) sits at the end of the file and points to
// the central directory: one "PK\1\2" record per entry (46 bytes + name +
// extra + comment) with sizes, DOS date/time, host system and external
// attributes. Entry data follows a "PK\3\4" local header (30 bytes + name
// + extra) at the offset the central record gives. All fields little-endian.
// ZIP64, multi-disk and encrypted archives are refused (FM_ERR_NOTSUP).
// Reading: listing, stat, open/read below; new archives and changes to
// existing ones: the "writing" section and fm_arc.
#include "support/gcc8_c_support.h"
#include "fm_str.h"
#include "fm_zip.h"
#include "fm_inflate.h"
#include "fm_crc.h"
#include "fm_deflate.h"
#include "fm_sys.h"
#include "fm_arc.h"

#include <exec/types.h>

#define ZBUF 512   // read window per open archive handle
#define ZSEEN 64   // directory names remembered per listing (dedupe)

#define SIG_EOCD    0x06054b50UL
#define SIG_CENTRAL 0x02014b50UL
#define SIG_LOCAL   0x04034b50UL

#define RWED (FM_PROT_READ | FM_PROT_WRITE | FM_PROT_EXECUTE | FM_PROT_DELETE)

// Buffered, seekable reader over the archive file, which lives in another
// provider (usually AmigaDOS).
struct zsrc {
	const struct fm_provider_ops *u;
	struct fm_file *f;
	ULONG size;  // archive file size
	ULONG base;  // buf holds bytes [base, base + len)
	ULONG fpos;  // position of the underlying file
	UWORD len;
	UBYTE buf[ZBUF];
};

// One central directory record, decoded.
struct zent {
	char  name[FM_MAX_PATH]; // full name in the archive ("a/b/c.txt")
	UWORD flags, method, time, date;
	UBYTE host;              // "version made by" high byte: 0 DOS, 1 Amiga, 3 Unix
	ULONG crc, csize, usize, ext, lho;
};

struct zdir {
	struct zsrc src;
	ULONG next;      // offset of the next central record
	UWORD left;      // central records not yet read
	UWORD plen;      // length of prefix
	UWORD nseen;
	char  prefix[FM_MAX_PATH]; // directory inside the archive, "" or "a/b/"
	ULONG seen[ZSEEN];         // hashes of directory names already listed
};

struct zfile {
	struct zsrc src;
	ULONG pos;   // next compressed byte in the archive file
	ULONG left;  // compressed bytes not yet read
	ULONG out;   // bytes delivered so far
	ULONG usize; // expected uncompressed size
	ULONG crc, want_crc;
	UBYTE inflating;
};

// Listings and entries take their memory while they are open: 1K and 0.5K
// each (change changing-archives).
static UBYTE ndirs, nfiles;
static struct zsrc stat_src;  // stat() scans with its own window
static struct zsrc osrc;      // the archive being changed, as it was
static struct zent ztmp;      // scratch record (stack is only ~4K)
static int last_err;

// One-entry cache for claims(): is this archive path a file?
static char claim_path[FM_MAX_PATH];
// The archive in the path an operation was given. One at a time: no
// operation leads to another one of this provider, but for claims().
static char arch[FM_MAX_PATH];
static int claim_ok;

static int fail(int e) {
	last_err = e;
	return e;
}

static int zip_error(void) {
	return last_err;
}

static ULONG rd16(const UBYTE *p) {
	return (ULONG)p[0] | ((ULONG)p[1] << 8);
}

static ULONG rd32(const UBYTE *p) {
	return rd16(p) | (rd16(p + 2) << 16);
}

#define lower fm_lower

// ---- paths ------------------------------------------------------------------

// Split "DF0:dir/Games.zip/a/b" at the first component ending in ".zip"
// that is followed by '/': arch = "DF0:dir/Games.zip", *rel = "a/b".
static int split(const char *path, char *arch, const char **rel) {
	int i, start = 0;

	for (i = 0; path[i] && i < FM_MAX_PATH; i++) {
		if (path[i] == ':') {
			start = i + 1;
		} else if (path[i] == '/') {
			const char *x = path + i - 4;
			if (i - start > 4 && x[0] == '.' && lower(x[1]) == 'z'
			    && lower(x[2]) == 'i' && lower(x[3]) == 'p') {
				memcpy(arch, path, (unsigned long)i);
				arch[i] = 0;
				*rel = path + i + 1;
				return 1;
			}
			start = i + 1;
		}
	}
	return 0;
}

#define same_ci fm_arc_same_ci
#define prefix_ci fm_arc_prefix_ci
#define name_hash fm_arc_hash
#define rel_len fm_arc_len
#define ws fm_arc

// ---- archive reader -------------------------------------------------------------

static int src_open(struct zsrc *s, const char *arch) {
	struct fm_entry e;
	int r;

	s->f = 0;
	s->u = fm_provider_for_path(arch);
	if (!s->u || s->u == &fm_zip_ops || !s->u->seek)
		return FM_ERR_NOTSUP; // archives inside archives: not supported
	r = s->u->stat(arch, &e);
	if (r)
		return r;
	if (e.is_dir)
		return FM_ERR_NOTSUP;
	s->f = s->u->open(arch, FM_OPEN_READ);
	if (!s->f)
		return s->u->error ? s->u->error() : FM_ERR_IO;
	s->size = e.size;
	s->base = s->fpos = 0;
	s->len = 0;
	return 0;
}

static void src_close(struct zsrc *s) {
	if (s->f)
		s->u->close(s->f);
	s->f = 0;
}

static int src_at(struct zsrc *s, ULONG off) {
	if (off != s->fpos) {
		int r = s->u->seek(s->f, off);
		if (r)
			return r;
		s->fpos = off;
	}
	return 0;
}

// Load the window with the bytes from off on.
static int src_fill(struct zsrc *s, ULONG off) {
	ULONG want;
	LONG n;
	int r;

	if (off >= s->size)
		return FM_ERR_BADARCHIVE;
	want = s->size - off;
	if (want > ZBUF)
		want = ZBUF;
	r = src_at(s, off);
	if (r)
		return r;
	n = s->u->read(s->f, s->buf, want);
	if (n <= 0)
		return n < 0 ? (int)n : FM_ERR_BADARCHIVE;
	s->fpos += (ULONG)n;
	s->base = off;
	s->len = (UWORD)n;
	return 0;
}

// Copy n bytes at off into dst (n small: headers and names).
static int src_get(struct zsrc *s, ULONG off, UBYTE *dst, ULONG n) {
	while (n) {
		ULONG k;
		if (off < s->base || off >= s->base + s->len) {
			int r = src_fill(s, off);
			if (r)
				return r;
		}
		k = s->base + s->len - off;
		if (k > n)
			k = n;
		memcpy(dst, s->buf + (off - s->base), k);
		dst += k;
		off += k;
		n -= k;
	}
	return 0;
}

// Read up to n data bytes at off; big reads bypass the window.
static LONG src_read(struct zsrc *s, ULONG off, UBYTE *dst, ULONG n) {
	ULONG k;
	LONG got;
	int r;

	if (n >= ZBUF && !(off >= s->base && off < s->base + s->len)) {
		r = src_at(s, off);
		if (r)
			return r;
		got = s->u->read(s->f, dst, n);
		if (got > 0)
			s->fpos += (ULONG)got;
		return got;
	}
	if (off < s->base || off >= s->base + s->len) {
		r = src_fill(s, off);
		if (r)
			return r;
	}
	k = s->base + s->len - off;
	if (k > n)
		k = n;
	memcpy(dst, s->buf + (off - s->base), k);
	return (LONG)k;
}

// The end of an archive, as find_eocd() found it last.
static struct {
	ULONG at, cd, cdsize;
	UWORD count, note; // entries; length of the archive's comment
} zend;

// Find the EOCD record, scanning back from the end (the comment after it
// may be up to 65535 bytes), and fill zend. If there is none, the machine may
// have stopped while entries were added: the old one is further back then.
static int find_eocd(struct zsrc *s) {
	ULONG lowest, start, end = s->size;
	UBYTE h[22];
	int r, i;

	if (s->size < 22)
		return FM_ERR_BADARCHIVE;
	lowest = s->size > 65535UL + 22 ? s->size - (65535UL + 22) : 0;
	for (;;) {
		start = end - lowest > ZBUF ? end - ZBUF : lowest;
		r = src_fill(s, start);
		if (r)
			return r;
		for (i = (int)(end - start) - 4; i >= 0; i--) {
			const UBYTE *p = s->buf + i;
			ULONG pos = start + (ULONG)i, cd, cdsize, n;
			if (p[0] != 'P' || p[1] != 'K' || p[2] != 5 || p[3] != 6
			    || pos + 22 > s->size)
				continue;
			r = src_get(s, pos, h, 22);
			if (r)
				return r;
			n = rd16(h + 10);
			cdsize = rd32(h + 12);
			cd = rd32(h + 16);
			if (pos + 22 + rd16(h + 20) <= s->size) {
				UBYTE c[4];
				if (rd16(h + 4) || rd16(h + 6))
					return FM_ERR_NOTSUP; // multi-disk
				if (n == 0xFFFF || cd == 0xFFFFFFFFUL)
					return FM_ERR_NOTSUP; // ZIP64
				if (cd > pos || cdsize > pos - cd) {
					if (!lowest || end > lowest + 65536UL)
						return FM_ERR_BADARCHIVE;
				} else if (!n || (!src_get(s, cd, c, 4)
						  && rd32(c) == SIG_CENTRAL)) {
					zend.at = pos;
					zend.cd = cd;
					zend.cdsize = cdsize;
					zend.count = (UWORD)n;
					zend.note = (UWORD)rd16(h + 20);
					return 0;
				}
			}
			r = src_fill(s, start); // not it
			if (r)
				return r;
		}
		if (start == 0)
			return FM_ERR_BADARCHIVE; // no EOCD: not a ZIP file
		if (start == lowest) {
			UBYTE c[4]; // does it begin like one?
			if (src_get(s, 0, c, 4) || rd32(c) != SIG_LOCAL)
				return FM_ERR_BADARCHIVE;
			lowest = 0;
		}
		end = start + 3; // overlap: a signature may straddle windows
	}
}

static char znote[FM_MAX_COMMENT]; // comment of the entry last read

// Decode the central record at *off and advance *off past it.
static int read_central(struct zsrc *s, ULONG *off, struct zent *z) {
	UBYTE h[46];
	ULONG nl, xl, cl, n, i, skip = 0;
	int r = src_get(s, *off, h, 46);

	if (r)
		return r;
	if (rd32(h) != SIG_CENTRAL)
		return FM_ERR_BADARCHIVE;
	z->host = h[5];
	z->flags = (UWORD)rd16(h + 8);
	z->method = (UWORD)rd16(h + 10);
	z->time = (UWORD)rd16(h + 12);
	z->date = (UWORD)rd16(h + 14);
	z->crc = rd32(h + 16);
	z->csize = rd32(h + 20);
	z->usize = rd32(h + 24);
	nl = rd16(h + 28);
	xl = rd16(h + 30);
	cl = rd16(h + 32);
	z->ext = rd32(h + 38);
	z->lho = rd32(h + 42);
	n = nl < FM_MAX_PATH - 1 ? nl : FM_MAX_PATH - 1;
	r = src_get(s, *off + 46, (UBYTE *)z->name, n);
	if (r)
		return r;
	z->name[n] = 0;
	if (nl > n)
		z->name[n - 1] = FM_NAME_CUT;
	for (i = 0; i < n; i++)
		if (z->name[i] == '\\')
			z->name[i] = '/'; // some old DOS zippers
	znote[0] = 0;
	if (cl) {
		UBYTE t[FM_MAX_COMMENT];
		n = cl < FM_MAX_COMMENT ? cl : FM_MAX_COMMENT;
		r = src_get(s, *off + 46 + nl + xl, t, n);
		if (r)
			return r;
		fm_comment_copy(znote, t, n);
		n = nl < FM_MAX_PATH - 1 ? nl : FM_MAX_PATH - 1;
	}
	while (z->name[skip] == '/')
		skip++; // absolute names: treat as relative
	for (i = 0; skip && i + skip <= n; i++)
		z->name[i] = z->name[i + skip]; // overlapping: copy forwards
	*off += 46 + nl + xl + cl;
	return 0;
}

// ---- entry conversion -------------------------------------------------------------

// Protection bits from the host system's external attributes.
static ULONG prot_of(const struct zent *z) {
	ULONG hi = z->ext >> 16, p;

	switch (z->host) {
	case 1: // Amiga (Info-ZIP): the protection word, r/w/e/d as "allowed"
		return hi & FM_PROT_ALL;
	case 3:  // Unix
	case 19: // OS X: owner permission bits of st_mode
		if (!hi)
			break;
		p = 0;
		if (hi & 0400)
			p |= FM_PROT_READ;
		if (hi & 0200)
			p |= FM_PROT_WRITE | FM_PROT_DELETE;
		if (hi & 0100)
			p |= FM_PROT_EXECUTE;
		return p;
	}
	p = RWED; // MS-DOS attributes in the low byte
	if (z->ext & 0x01)
		p &= ~(ULONG)(FM_PROT_WRITE | FM_PROT_DELETE); // read-only
	if (z->ext & 0x02)
		p |= FM_PROT_HIDDEN;
	return p;
}

static int attr_dir(const struct zent *z) {
	if (z->host == 3 || z->host == 19)
		return ((z->ext >> 16) & 0170000UL) == 0040000UL;
	return z->host == 0 && (z->ext & 0x10);
}

static void fill(struct fm_entry *e, const struct zent *z, const char *nm,
		 int nlen, int dir) {
	int i;

	memset(e, 0, sizeof(*e));
	for (i = 0; i < nlen && i < FM_MAX_NAME - 1; i++)
		e->name[i] = (UBYTE)nm[i];
	if (i < nlen)
		e->name[i - 1] = FM_NAME_CUT;
	e->is_dir = (UBYTE)dir;
	e->type = dir ? FM_TYPE_DIR : FM_TYPE_FILE;
	e->size = dir ? 0 : z->usize;
	e->disk_size = dir ? 0 : z->csize; // packed size inside the archive
	e->prot = prot_of(z);
	if (z->date) { // DOS date/time: years since 1980, 2-second steps
		e->year = (UWORD)(1980 + (z->date >> 9));
		e->month = (UBYTE)((z->date >> 5) & 15);
		e->day = (UBYTE)(z->date & 31);
		e->hour = (UBYTE)(z->time >> 11);
		e->minute = (UBYTE)((z->time >> 5) & 63);
		e->second = (UBYTE)((z->time & 31) << 1);
		if (e->second > 59)
			e->second = 59;
	}
}

// Scan the whole central directory of s for rel ("a/b" or "a/b/").
// Returns 1 = file (z filled), 2 = directory, 0 = not there, <0 = error.
// Of names that differ only in case, the one spelled like rel is taken.
static int find_entry(struct zsrc *s, const char *rel, struct zent *z) {
	ULONG off, here, other = FM_ARC_NONE;
	UWORD left;
	int rlen = rel_len(rel), r, i;

	r = find_eocd(s);
	if (r)
		return r;
	off = zend.cd;
	for (left = zend.count; left; left--) {
		here = off;
		r = read_central(s, &off, z);
		if (r)
			return r;
		if (!prefix_ci(z->name, rel, rlen))
			continue;
		if (z->name[rlen] == '/') {
			if (z->name[rlen + 1])
				znote[0] = 0; // (a/b/c's)
			return 2; // explicit "a/b/" or implied by "a/b/c"
		}
		if (z->name[rlen])
			continue;
		if (attr_dir(z))
			return 2;
		for (i = 0; i < rlen && z->name[i] == rel[i]; i++)
			;
		if (i == rlen)
			return 1;
		if (other == FM_ARC_NONE)
			other = here;
	}
	if (other == FM_ARC_NONE)
		return 0;
	r = read_central(s, &other, z);
	return r ? r : 1;
}

// ---- writing ----------------------------------------------------------------------
//
// See fm_arc for how an archive is made and changed. Each new entry is
// written as a local header with placeholder sizes, then its data (deflated,
// or nothing for a directory); close() patches the header. Protection bits
// travel in a private local extra field ("FM", the Amiga protection word,
// positive logic) so set_prot() after the copy can change them; the entry's
// comment, if it has one, follows them there until the central directory,
// where it belongs, is written. That is done at the end: first the records
// of old entries, as they were, then one for each new entry (host Amiga,
// protection in the high word of the external attributes - Info-ZIP's
// convention, read back by prot_of()), and the EOCD.
//
// New entries of an existing archive go behind its end. The old directory
// stays in the file, unused.

#define EXTRA_FM 0x4D46   // "FM" little-endian
#define LOCAL_EXTRA 8     // ID, size, protection [, comment]
#define EXTRA_UNAME 0x7075 // the name again in Unicode (Info-ZIP)

static UBYTE whdr[46 + FM_MAX_PATH + LOCAL_EXTRA + FM_MAX_COMMENT]; // header scratch
static char next_note[FM_MAX_COMMENT]; // see zip_next_comment()
static ULONG old_at, old_cd, old_cdsize; // the old archive's end (see zend)
static UWORD old_note;

static void wr16(UBYTE *p, ULONG v) {
	p[0] = (UBYTE)v;
	p[1] = (UBYTE)(v >> 8);
}

static void wr32(UBYTE *p, ULONG v) {
	wr16(p, v);
	wr16(p + 2, v >> 16);
}

// Read the local header at off of the file being written into *z (host
// Amiga, protection from our extra field).
static int ws_entry(ULONG off, struct zent *z) {
	ULONG nl, xl, n;
	int r = fm_arc_get(off, whdr, 30);

	if (r)
		return r;
	if (rd32(whdr) != SIG_LOCAL)
		return FM_ERR_BADARCHIVE;
	z->method = (UWORD)rd16(whdr + 8);
	z->time = (UWORD)rd16(whdr + 10);
	z->date = (UWORD)rd16(whdr + 12);
	z->crc = rd32(whdr + 14);
	z->csize = rd32(whdr + 18);
	z->usize = rd32(whdr + 22);
	nl = rd16(whdr + 26);
	xl = rd16(whdr + 28);
	z->flags = 0;
	z->lho = off;
	z->host = 1;
	z->ext = (ULONG)RWED << 16;
	n = nl < FM_MAX_PATH - 1 ? nl : FM_MAX_PATH - 1;
	r = fm_arc_get(off + 30, (UBYTE *)z->name, n);
	if (r)
		return r;
	z->name[n] = 0;
	znote[0] = 0;
	if (xl >= LOCAL_EXTRA) {
		r = fm_arc_get(off + 30 + nl, whdr, LOCAL_EXTRA);
		if (r)
			return r;
		if (rd16(whdr) == EXTRA_FM) {
			ULONG cl = rd16(whdr + 2) - 4;
			z->ext = rd32(whdr + 4) << 16;
			if (cl && cl < FM_MAX_COMMENT) {
				r = fm_arc_get(off + 30 + nl + LOCAL_EXTRA,
					       (UBYTE *)znote, cl);
				if (r)
					return r;
				znote[cl] = 0;
			}
		}
	}
	return 0;
}

// Write a local header for name (nlen bytes) at off, with the announced
// comment, which is used up. Returns the header's length or FM_ERR_*.
static LONG ws_local(ULONG off, const char *name, int nlen, UWORD method,
		     ULONG prot) {
	ULONG cl = strlen(next_note), len = 30 + (ULONG)nlen + LOCAL_EXTRA + cl;
	int r;
	memset(whdr, 0, 30);
	wr32(whdr, SIG_LOCAL);
	wr16(whdr + 4, 20);     // version needed: deflate
	wr16(whdr + 8, method);
	wr32(whdr + 10, ws.dostime);
	wr16(whdr + 26, (ULONG)nlen);
	wr16(whdr + 28, LOCAL_EXTRA + cl);
	memcpy(whdr + 30, name, (unsigned long)nlen);
	wr16(whdr + 30 + nlen, EXTRA_FM);
	wr16(whdr + 32 + nlen, 4 + cl);
	wr32(whdr + 34 + nlen, prot & FM_PROT_ALL);
	memcpy(whdr + 38 + nlen, next_note, cl);
	next_note[0] = 0;
	r = fm_arc_put(off, whdr, len);
	return r ? r : (LONG)len;
}

// Name in the archive: rel without trailing '/', plus '/' for a directory.
static int ws_name(const char *rel, int dir, char *out) {
	int n = rel_len(rel);
	if (n == 0 || n + dir >= FM_MAX_PATH)
		return FM_ERR_LONG;
	memcpy(out, rel, (unsigned long)n);
	if (dir)
		out[n++] = '/';
	out[n] = 0;
	return n;
}

// ---- what fm_arc asks for

static int arc_scan(void) {
	ULONG off, here;
	UWORD left;
	int r = src_open(&osrc, ws.arch);

	if (!r)
		r = find_eocd(&osrc);
	if (r)
		return r;
	off = old_cd = zend.cd;
	old_cdsize = zend.cdsize;
	old_at = zend.at;
	old_note = zend.note;
	for (left = zend.count; !r && left; left--) {
		here = off;
		r = read_central(&osrc, &off, &ztmp);
		if (!r && (ztmp.lho >= old_cd || ztmp.csize > old_cd - ztmp.lho))
			r = FM_ERR_BADARCHIVE;
		if (!r)
			r = fm_arc_add(ztmp.name, here, 0);
	}
	return r ? r : off - old_cd > old_cdsize ? FM_ERR_BADARCHIVE : 0;
}

static void arc_unscan(void) {
	src_close(&osrc);
}

static int arc_info(const struct fm_arc_rec *rec, struct fm_arc_info *i) {
	ULONG off = rec->at;
	int n, r = rec->flags & FM_ARC_NEW ? ws_entry(off, &ztmp)
					   : read_central(&osrc, &off, &ztmp);
	if (r)
		return r;
	n = (int)strlen(ztmp.name);
	i->dir = (n && ztmp.name[n - 1] == '/') || attr_dir(&ztmp);
	n = rel_len(ztmp.name);
	memcpy(i->name, ztmp.name, (unsigned long)n);
	i->name[n] = 0;
	i->prot = prot_of(&ztmp);
	i->csize = ztmp.csize;
	return 0;
}

static LONG arc_oread(ULONG off, UBYTE *buf, ULONG n) {
	return src_read(&osrc, off, buf, n);
}

// The old directory and end once more behind the old end: valid as they are,
// until new entries are written over them. And then there is room for a
// directory, even if the disk gets full.
static int arc_extend(void) {
	ULONG from = ws.old_size, n = old_at + 22 + old_note - old_cd;
	int r = fm_arc_room(ws.u, ws.arch, n);

	if (r)
		return FM_ERR_FULL;
	ws.added = from;
	ws.pos = from;
	r = fm_arc_copy(old_cd, n);
	n = 22 + old_note;
	if (r && ws.high - from >= n) { // full after all: what was written
		ws.pos = ws.high - n;   // ends with the old end at least
		fm_arc_copy(old_at, n);
	}
	ws.pos = from;
	return r;
}

static int arc_mkdir(const char *rel) {
	static char name[FM_MAX_PATH];
	int n = ws_name(rel, 1, name), r;
	LONG hlen = n < 0 ? n : ws_local(ws.pos, name, n, 0, RWED);

	if (hlen < 0)
		return (int)hlen;
	r = fm_arc_add(rel, ws.pos, FM_ARC_NEW);
	if (r)
		return r;
	ws.last = ws.pos;
	ws.pos += (ULONG)hlen;
	return 0;
}

// The new name of an old entry in ztmp.name, or 0 if it keeps the old one.
static int new_name(void) {
	int n = (int)strlen(ztmp.name), dir = n && ztmp.name[n - 1] == '/', r;

	if (!ws.rens)
		return 0;
	if (dir)
		ztmp.name[n - 1] = 0;
	r = fm_arc_newname(ztmp.name);
	n = (int)strlen(ztmp.name);
	if (dir) {
		if (n >= FM_MAX_PATH - 1)
			return FM_ERR_LONG;
		ztmp.name[n++] = '/';
		ztmp.name[n] = 0;
	}
	return r;
}

// Does s look like UTF-8? A renamed entry that is marked as UTF-8 keeps the
// mark only then.
static int utf8(const char *t) {
	const UBYTE *s = (const UBYTE *)t;
	while (*s) {
		int more = *s < 0x80 ? 0 : (*s & 0xE0) == 0xC0 ? 1
			   : (*s & 0xF0) == 0xE0 ? 2 : (*s & 0xF8) == 0xF0 ? 3 : 9;
		if (more == 9)
			return 0;
		for (s++; more; more--, s++)
			if ((*s & 0xC0) != 0x80)
				return 0;
	}
	return 1;
}

// Emit the header at off of the old archive (hl bytes, then nl of name, xl
// of extra fields and cl of comment) with the name in ztmp.name, which is
// another one, and without the field that repeats the old one.
static int emit_renamed(ULONG off, ULONG hl, ULONG nl, ULONG xl, ULONG cl) {
	ULONG x = off + hl + nl, end = x + xl, keep = 0, k;
	int n = (int)strlen(ztmp.name), r = 0, pass;
	UBYTE b[64], *h = hl == 30 ? whdr + 6 : whdr + 8;

	if (!utf8(ztmp.name))
		wr16(h, rd16(h) & ~0x0800UL); // general flags
	wr16(h + 20, (ULONG)n);
	for (pass = 0; pass < 2 && !r; pass++) { // count, then write
		if (pass) {
			wr16(h + 22, keep);
			r = fm_arc_emit(whdr, hl);
			if (!r)
				r = fm_arc_emit((UBYTE *)ztmp.name, (ULONG)n);
		}
		for (x = off + hl + nl; !r && x + 4 <= end;) {
			ULONG l;
			r = src_get(&osrc, x, b, 4);
			l = 4 + rd16(b + 2);
			if (r || l > end - x)
				break; // the rest makes no sense: left out
			if (rd16(b) != EXTRA_UNAME) {
				keep += pass ? 0 : l;
				for (k = 0; pass && !r && k < l;) {
					ULONG m = l - k < 64 ? l - k : 64;
					r = src_get(&osrc, x + k, b, m);
					if (!r)
						r = fm_arc_emit(b, m);
					k += m;
				}
			}
			x += l;
		}
	}
	for (k = 0; !r && k < cl;) {
		ULONG m = cl - k < 64 ? cl - k : 64;
		r = src_get(&osrc, end + k, b, m);
		if (!r)
			r = fm_arc_emit(b, m);
		k += m;
	}
	return r;
}

#define EACH_OLD(b, i, k) \
	for (b = ws.first, i = 0; (k = fm_arc_each(&b, &i)) != 0;) \
		if (!(k->flags & (FM_ARC_NEW | FM_ARC_SUB)))

// Copy the entries that stay (rewrite). From here on the index is not needed
// for names: hash becomes where the entry was, and then where it is, parent
// its packed size.
static int keep_entries(void) {
	struct fm_arc_blk *b, *b2;
	struct fm_arc_rec *k, *q;
	ULONG from = 0, to = 0, off; // the run
	UWORD i, i2;
	int r = 0;

	EACH_OLD(b, i, k) { // the directory in one go
		off = k->at;
		r = read_central(&osrc, &off, &ztmp);
		if (r)
			return r;
		k->hash = ztmp.lho;
		k->parent = ztmp.csize;
		k->flags &= (UWORD)~(FM_ARC_MOVED | FM_ARC_TAG);
		if (k->flags & FM_ARC_GONE)
			continue;
		if (ztmp.flags & 8)
			k->flags |= FM_ARC_TAG; // sizes follow the data
		r = new_name();
		if (r < 0)
			return r;
		if (r)
			k->flags |= FM_ARC_MOVED;
	}
	EACH_OLD(b, i, k) {
		ULONG lho = k->hash, next = old_cd, len, nl, xl;
		UBYTE h[30];
		if (k->flags & FM_ARC_GONE)
			continue;
		// What follows it in the file tells its length, mostly.
		for (b2 = b, i2 = i; (q = fm_arc_each(&b2, &i2)) != 0;)
			if (!(q->flags & (FM_ARC_NEW | FM_ARC_SUB))) {
				next = q->hash;
				break;
			}
		len = 30 + k->parent;
		if ((k->flags & FM_ARC_MOVED) || next < lho + len
		    || next > lho + len + 600) {
			r = src_get(&osrc, lho, h, 30);
			if (!r && rd32(h) != SIG_LOCAL)
				r = FM_ERR_BADARCHIVE;
			if (r)
				return r;
			nl = rd16(h + 26);
			xl = rd16(h + 28);
			len += nl + xl;
			if (k->flags & FM_ARC_TAG) { // CRC and sizes, maybe
				UBYTE d[4];          // with a signature
				r = src_get(&osrc, lho + len, d, 4);
				if (r)
					return r;
				len += rd32(d) == 0x08074b50UL ? 16 : 12;
			}
			if (len > old_cd - lho)
				return FM_ERR_BADARCHIVE;
			next = lho + len;
			if (k->flags & FM_ARC_MOVED) {
				r = fm_arc_copy(from, to - from);
				k->hash = ws.pos;
				off = k->at;
				if (!r)
					r = read_central(&osrc, &off, &ztmp);
				if (!r && new_name() < 0)
					r = FM_ERR_LONG;
				memcpy(whdr, h, 30);
				if (!r)
					r = emit_renamed(lho, 30, nl, xl, 0);
				if (!r)
					r = fm_arc_emit(0, 0);
				if (r)
					return r;
				from = lho + 30 + nl + xl;
				to = next;
				continue;
			}
		}
		if (lho != to) {
			r = fm_arc_copy(from, to - from);
			if (r)
				return r;
			from = lho;
		}
		k->hash = ws.pos + (lho - from);
		to = next;
	}
	return fm_arc_copy(from, to - from);
}

// The size of the new entries' directory records.
static int new_records(ULONG *size) {
	struct fm_arc_blk *b = ws.first;
	struct fm_arc_rec *k;
	UWORD i = 0;
	int r = 0;

	*size = 0;
	while (!r && (k = fm_arc_each(&b, &i)) != 0)
		if ((k->flags & (FM_ARC_NEW | FM_ARC_SUB | FM_ARC_GONE))
		    == FM_ARC_NEW) {
			r = ws_entry(k->at, &ztmp);
			*size += 46 + strlen(ztmp.name) + strlen(znote);
		}
	return r;
}

// Write the central directory and the EOCD at pos.
static int directory(void) {
	struct fm_arc_blk *b;
	struct fm_arc_rec *k;
	ULONG start = ws.pos, count = ws.nnew, nl, xl, cl;
	UWORD i;
	int r = 0;

	if (ws.mode == FM_ARC_APPEND) {
		count += ws.nold;
		r = fm_arc_copy(old_cd, old_cdsize);
	} else if (ws.mode == FM_ARC_REWRITE) {
		EACH_OLD(b, i, k) {
			if (k->flags & FM_ARC_GONE)
				continue;
			count++;
			r = src_get(&osrc, k->at, whdr, 46);
			if (r)
				return r;
			nl = rd16(whdr + 28);
			xl = rd16(whdr + 30);
			cl = rd16(whdr + 32);
			wr32(whdr + 42, k->hash);
			if (k->flags & FM_ARC_MOVED) {
				ULONG off = k->at;
				r = read_central(&osrc, &off, &ztmp);
				if (!r && new_name() < 0)
					r = FM_ERR_LONG;
				if (!r)
					r = emit_renamed(k->at, 46, nl, xl, cl);
			} else {
				ULONG at = k->at + 46, left = nl + xl + cl;
				r = fm_arc_emit(whdr, 46);
				while (!r && left) {
					ULONG n = left < sizeof(whdr) ? left
							: sizeof(whdr);
					r = src_get(&osrc, at, whdr, n);
					if (!r)
						r = fm_arc_emit(whdr, n);
					at += n;
					left -= n;
				}
			}
			if (r)
				return r;
		}
	}
	for (b = ws.first, i = 0; !r && (k = fm_arc_each(&b, &i)) != 0;) {
		ULONG ext;
		if ((k->flags & (FM_ARC_NEW | FM_ARC_SUB | FM_ARC_GONE))
		    != FM_ARC_NEW)
			continue;
		r = ws_entry(k->at, &ztmp);
		if (r)
			break;
		nl = strlen(ztmp.name);
		cl = strlen(znote);
		ext = ztmp.ext;
		if (nl && ztmp.name[nl - 1] == '/')
			ext |= 0x10; // MS-DOS directory bit, for other tools
		memset(whdr, 0, 46);
		wr32(whdr, SIG_CENTRAL);
		whdr[4] = 20;           // made by: spec 2.0 ...
		whdr[5] = 1;            // ... on an Amiga
		wr16(whdr + 6, 20);
		wr16(whdr + 10, ztmp.method);
		wr16(whdr + 12, ztmp.time);
		wr16(whdr + 14, ztmp.date);
		wr32(whdr + 16, ztmp.crc);
		wr32(whdr + 20, ztmp.csize);
		wr32(whdr + 24, ztmp.usize);
		wr16(whdr + 28, nl);
		wr16(whdr + 32, cl);    // comment
		wr32(whdr + 38, ext);
		wr32(whdr + 42, k->at);
		memcpy(whdr + 46, ztmp.name, nl);
		memcpy(whdr + 46 + nl, znote, cl);
		r = fm_arc_emit(whdr, 46 + nl + cl);
	}
	if (r)
		return r;
	cl = ws.mode == FM_ARC_CREATE ? 0 : old_note;
	memset(whdr, 0, 22);
	wr32(whdr, SIG_EOCD);
	wr16(whdr + 8, count);
	wr16(whdr + 10, count);
	wr32(whdr + 12, ws.pos + ws.buffed - start);
	wr32(whdr + 16, start);
	wr16(whdr + 20, cl);
	r = fm_arc_emit(whdr, 22);
	if (!r)
		r = fm_arc_emit(0, 0);
	return r || !cl ? r : fm_arc_copy(old_at + 22, cl);
}

static int arc_finish(void) {
	int r = ws.mode == FM_ARC_REWRITE ? keep_entries() : 0, first = 0;

	if (ws.mode == FM_ARC_KEEP)
		return 0;
	while (!r) {
		ULONG at = ws.pos, n;
		ws.buffed = 0;
		if (ws.high > at) {
			// An entry that was cut off left bytes behind, or it is
			// the room taken in arc_extend(); KS1.3 cannot shorten
			// a file. So the end goes to the end of all that.
			r = new_records(&n);
			if (r)
				break;
			n += 22;
			if (ws.mode == FM_ARC_APPEND)
				n += old_cdsize + old_note;
			if (ws.high - at > n && ws.mode != FM_ARC_REWRITE)
				ws.pos = ws.high - n;
		}
		r = directory();
		if (!r && ws.mode == FM_ARC_REWRITE && ws.high > ws.pos)
			r = FM_ERR_IO; // an entry that was cut off is longer
			               // than all of it: other programs would
			               // not find the end. The old one stays
		if (!r || !ws.nnew || ws.mode == FM_ARC_REWRITE)
			break;
		if (!first)
			first = r;
		ws.pos = at;
		fm_arc_cut(); // no room: try without the last one
		r = 0;
	}
	return r ? r : first; // (first: something is missing)
}

static int arc_check(const char *path, ULONG count) {
	ULONG off;
	int r = src_open(&osrc, path);

	if (!r)
		r = find_eocd(&osrc);
	if (!r && zend.count != count)
		r = FM_ERR_BADARCHIVE;
	for (off = zend.cd; !r && count; count--) {
		r = read_central(&osrc, &off, &ztmp);
		if (!r && ztmp.lho + 30 + ztmp.csize > zend.cd)
			r = FM_ERR_BADARCHIVE;
	}
	src_close(&osrc);
	return r;
}

static int arc_pack(void) {
	return fm_deflate_init() ? 0 : FM_ERR_NOMEM;
}

static const struct fm_arc_fmt arc_fmt = {
	.split = split,
	.ops = &fm_zip_ops,
	.scan = arc_scan,
	.unscan = arc_unscan,
	.info = arc_info,
	.oread = arc_oread,
	.extend = arc_extend,
	.mkdir = arc_mkdir,
	.finish = arc_finish,
	.check = arc_check,
	.pack = arc_pack,
	.unpack = fm_deflate_release,
};

// ---- an entry

// Compressed bytes from fm_deflate go straight after the local header.
static LONG ws_out(void *ctx, const UBYTE *buf, ULONG n) {
	int r;
	(void)ctx;
	r = fm_arc_put(ws.data + ws.csize, buf, n);
	if (r)
		return r;
	ws.csize += n;
	return (LONG)n;
}

static struct fm_file *ws_open(const char *arch, const char *rel, int replace) {
	static char name[FM_MAX_PATH];
	LONG hlen = 0;
	int n = 0, r = fm_arc_begin(&arc_fmt, arch);

	if (!r && ws.writing)
		r = FM_ERR_INUSE; // one entry at a time
	if (!r && ws.nold + ws.nnew >= 65534)
		r = FM_ERR_NOTSUP; // more needs ZIP64
	if (!r) {
		int there = fm_arc_find(rel, 0, 0);
		if (there < 0)
			r = there;
		else if (there && (!replace || there == 2 || fm_arc_added(rel)))
			r = FM_ERR_EXISTS;
		else if (there)
			r = fm_arc_rewrite();
		else
			replace = 0;
	}
	if (!r) {
		n = ws_name(rel, 0, name);
		r = n < 0 ? n : 0;
	}
	if (!r)
		r = fm_arc_pack();
	if (!r)
		r = fm_arc_out();
	if (!r)
		r = fm_deflate_begin(ws_out, 0);
	if (!r) {
		hlen = ws_local(ws.pos, name, n, 8, RWED);
		if (hlen < 0) {
			r = (int)hlen;
			fm_deflate_abort();
		}
	}
	next_note[0] = 0;
	if (r) {
		fail(r);
		return 0;
	}
	ws.cur = ws.pos;
	ws.data = ws.pos + (ULONG)hlen;
	ws.crc = ws.usize = ws.csize = 0;
	ws.failed = 0;
	ws.replace = (UBYTE)replace;
	ws.writing = 1;
	return (struct fm_file *)&ws;
}

static LONG ws_write(const void *buf, ULONG len) {
	int r;
	if (!ws.writing)
		return fail(FM_ERR_IO);
	if (ws.failed)
		return fail(ws.failed);
	ws.crc = fm_crc32(ws.crc, (const UBYTE *)buf, len);
	ws.usize += len;
	r = fm_deflate_write((const UBYTE *)buf, len);
	if (r) {
		ws.failed = r;
		return fail(r);
	}
	return (LONG)len;
}

static int ws_close(void) {
	UBYTE b[12];
	int r;

	if (!ws.writing)
		return 0;
	ws.writing = 0;
	if (ws.failed) {
		fm_deflate_abort();
		r = ws.failed;
	} else {
		r = fm_deflate_end();
	}
	if (!r) {
		wr32(b, ws.crc);
		wr32(b + 4, ws.csize);
		wr32(b + 8, ws.usize);
		r = fm_arc_put(ws.cur + 14, b, 12);
	}
	if (!r)
		r = ws_entry(ws.cur, &ztmp);
	if (!r)
		r = fm_arc_add(ztmp.name, ws.cur, FM_ARC_NEW);
	if (r) // drop the entry: the next one overwrites it
		return fail(r);
	ws.pos = ws.data + ws.csize;
	ws.last = ws.cur;
	if (ws.replace && (r = fm_arc_replaced()) != 0)
		return fail(r);
	return 0;
}

// ---- provider operations --------------------------------------------------------

static int zip_claims(const char *path) {
	static char arch[FM_MAX_PATH];
	const char *rel;
	const struct fm_provider_ops *u;
	struct fm_entry e;
	int ok, r;

	if (!split(path, arch, &rel))
		return 0;
	// The archive being written: its file is open for writing, so its
	// own provider calls it "in use" - but it is ours until flush().
	if (fm_arc_active(&arc_fmt, arch))
		return 10;
	if (claim_path[0] && same_ci(claim_path, arch))
		return claim_ok ? 10 : 0;
	// "X.zip/..." is ours if X.zip is a file (a drawer named like an
	// archive stays a drawer) or does not exist yet (writing into it
	// creates the archive). Only answers about existing things are cached.
	u = fm_provider_for_path(arch);
	if (!u || u == &fm_zip_ops)
		return 0;
	r = u->stat(arch, &e);
	if (r == FM_ERR_NOTFOUND)
		return 10;
	if (r)
		return 0;
	ok = !e.is_dir;
	memcpy(claim_path, arch, FM_MAX_PATH);
	claim_ok = ok;
	return ok ? 10 : 0;
}

static struct fm_file *zip_opendir(const char *path) {
	const char *rel;
	struct zdir *d;
	int r, n;

	if (!split(path, arch, &rel)) {
		fail(FM_ERR_NOTFOUND);
		return 0;
	}
	if (fm_arc_writing(&arc_fmt, arch)) {
		fail(FM_ERR_INUSE); // listable after flush()
		return 0;
	}
	d = ndirs < FM_ZIP_MAX_DIRS ? fm_mem_alloc(sizeof(*d)) : 0;
	if (!d) {
		fail(FM_ERR_NOMEM);
		return 0;
	}
	r = src_open(&d->src, arch);
	if (!r)
		r = find_eocd(&d->src);
	d->next = zend.cd;
	d->left = zend.count;
	if (r) {
		src_close(&d->src);
		fm_mem_free(d, sizeof(*d));
		fail(r);
		return 0;
	}
	for (n = 0; rel[n] && n < FM_MAX_PATH - 2; n++)
		d->prefix[n] = rel[n];
	if (n > 0 && d->prefix[n - 1] != '/')
		d->prefix[n++] = '/';
	d->prefix[n] = 0;
	d->plen = (UWORD)n;
	d->nseen = 0;
	ndirs++;
	return (struct fm_file *)d;
}

static LONG zip_readdir(struct fm_file *f, struct fm_entry *e) {
	struct zdir *d = (struct zdir *)f;
	struct zent *z = &ztmp;

	while (d->left) {
		const char *rest, *slash;
		int r, nlen, dir, i;
		ULONG h;

		d->left--;
		r = read_central(&d->src, &d->next, z);
		if (r)
			return fail(r);
		if (!prefix_ci(z->name, d->prefix, d->plen))
			continue;
		rest = z->name + d->plen;
		if (!*rest)
			continue; // the directory's own record
		for (slash = rest; *slash && *slash != '/'; slash++)
			;
		nlen = (int)(slash - rest);
		dir = *slash == '/' || attr_dir(z);
		if (nlen == 0)
			continue;
		if (dir) {
			// "a/" and "a/x", "a/y" all name directory a: list it once.
			h = name_hash(rest, nlen);
			for (i = 0; i < d->nseen; i++)
				if (d->seen[i] == h)
					break;
			if (i < d->nseen)
				continue;
			if (d->nseen < ZSEEN)
				d->seen[d->nseen++] = h;
		}
		fill(e, z, rest, nlen, dir);
		return 1;
	}
	return 0;
}

static int zip_closedir(struct fm_file *f) {
	struct zdir *d = (struct zdir *)f;
	src_close(&d->src);
	fm_mem_free(d, sizeof(*d));
	ndirs--;
	return 0;
}

static int zip_stat(const char *path, struct fm_entry *e) {
	const char *rel, *nm;
	int r, n;

	if (!split(path, arch, &rel))
		return fail(FM_ERR_NOTFOUND);
	if (!*rel) { // the archive root: a directory named like the file
		struct zent none;
		memset(&none, 0, sizeof(none));
		for (nm = arch + strlen(arch); nm > arch && nm[-1] != '/'
		     && nm[-1] != ':'; nm--)
			;
		fill(e, &none, nm, (int)strlen(nm), 1);
		e->prot = RWED;
		return 0;
	}
	if (fm_arc_look(&arc_fmt, arch)) {
		struct fm_arc_rec *rec;
		r = fm_arc_find(rel, &rec, 0); // (leaves the entry in ztmp)
		if (r > 0 && (rec->flags & FM_ARC_SUB))
			znote[0] = 0;
	} else {
		r = src_open(&stat_src, arch);
		if (!r)
			r = find_entry(&stat_src, rel, &ztmp);
		src_close(&stat_src);
	}
	if (r < 0)
		return fail(r);
	if (r == 0)
		return fail(FM_ERR_NOTFOUND);
	n = (int)strlen(rel);
	while (n > 0 && rel[n - 1] == '/')
		n--;
	for (nm = rel + n; nm > rel && nm[-1] != '/'; nm--)
		;
	fill(e, &ztmp, nm, (int)(rel + n - nm), r == 2);
	fm_comment_remember(path, znote);
	return 0;
}

static LONG zip_inflate_in(void *ctx, UBYTE *buf, ULONG max);

static struct fm_file *zip_open(const char *path, ULONG mode) {
	const char *rel;
	struct zfile *zf;
	struct zent *z = &ztmp;
	UBYTE h[30];
	int r;

	if (!split(path, arch, &rel) || !*rel) {
		fail(FM_ERR_NOTSUP);
		return 0;
	}
	if (mode != FM_OPEN_READ)
		return ws_open(arch, rel, mode == FM_OPEN_REPLACE);
	if (fm_arc_writing(&arc_fmt, arch)) {
		fail(FM_ERR_INUSE);
		return 0;
	}
	zf = nfiles < FM_ZIP_MAX_FILES ? fm_mem_alloc(sizeof(*zf)) : 0;
	if (!zf) {
		fail(FM_ERR_NOMEM);
		return 0;
	}
	r = src_open(&zf->src, arch);
	if (!r) {
		struct fm_arc_rec *rec;
		if (!fm_arc_look(&arc_fmt, arch))
			r = find_entry(&zf->src, rel, z);
		else { // (leaves the entry in *z)
			r = fm_arc_find(rel, &rec, 0);
			if (r > 0 && (rec->flags & FM_ARC_NEW))
				r = FM_ERR_INUSE; // written by this command
		}
		if (r == 0)
			r = FM_ERR_NOTFOUND;
		else if (r == 2)
			r = FM_ERR_NOTSUP; // a directory
		else if (r == 1)
			r = (z->flags & 1) ? FM_ERR_NOTSUP // encrypted
			    : (z->method != 0 && z->method != 8) ? FM_ERR_NOTSUP
			    : (z->method == 0 && z->csize != z->usize)
				? FM_ERR_BADARCHIVE
			    : 0;
	}
	if (!r)
		r = src_get(&zf->src, z->lho, h, 30);
	if (!r && rd32(h) != SIG_LOCAL)
		r = FM_ERR_BADARCHIVE;
	if (!r) {
		zf->pos = z->lho + 30 + rd16(h + 26) + rd16(h + 28);
		zf->left = z->csize;
		zf->out = 0;
		zf->usize = z->usize;
		zf->crc = 0;
		zf->want_crc = z->crc;
		zf->inflating = z->method == 8;
		if (zf->pos > zf->src.size || zf->left > zf->src.size - zf->pos)
			r = FM_ERR_BADARCHIVE;
	}
	if (!r && zf->inflating)
		r = fm_inflate_begin(zip_inflate_in, zf); // one stream at a time
	if (r) {
		src_close(&zf->src);
		fm_mem_free(zf, sizeof(*zf));
		fail(r);
		return 0;
	}
	nfiles++;
	return (struct fm_file *)zf;
}

// Compressed bytes for the inflater, up to the entry's compressed size.
static LONG zip_inflate_in(void *ctx, UBYTE *buf, ULONG max) {
	struct zfile *zf = (struct zfile *)ctx;
	LONG got;

	if (!zf->left)
		return 0;
	if (max > zf->left)
		max = zf->left;
	got = src_read(&zf->src, zf->pos, buf, max);
	if (got == 0)
		return FM_ERR_BADARCHIVE; // archive shorter than it says
	if (got > 0) {
		zf->pos += (ULONG)got;
		zf->left -= (ULONG)got;
	}
	return got;
}

static LONG zip_read(struct fm_file *f, void *buf, ULONG len) {
	struct zfile *zf = (struct zfile *)f;
	LONG got;

	if (f == (struct fm_file *)&ws)
		return fail(FM_ERR_IO); // write handle

	if (zf->inflating) {
		got = fm_inflate_read((UBYTE *)buf, len);
	} else if (!zf->left) {
		got = 0;
	} else {
		if (len > zf->left)
			len = zf->left;
		got = src_read(&zf->src, zf->pos, (UBYTE *)buf, len);
		if (got == 0)
			got = FM_ERR_BADARCHIVE; // archive shorter than it says
		if (got > 0) {
			zf->pos += (ULONG)got;
			zf->left -= (ULONG)got;
		}
	}
	if (got < 0)
		return fail((int)got);
	zf->out += (ULONG)got;
	if (zf->out > zf->usize)
		return fail(FM_ERR_BADARCHIVE); // more data than recorded
	if (got == 0) {
		// End of the entry: it must be complete and intact, or the
		// copy fails and fm_ops removes the partial file.
		if (zf->out != zf->usize || zf->crc != zf->want_crc)
			return fail(FM_ERR_BADARCHIVE);
		return 0;
	}
	zf->crc = fm_crc32(zf->crc, (const UBYTE *)buf, (ULONG)got);
	return got;
}

static int zip_close(struct fm_file *f) {
	struct zfile *zf = (struct zfile *)f;
	if (f == (struct fm_file *)&ws)
		return ws_close();
	if (zf->inflating)
		fm_inflate_end();
	zf->inflating = 0;
	src_close(&zf->src);
	fm_mem_free(zf, sizeof(*zf));
	nfiles--;
	return 0;
}

static LONG zip_write(struct fm_file *f, const void *buf, ULONG len) {
	if (f != (struct fm_file *)&ws)
		return fail(FM_ERR_NOTSUP);
	return ws_write(buf, len);
}

static int zip_unlink(const char *path, int force) {
	(void)force;
	return fail(fm_arc_at(&arc_fmt, path, FM_ARC_DEL));
}

static int zip_unlink_tree(const char *path, int force) {
	return fail(fm_arc_at(&arc_fmt, path, force ? FM_ARC_FORCE : FM_ARC_TREE));
}

static int zip_added(const char *path) {
	return fm_arc_at(&arc_fmt, path, FM_ARC_ASK_ADDED) > 0;
}

static int zip_rename(const char *oldpath, const char *newpath) {
	return fail(fm_arc_move(&arc_fmt, oldpath, newpath));
}

static int zip_can_change(const char *path, ULONG bytes) {
	return fail(fm_arc_can_change(&arc_fmt, path, bytes));
}

static int make_dir(const char *path) {
	static char name[FM_MAX_PATH];
	const char *rel;
	LONG hlen;
	int n, r = fm_arc_session(&arc_fmt, path, &rel);

	if (r || !*rel)
		return r; // the archive itself: created
	r = fm_arc_find(rel, 0, 0);
	if (r)
		return r < 0 ? r : FM_ERR_EXISTS;
	if (ws.nold + ws.nnew >= 65534)
		return FM_ERR_NOTSUP;
	n = ws_name(rel, 1, name);
	if (n < 0)
		return n;
	r = fm_arc_out();
	if (r)
		return r;
	hlen = ws_local(ws.pos, name, n, 0, RWED);
	if (hlen < 0)
		return (int)hlen;
	r = fm_arc_add(rel, ws.pos, FM_ARC_NEW);
	if (r)
		return r;
	ws.last = ws.pos;
	ws.pos += (ULONG)hlen;
	return 0;
}

static int zip_mkdir(const char *path) {
	int r = make_dir(path);
	next_note[0] = 0; // used up, also when nothing was written
	return r ? fail(r) : 0;
}

// The header of an entry this command has written.
static int own_header(const char *path, ULONG *off) {
	struct fm_arc_rec *rec;
	const char *rel;
	int r;

	*off = FM_ARC_NONE;
	if (!fm_arc_inside(&arc_fmt, path, &rel))
		return FM_ERR_NOTSUP;
	if (!*rel)
		return 0;
	r = fm_arc_find(rel, &rec, 0);
	if (r <= 0)
		return r ? r : FM_ERR_NOTFOUND;
	if (!(rec->flags & FM_ARC_NEW) || (rec->flags & FM_ARC_SUB))
		return FM_ERR_NOTSUP;
	*off = rec->at;
	return fm_arc_get(*off, whdr, 30);
}

static int zip_set_prot(const char *path, ULONG mask, ULONG setbits,
			ULONG clearbits) {
	ULONG off, old, at;
	int r = own_header(path, &off);

	if (r)
		return fail(r);
	if (off == FM_ARC_NONE)
		return 0;
	at = off;
	off += 30 + rd16(whdr + 26);
	r = fm_arc_get(off, whdr, LOCAL_EXTRA);
	if (r)
		return fail(r);
	old = rd32(whdr + 4);
	wr32(whdr, ((old & ~(clearbits & mask)) | (setbits & mask))
		   & FM_PROT_ALL);
	r = fm_arc_put(off + 4, whdr, 4);
	return r ? fail(fm_arc_broken(at, r)) : 0;
}

static int zip_get_comment(const char *path, char *out) {
	struct fm_entry e;
	int r = 0;

	out[0] = 0;
	if (!fm_comment_recall(path, out)) {
		r = zip_stat(path, &e);
		if (!r)
			fm_comment_recall(path, out); // (none: the root)
	}
	return r;
}

static void zip_next_comment(const char *text) {
	fm_comment_copy(next_note, (const UBYTE *)text, FM_MAX_COMMENT);
}

// The entry's own date in place of the time of packing; directory() copies
// it into the central directory.
static int zip_set_date(const char *path, const struct fm_entry *e) {
	ULONG off;
	UBYTE b[4];
	int r = own_header(path, &off);

	if (!r && off != FM_ARC_NONE) {
		wr32(b, fm_dos_stamp(e));
		r = fm_arc_put(off + 10, b, 4);
		if (r)
			fm_arc_broken(off, r);
	}
	return r ? fail(r) : 0;
}

// Finish what was done to the archive.
static int zip_flush(const char *path, int err, fm_flush_step step, void *ctx) {
	const char *rel;
	int r;

	if (!fm_arc_inside(&arc_fmt, path, &rel))
		return 0;
	if (ws.writing) { // an entry left open: drop it
		fm_deflate_abort();
		ws.writing = 0;
	}
	r = fm_arc_flush(err, step, ctx);
	return r ? fail(r) : 0;
}

const struct fm_provider_ops fm_zip_ops = {
	.name = "zip",
	// Shown, not editable: protection bits come from the archive's host
	// attributes.
	.attributes = FM_ATTR_SIZE | FM_ATTR_DATE | FM_ATTR_PROT,
	.prot_bits = 0,
	.archive_ext = ".zip", // copying into "<name>.zip/" creates one
	.claims = zip_claims,
	.error = zip_error,
	.opendir = zip_opendir,
	.readdir = zip_readdir,
	.closedir = zip_closedir,
	.stat = zip_stat,
	.open = zip_open,
	.read = zip_read,
	.write = zip_write,
	.close = zip_close,
	.seek = 0,
	.unlink = zip_unlink,
	.rename = zip_rename,
	.mkdir = zip_mkdir,
	.set_prot = zip_set_prot,
	.set_date = zip_set_date,
	.get_comment = zip_get_comment,
	.next_comment = zip_next_comment,
	.volinfo = 0,
	.flush = zip_flush,
	.unlink_tree = zip_unlink_tree,
	.added = zip_added,
	.can_change = zip_can_change,
	.idle = fm_inflate_release,
};
