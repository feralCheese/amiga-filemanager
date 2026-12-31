// fm_lha - LHA/LZH archive provider. See fm_lha.h.
//
// Format notes (lhasa lib/lha_file_header.c and ext_header.c are the
// reference; delharc agrees): an archive is a sequence of entries, each a
// header followed by its compressed data, ended by a 0 byte or the end of
// the file. All fields little-endian. Header levels:
//   0/1  byte 0 = size of the base header after its first two bytes, byte 1
//        = byte sum of those bytes. Method 2-6, packed size 7, size 11,
//        MS-DOS date/time 15, attribute 19, level 20, name length 21, name,
//        CRC-16 of the data. Level 1 adds the OS id and a chain of extended
//        headers, whose total length is counted in the packed size.
//   2    16-bit total header size at 0; Unix time at 15; CRC-16 21; OS 23;
//        extended headers from 24.
//   3    as 2 with 32-bit sizes (word size 4 at 0, header size at 24).
// Extended header: [size][type][payload], size covering all three; a zero
// size ends the chain. 0x00 CRC-16 of the whole header, 0x01 file name,
// 0x02 directory (0xFF separators), 0x39 multi-volume, 0x3F comment, 0x40
// MS-DOS attributes, 0x50 Unix mode, 0x54 Unix time, 0x71 comment (MorphOS).
// Amiga LhA (OS 'A', and level 0) keeps the AmigaDOS protection byte in the
// attribute field, r/w/e/d inverted as in a FileInfoBlock, and may append
// a file comment after a NUL in the name (fm_lha writes it so, too).
//
// Every entry carries a CRC-16 of its data: reading checks it (and the
// size) at the end of the entry, so damage is reported, not extracted.
#include "support/gcc8_c_support.h"
#include "fm_str.h"
#include "fm_lha.h"
#include "fm_crc.h"
#include "fm_sys.h"
#include "fm_arc.h"
#include "fm_lz5.h"
#include "fm_lh1.h"
#include "fm_lh2.h"
#include "fm_lzs.h"
#include "fm_lh5w.h"

#include <exec/types.h>

#define LBUF 512  // read window per open archive handle (like fm_zip's ZBUF)
#define LSEEN 64  // directory names remembered per listing (dedupe)
#define HBUF 260  // a level 0/1 base header (at most 2 + 255 bytes)

#define RWED (FM_PROT_READ | FM_PROT_WRITE | FM_PROT_EXECUTE | FM_PROT_DELETE)

// How an entry's data is stored.
enum {
	K_UNSUP, // listed, but cannot be extracted (-pm?-, LHark -lh7-, ...)
	K_DIR,
	K_STORE, // -lh0-, -lz4-
	K_LZ5,   // -lh4- .. -lh7-, -lhx-
	K_LH1,
	K_LH2,   // -lh2-, -lh3- (fm_lh2; larc = 1 for -lh3-)
	K_LZS,   // -lzs-
	K_LARC5, // -lz5-
};

// Where the protection bits come from.
enum { P_AMIGA, P_UNIX, P_DOS };

// An open archive file in its own provider (usually AmigaDOS), shared by
// every listing and entry of that archive: copying a tree out holds one
// listing per level plus the entry being read, and each would otherwise
// cost an AmigaDOS file handle (there are FM_ADOS_MAX_FILES).
struct lfh {
	const struct fm_provider_ops *u;
	struct fm_file *f;
	ULONG size;  // archive file size
	ULONG fpos;  // position of the file
	UWORD refs;
	char arch[FM_MAX_PATH];
};

// Buffered, seekable reader over an archive file (fm_zip's zsrc, with the
// file handle shared): a 512-byte window per listing / entry.
struct lsrc {
	struct lfh *h;
	ULONG size;  // archive file size
	ULONG base;  // buf holds bytes [base, base + len)
	UWORD len;
	UBYTE buf[LBUF];
};

// One header, decoded.
struct lent {
	char name[FM_MAX_PATH]; // full name in the archive ("a/b/c.txt")
	ULONG csize, usize;     // packed and original size
	ULONG data;             // offset of the data
	ULONG next;             // offset of the next header
	UWORD crc;              // CRC-16 of the data
	UWORD year;
	UBYTE month, day, hour, minute, second;
	UBYTE kind, is_dir, multi;
	UBYTE ringbits, offbits; // K_LZ5
	UBYTE larc;              // K_LZS: 1 = -lz5-
	UBYTE method[5];         // as stored: "-lh5-"
	ULONG prot;
};

struct ldir {
	struct lsrc src;
	ULONG next;      // offset of the next header
	UWORD plen;      // length of prefix
	UWORD nseen;
	UBYTE done;
	char prefix[FM_MAX_PATH]; // directory inside the archive, "" or "a/b/"
	ULONG seen[LSEEN];        // hashes of directory names already listed
};

struct lfile {
	struct lsrc src;
	ULONG pos;   // next packed byte in the archive file
	ULONG left;  // packed bytes not yet read
	ULONG out;   // bytes delivered so far
	ULONG usize; // expected size
	void *dec;   // decoder state (fm_mem_alloc), decsize bytes
	ULONG decsize;
	UWORD crc, want_crc;
	UBYTE kind;
};

#define LFH_MAX 3 // archives open at once (e.g. one listed, one copied from)

static struct lfh lfhs[LFH_MAX];
// Listings and entries take their memory while they are open: 1K and 0.5K
// each (change changing-archives).
static UBYTE ndirs, nfiles;
static struct lsrc stat_src; // stat() scans with its own window
static struct lsrc osrc;     // the archive being changed, as it was ...
static struct lsrc wsrc;     // ... and the file being written, read back
static struct lfh wfh;       // through the write handle
static struct lent ltmp;     // scratch entry (stack is small)
static UBYTE hbuf[HBUF];     // header scratch
static char lnote[FM_MAX_COMMENT]; // comment of the header last read
static char next_note[FM_MAX_COMMENT]; // see lha_next_comment()
static char fname[FM_MAX_PATH], pname[FM_MAX_PATH]; // name parts
static UBYTE name_cut; // they did not fit: the entry must not be used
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

static int lha_error(void) {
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

// Split "DF0:dir/Games.lha/a/b" at the first component ending in ".lha" or
// ".lzh" that is followed by '/': arch = "DF0:dir/Games.lha", *rel = "a/b".
// Same shape as fm_zip's split(); the two extensions are one format.
static int split(const char *path, char *arch, const char **rel) {
	int i, start = 0;

	for (i = 0; path[i] && i < FM_MAX_PATH; i++) {
		if (path[i] == ':') {
			start = i + 1;
		} else if (path[i] == '/') {
			const char *x = path + i - 4;
			int ext = i - start > 4 && x[0] == '.'
				&& lower(x[1]) == 'l'
				&& ((lower(x[2]) == 'h' && lower(x[3]) == 'a')
				    || (lower(x[2]) == 'z'
					&& lower(x[3]) == 'h'));
			if (ext) {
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

// ---- archive reader -----------------------------------------------------------

static int src_open(struct lsrc *s, const char *arch) {
	struct fm_entry e;
	struct lfh *h = 0;
	int i, r;

	s->h = 0;
	s->base = 0;
	s->len = 0;
	for (i = 0; i < LFH_MAX; i++)
		if (lfhs[i].refs && same_ci(lfhs[i].arch, arch)) {
			h = &lfhs[i];
			h->refs++;
			s->h = h;
			s->size = h->size;
			return 0;
		}
	for (i = 0; i < LFH_MAX; i++)
		if (!lfhs[i].refs) {
			h = &lfhs[i];
			break;
		}
	if (!h)
		return FM_ERR_NOMEM;
	h->u = fm_provider_for_path(arch);
	if (!h->u || h->u == &fm_lha_ops || !h->u->seek)
		return FM_ERR_NOTSUP; // archives inside archives: not supported
	r = h->u->stat(arch, &e);
	if (r)
		return r;
	if (e.is_dir)
		return FM_ERR_NOTSUP;
	h->f = h->u->open(arch, FM_OPEN_READ);
	if (!h->f)
		return h->u->error ? h->u->error() : FM_ERR_IO;
	memcpy(h->arch, arch, FM_MAX_PATH);
	h->size = s->size = e.size;
	h->fpos = 0;
	h->refs = 1;
	s->h = h;
	return 0;
}

static void src_close(struct lsrc *s) {
	struct lfh *h = s->h;
	if (h && h->refs && !--h->refs)
		h->u->close(h->f);
	s->h = 0;
}

static int src_at(struct lsrc *s, ULONG off) {
	struct lfh *h = s->h;
	if (off != h->fpos) {
		int r = h->u->seek(h->f, off);
		if (r)
			return r;
		h->fpos = off;
	}
	return 0;
}

// Load the window with the bytes from off on.
static int src_fill(struct lsrc *s, ULONG off) {
	ULONG want;
	LONG n;
	int r;

	if (off >= s->size)
		return FM_ERR_BADARCHIVE;
	want = s->size - off;
	if (want > LBUF)
		want = LBUF;
	r = src_at(s, off);
	if (r)
		return r;
	n = s->h->u->read(s->h->f, s->buf, want);
	if (n <= 0)
		return n < 0 ? (int)n : FM_ERR_BADARCHIVE;
	s->h->fpos += (ULONG)n;
	if (s->h == &wfh && ws.hold_at != FM_ARC_NONE
	    && ws.hold_at - off < (ULONG)n)
		s->buf[ws.hold_at - off] = ws.hold; // (0 in the file so far)
	s->base = off;
	s->len = (UWORD)n;
	return 0;
}

// Copy n bytes at off into dst (headers and names).
static int src_get(struct lsrc *s, ULONG off, UBYTE *dst, ULONG n) {
	if (off > s->size || n > s->size - off)
		return FM_ERR_BADARCHIVE;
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
static LONG src_read(struct lsrc *s, ULONG off, UBYTE *dst, ULONG n) {
	ULONG k;
	LONG got;
	int r;

	if (n >= LBUF && !(off >= s->base && off < s->base + s->len)) {
		r = src_at(s, off);
		if (r)
			return r;
		got = s->h->u->read(s->h->f, dst, n);
		if (got > 0)
			s->h->fpos += (ULONG)got;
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

// ---- header parsing ------------------------------------------------------------

// MS-DOS date/time (level 0/1).
static void dos_date(ULONG raw, struct lent *z) {
	if (!raw)
		return;
	z->year = (UWORD)(1980 + ((raw >> 25) & 0x7F));
	z->month = (UBYTE)((raw >> 21) & 15);
	z->day = (UBYTE)((raw >> 16) & 31);
	z->hour = (UBYTE)((raw >> 11) & 31);
	z->minute = (UBYTE)((raw >> 5) & 63);
	z->second = (UBYTE)((raw & 31) << 1);
	if (z->second > 59)
		z->second = 59;
}

// Unix time (level 2/3, extended header 0x54); shown as UTC.
static void unix_date(ULONG t, struct lent *z) {
	LONG days = (LONG)(t / 86400), doe, yoe, doy, mp, y, era;
	ULONG rem = t % 86400;

	if (!t)
		return;
	z->hour = (UBYTE)(rem / 3600);
	z->minute = (UBYTE)(rem / 60 % 60);
	z->second = (UBYTE)(rem % 60);
	days += 719468; // civil_from_days (H. Hinnant)
	era = days / 146097;
	doe = days - era * 146097;
	yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	y = yoe + era * 400;
	doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
	mp = (5 * doy + 2) / 153;
	z->day = (UBYTE)(doy - (153 * mp + 2) / 5 + 1);
	z->month = (UBYTE)(mp < 10 ? mp + 3 : mp - 9);
	z->year = (UWORD)(y + (z->month <= 2));
}

// Method name -> how to read it.
static void set_method(struct lent *z, const UBYTE *m) {
	z->kind = K_UNSUP;
	if (m[0] != '-' || m[4] != '-')
		return;
	if (m[1] == 'l' && m[2] == 'h') {
		switch (m[3]) {
		case 'd': z->kind = K_DIR; break;
		case '0': z->kind = K_STORE; break;
		case '1': z->kind = K_LH1; break;
		case '2':
		case '3': z->kind = K_LH2; z->larc = m[3] == '3'; break;
		case '4':
		case '5': z->kind = K_LZ5; z->ringbits = 13; z->offbits = 4;
			break;
		case '6': z->kind = K_LZ5; z->ringbits = 15; z->offbits = 5;
			break;
		case '7': z->kind = K_LZ5; z->ringbits = 16; z->offbits = 5;
			break;
		case 'x': z->kind = K_LZ5; z->ringbits = 19; z->offbits = 5;
			break;
		}
	} else if (m[1] == 'l' && m[2] == 'z') {
		if (m[3] == '4')
			z->kind = K_STORE;
		else if (m[3] == 's' || m[3] == '5') {
			z->kind = K_LZS;
			z->larc = m[3] == '5';
		}
	}
}

// Copy a name part, cutting at NUL when the writer may hide a comment
// there, turning separators into '/'.
static void take_name(char *dst, const UBYTE *src, ULONG n, int nulcut,
		      int seps) {
	ULONG i, k = 0;

	for (i = 0; i < n && k < FM_MAX_PATH - 1; i++) {
		UBYTE c = src[i];
		if (c == 0 && nulcut)
			break;
		if (seps && (c == '\\' || c == 0xFF))
			c = '/';
		else if (!seps && c == '/')
			c = '_'; // a file name may not carry a path
		dst[k++] = (char)c;
	}
	dst[k] = 0;
}

// The comment behind the NUL of an Amiga name field, if there is one.
static void take_note(const UBYTE *src, ULONG n) {
	ULONG i;
	for (i = 0; i < n && src[i]; i++)
		;
	if (i < n && !lnote[0])
		fm_comment_copy(lnote, src + i + 1, n - i - 1);
}

// z->name = path + name, cleaned like lhasa does: empty and "." parts
// dropped, ".." removes the part before it but never climbs above the
// archive root (an archive must not reach outside the folder it is
// extracted to), leading '/' ignored, ':' replaced.
static void build_name(struct lent *z) {
	char *out = z->name;
	int n = 0, part;
	const char *s;

	for (part = 0; part < 2; part++) {
		s = part ? fname : pname;
		while (*s) {
			const char *e = s;
			int len;
			while (*e && *e != '/')
				e++;
			len = (int)(e - s);
			if (len == 2 && s[0] == '.' && s[1] == '.') {
				while (n > 0 && out[n - 1] != '/')
					n--; // back to the parent
				if (n > 0)
					n--;
			} else if (!(len == 0 || (len == 1 && s[0] == '.'))) {
				int i;
				if (n && n < FM_MAX_PATH - 1)
					out[n++] = '/';
				for (i = 0; i < len && n < FM_MAX_PATH - 1; i++)
					out[n++] = s[i] == ':' ? '_' : s[i];
				if (i < len)
					name_cut = 1;
			}
			s = *e ? e + 1 : e;
		}
	}
	out[n] = 0;
	if (name_cut && n)
		out[n - 1] = FM_NAME_CUT;
	name_cut = 0;
}

// Walk an extended header chain from the size field at q. limit = end of
// the header (level 2/3) or 0 (level 1: the chain runs into the file).
// *endq = position of the terminating zero size; *total = sum of sizes.
static int walk_ext(struct lsrc *s, ULONG q, ULONG limit, int fsz,
		    struct lent *z, int amiga, ULONG *endq, ULONG *total,
		    ULONG *crcpos, UWORD *unix_mode, UBYTE *dosattr,
		    UBYTE *have) {
	UBYTE b[5];
	int guard = 0, r;

	*total = 0;
	for (;;) {
		ULONG sz, plen, ppos;

		r = src_get(s, q, b, (ULONG)fsz);
		if (r)
			return r;
		sz = fsz == 4 ? rd32(b) : rd16(b);
		if (sz == 0)
			break;
		if (sz < (ULONG)fsz + 1 || ++guard > 256
		    || (limit && q + sz > limit))
			return FM_ERR_BADARCHIVE;
		ppos = q + (ULONG)fsz + 1;
		plen = sz - (ULONG)fsz - 1;
		r = src_get(s, ppos - 1, b, 1); // type
		if (r)
			return r;
		switch (b[0]) {
		case 0x00: // CRC-16 of the whole header
			*crcpos = ppos;
			*have |= 1;
			break;
		case 0x01: // file name
		case 0x02: { // directory, 0xFF separated
			ULONG n = plen;
			if (n > FM_MAX_PATH - 1) {
				n = FM_MAX_PATH - 1;
				name_cut = 1;
			}
			r = src_get(s, ppos, hbuf, n);
			if (r)
				return r;
			if (b[0] == 1) {
				take_name(fname, hbuf, n, amiga, 0);
				if (amiga)
					take_note(hbuf, n);
			} else
				take_name(pname, hbuf, n, 0, 1);
			break;
		}
		case 0x3F:   // comment
		case 0x71: { // comment, as MorphOS stores it
			UBYTE t[FM_MAX_COMMENT];
			ULONG n = plen < FM_MAX_COMMENT ? plen : FM_MAX_COMMENT;
			r = src_get(s, ppos, t, n);
			if (r)
				return r;
			if (n && t[0])
				fm_comment_copy(lnote, t, n);
			break;
		}
		case 0x39: // multi-volume
			z->multi = 1;
			break;
		case 0x42: // 64-bit sizes: refuse what 32 bits cannot hold
			if (plen >= 16) {
				UBYTE w[16];
				if (!src_get(s, ppos, w, 16)
				    && (rd32(w + 4) || rd32(w + 12)))
					z->multi = 1;
			}
			break;
		case 0x40: // MS-DOS attributes
			if (plen >= 1 && !src_get(s, ppos, b, 1)) {
				*dosattr = b[0];
				*have |= 2;
			}
			break;
		case 0x50: // Unix mode
			if (plen >= 2 && !src_get(s, ppos, b, 2)) {
				*unix_mode = (UWORD)rd16(b);
				*have |= 4;
			}
			break;
		case 0x54: // Unix time
			if (plen >= 4 && !src_get(s, ppos, b, 4))
				unix_date(rd32(b), z);
			break;
		}
		*total += sz;
		q += sz;
	}
	*endq = q;
	return 0;
}

// CRC-16 of [from, to) with the two bytes at crcpos counted as zero.
static int header_crc(struct lsrc *s, ULONG from, ULONG to, ULONG crcpos,
		      UWORD *crc) {
	UWORD c = 0;

	while (from < to) {
		ULONG n = to - from, i;
		int r;
		if (n > 64)
			n = 64;
		r = src_get(s, from, hbuf, n);
		if (r)
			return r;
		for (i = 0; i < n; i++)
			if (from + i == crcpos || from + i == crcpos + 1)
				hbuf[i] = 0;
		c = fm_crc16(c, hbuf, n);
		from += n;
	}
	*crc = c;
	return 0;
}

// Protection bits from what the header carries.
static ULONG prot_of(int kind, UBYTE attr, UWORD mode) {
	ULONG p;

	if (kind == P_AMIGA) // FileInfoBlock byte: r/w/e/d set = denied
		return ((ULONG)attr ^ 0x0F) & FM_PROT_ALL;
	if (kind == P_UNIX) {
		p = 0;
		if (mode & 0400)
			p |= FM_PROT_READ;
		if (mode & 0200)
			p |= FM_PROT_WRITE | FM_PROT_DELETE;
		if (mode & 0100)
			p |= FM_PROT_EXECUTE;
		return p;
	}
	p = RWED; // MS-DOS
	if (attr & 0x01)
		p &= ~(ULONG)(FM_PROT_WRITE | FM_PROT_DELETE);
	if (attr & 0x02)
		p |= FM_PROT_HIDDEN;
	return p;
}

// Decode the header at off. 1 = entry in *z, 2 = an entry to skip (a
// symbolic link, or a name that cleans away), 0 = end of archive, <0 error.
static int read_header(struct lsrc *s, ULONG off, struct lent *z) {
	ULONG hs, endq = 0, total = 0, crcpos = 0, hend;
	UWORD mode = 0, crc;
	UBYTE level, os = 0, attr, dosattr = 0, have = 0, unix_area = 0;
	int r, amiga, pk;

	if (off >= s->size)
		return 0;
	name_cut = 0;
	r = src_get(s, off, hbuf, 1);
	if (r)
		return r;
	if (hbuf[0] == 0)
		return 0; // end marker
	if (s->size - off < 22)
		return FM_ERR_BADARCHIVE;
	r = src_get(s, off, hbuf, 22);
	if (r)
		return r;
	if (hbuf[2] != '-' || hbuf[6] != '-')
		return FM_ERR_BADARCHIVE; // not an LHA header
	memset(z, 0, sizeof(*z));
	fname[0] = pname[0] = lnote[0] = 0;
	set_method(z, hbuf + 2);
	memcpy(z->method, hbuf + 2, 5);
	z->csize = rd32(hbuf + 7);
	z->usize = rd32(hbuf + 11);
	attr = hbuf[19];
	level = hbuf[20];

	if (level <= 1) {
		ULONG nl, sum = 0, i;

		hs = hbuf[0];
		if (hs < (level ? 25UL : 22UL))
			return FM_ERR_BADARCHIVE;
		r = src_get(s, off, hbuf, hs + 2);
		if (r)
			return r;
		for (i = 2; i < hs + 2; i++)
			sum += hbuf[i];
		if ((sum & 0xFF) != hbuf[1])
			return FM_ERR_BADARCHIVE; // header damaged
		dos_date(rd32(hbuf + 15), z);
		nl = hbuf[21];
		if ((level ? 25 : 22) + nl > hs)
			return FM_ERR_BADARCHIVE;
		z->crc = (UWORD)rd16(hbuf + 22 + nl);
		if (level == 1) {
			os = hbuf[24 + nl];
		} else if (hs > 22 + nl && hs - 22 - nl >= 12
			   && hbuf[24 + nl] == 'U' && hbuf[25 + nl] == 0) {
			// Level 0 Unix extended area: OS, 0, time, ..., mode,
			// uid, gid.
			const UBYTE *x = hbuf + 24 + nl;
			ULONG xl = hs - 22 - nl;
			os = 'U';
			unix_area = 1;
			unix_date(rd32(x + 2), z);
			mode = (UWORD)rd16(x + xl - 6);
			have |= 4;
		}
		amiga = os == 'A' || (level == 0 && !unix_area);
		take_name(fname, hbuf + 22, nl, amiga, 1);
		if (amiga)
			take_note(hbuf + 22, nl);
		// A level 0/1 name may hold the whole path: split it.
		{
			char *sl = 0, *p;
			for (p = fname; *p; p++)
				if (*p == '/')
					sl = p;
			if (sl) {
				char *d = fname;
				memcpy(pname, fname, (unsigned long)(sl - fname));
				pname[sl - fname] = 0;
				for (p = sl + 1; (*d++ = *p++) != 0;)
					; // overlapping: copy forwards
			}
		}
		if (level == 1) {
			r = walk_ext(s, off + hs, 0, 2, z, amiga, &endq, &total,
				     &crcpos, &mode, &dosattr, &have);
			if (r)
				return r;
			if (total > z->csize)
				return FM_ERR_BADARCHIVE;
			z->csize -= total;
			z->data = endq + 2;
		} else {
			z->data = off + hs + 2;
		}
		hend = z->data;
	} else if (level == 2 || level == 3) {
		ULONG q;
		int fsz = level == 3 ? 4 : 2;

		if (level == 2) {
			hs = rd16(hbuf);
			if (hs < 26)
				return FM_ERR_BADARCHIVE;
			r = src_get(s, off, hbuf, 26);
			q = off + 24;
		} else {
			if (rd16(hbuf) != 4)
				return FM_ERR_BADARCHIVE;
			r = src_get(s, off, hbuf, 32);
			hs = r ? 0 : rd32(hbuf + 24);
			q = off + 28;
			if (!r && hs < 32)
				return FM_ERR_BADARCHIVE;
		}
		if (r)
			return r;
		z->crc = (UWORD)rd16(hbuf + 21);
		os = hbuf[23];
		if (level == 2 && os == 'K')
			hs += 2; // OS-9/68k LHA writes the size 2 short
		unix_date(rd32(hbuf + 15), z);
		amiga = os == 'A';
		if (off + hs > s->size)
			return FM_ERR_BADARCHIVE;
		r = walk_ext(s, q, off + hs, fsz, z, amiga, &endq, &total,
			     &crcpos, &mode, &dosattr, &have);
		if (r)
			return r;
		z->data = hend = off + hs;
	} else {
		return FM_ERR_BADARCHIVE; // unknown header level
	}
	if (z->data > s->size || z->csize > s->size - z->data)
		return FM_ERR_BADARCHIVE; // archive shorter than it says
	z->next = z->data + z->csize;
	if (have & 1) {
		UWORD want;
		UBYTE b[2];
		r = src_get(s, crcpos, b, 2);
		if (!r)
			r = header_crc(s, off, hend, crcpos, &crc);
		if (r)
			return r;
		want = (UWORD)rd16(b);
		if (crc != want)
			return FM_ERR_BADARCHIVE;
	}
	// LHark (DOS) writes its own, incompatible -lh7- with OS byte ' ' in
	// a level 1 header (lhasa calls it -lk7-): not readable here.
	if (level == 1 && os == ' ' && z->kind == K_LZ5 && z->ringbits == 16)
		z->kind = K_UNSUP;
	if (have & 2)
		attr = dosattr;
	pk = amiga ? P_AMIGA : (have & 4) ? P_UNIX : P_DOS;
	z->prot = prot_of(pk, attr, mode);
	// Directories: -lhd-, or (Amiga LhA) -lh0- with no data and no name.
	if (z->kind == K_DIR || (z->kind == K_STORE && z->usize == 0
				 && !fname[0] && pname[0]))
		z->is_dir = 1;
	if (z->kind == K_DIR && (have & 4) && (mode & 0170000) == 0120000)
		return 2; // a Unix symbolic link: not representable here
	if (!z->is_dir && !fname[0]) // a file without a name (lhasa's)
		memcpy(fname, "__unknown", 10);
	build_name(z);
	if (!z->name[0])
		return 2;
	return 1;
}

// ---- entry conversion -------------------------------------------------------------

static void fill(struct fm_entry *e, const struct lent *z, const char *nm,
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
	e->prot = z->is_dir || !dir ? z->prot : RWED;
	e->year = z->year;
	e->month = z->month;
	e->day = z->day;
	e->hour = z->hour;
	e->minute = z->minute;
	e->second = z->second;
}

// Scan the archive for rel ("a/b" or "a/b/"). 1 = file (z filled),
// 2 = directory (z filled if it has its own entry), 0 = not there, <0 error.
// Of names that differ only in case, the one spelled like rel is taken.
static int find_entry(struct lsrc *s, const char *rel, struct lent *z) {
	ULONG off = 0, other = FM_ARC_NONE;
	int rlen = rel_len(rel), r, i, implied = 0;

	for (;;) {
		r = read_header(s, off, z);
		if (r <= 0)
			break;
		if (r == 1 && prefix_ci(z->name, rel, rlen)) {
			if (z->name[rlen] == 0) {
				if (z->is_dir)
					return 2;
				for (i = 0; i < rlen && z->name[i] == rel[i]; i++)
					;
				if (i == rlen)
					return 1;
				if (other == FM_ARC_NONE)
					other = off;
			}
			if (z->name[rlen] == '/')
				implied = 1; // "a/b/c" implies directory a/b
		}
		off = z->next;
	}
	if (r < 0)
		return r;
	if (other != FM_ARC_NONE)
		return read_header(s, other, z);
	if (implied) {
		lnote[0] = 0; // (the last header's)
		memset(z, 0, sizeof(*z));
		z->is_dir = 1;
		z->prot = RWED;
		return 2;
	}
	return 0;
}

// ---- writing ---------------------------------------------------------------------
//
// See fm_arc for how an archive is made and changed. New entries get level-1
// headers, OS 'A', the AmigaDOS protection byte in the attribute field (as
// Amiga LhA writes it) and the directory part in an extended header 0x02;
// files are packed with -lh5- (empty ones stored as -lh0-), drawers are
// -lhd- entries. close() patches sizes and CRC into the header (and its
// checksum); set_prot() patches the attribute.
//
// Entries added to an archive start where its end marker is, a 0 byte. The
// first byte of the first one is written as 0 too, until all are complete:
// if the machine stops in between, the archive is what it was.

static UBYTE whdr[HBUF + 3 + FM_MAX_PATH]; // header scratch
static ULONG old_end; // where the old archive ends: its end marker

static void wr16(UBYTE *p, ULONG v) {
	p[0] = (UBYTE)v;
	p[1] = (UBYTE)(v >> 8);
}

static void wr32(UBYTE *p, ULONG v) {
	wr16(p, v);
	wr16(p + 2, v >> 16);
}

// Decode the header at off of the file being written into *z: the reader
// shares the write handle (its position is handed over and back).
static int ws_entry(ULONG off, struct lent *z) {
	int r;

	wfh.u = ws.u;
	wfh.f = ws.f;
	wfh.fpos = ws.fpos;
	wsrc.h = &wfh;
	wsrc.size = ws.high;
	wsrc.len = 0;
	r = read_header(&wsrc, off, z);
	ws.fpos = wfh.fpos;
	return r == 1 ? 0 : r < 0 ? r : FM_ERR_BADARCHIVE;
}

static void header_sum(UBYTE *h) {
	ULONG i, sum = 0;
	for (i = 2; i < (ULONG)h[0] + 2; i++)
		sum += h[i];
	h[1] = (UBYTE)sum;
}

// Write a level-1 header for rel at off; *hlen = its length with the
// extended header. note: its comment, "" for none; it goes into the name
// field behind a NUL, as Amiga LhA writes it. old: the entry this one was
// (it gets a new name), or NULL.
static int ws_header(ULONG off, const char *rel, int dir, ULONG prot,
		     const char *note, const struct lent *old, ULONG *hlen) {
	int n = rel_len(rel), cut = n, nl, dl, i;
	int cl = note[0] ? (int)strlen(note) + 1 : 0; // with the NUL before it
	UBYTE *h = whdr, method[5], os = 'A';
	ULONG hs, stamp = ws.dostime, csize = 0;

	if (n == 0)
		return FM_ERR_NOTFOUND;
	if (!dir)
		while (cut > 0 && rel[cut - 1] != '/')
			cut--;
	// cut: start of the file name (dir: n, the whole path is directory)
	nl = n - cut;
	dl = dir ? n : (cut > 0 ? cut - 1 : 0);
	if (nl + cl > 200)
		return FM_ERR_LONG;
	memcpy(method, dir ? "-lhd-" : "-lh5-", 5);
	if (old) {
		struct fm_entry e;
		if (!dir)
			memcpy(method, old->method, 5);
		csize = old->csize;
		fill(&e, old, "", 0, dir);
		stamp = fm_date_usable(&e) ? fm_dos_stamp(&e) : 0;
		if (old->kind == K_UNSUP && method[3] == '7')
			os = ' '; // LHark's own -lh7- is known by this
	}
	memcpy(h + 22, rel + cut, (unsigned long)nl);
	if (cl) {
		h[22 + nl] = 0;
		memcpy(h + 23 + nl, note, (unsigned long)cl - 1);
		nl += cl; // from here on the length of the name field
	}
	hs = 25 + (ULONG)nl;
	h[0] = (UBYTE)hs;
	memcpy(h + 2, method, 5);
	wr32(h + 7, csize + (dl ? 3 + (ULONG)dl + 1 : 0)); // with the ext header
	wr32(h + 11, old ? old->usize : 0);
	wr32(h + 15, stamp);
	h[19] = (UBYTE)((prot ^ 0x0F) & 0xFF); // AmigaDOS: r/w/e/d inverted
	h[20] = 1;
	h[21] = (UBYTE)nl;
	wr16(h + 22 + nl, old ? old->crc : 0); // CRC-16, patched on close
	h[24 + nl] = os;
	wr16(h + 25 + nl, dl ? 3 + (ULONG)dl + 1 : 0);
	*hlen = hs + 2;
	if (dl) { // extended header 0x02: the directory, 0xFF separated
		UBYTE *x = h + hs + 2;
		x[0] = 0x02;
		for (i = 0; i < dl; i++)
			x[1 + i] = rel[i] == '/' ? 0xFF : (UBYTE)rel[i];
		x[1 + dl] = 0xFF;
		wr16(x + 2 + dl, 0); // end of the chain
		*hlen += 3 + (ULONG)dl + 1;
	}
	header_sum(h);
	return fm_arc_put(off, h, *hlen);
}

// ---- what fm_arc asks for

static int arc_scan(void) {
	ULONG off = 0;
	int r = src_open(&osrc, ws.arch);

	if (!r && osrc.size == 0)
		r = FM_ERR_BADARCHIVE;
	while (!r) {
		r = read_header(&osrc, off, &ltmp);
		if (r <= 0) {
			if (!r && !off && osrc.size > 1)
				r = FM_ERR_BADARCHIVE; // begins with a 0: no LHA
			break;
		}
		if (ltmp.multi)
			r = FM_ERR_NOTSUP; // continued in another archive
		else
			r = fm_arc_add(ltmp.name, off, r == 2 ? FM_ARC_HID : 0);
		off = ltmp.next;
	}
	old_end = off;
	return r;
}

static void arc_unscan(void) {
	src_close(&osrc);
}

static int arc_info(const struct fm_arc_rec *rec, struct fm_arc_info *i) {
	int r;
	if (rec->flags & FM_ARC_NEW) {
		r = ws_entry(rec->at, &ltmp);
	} else {
		r = read_header(&osrc, rec->at, &ltmp);
		r = r > 0 ? 0 : r ? r : FM_ERR_BADARCHIVE;
	}
	if (r)
		return r;
	memcpy(i->name, ltmp.name, FM_MAX_PATH);
	i->dir = ltmp.is_dir;
	i->prot = ltmp.prot;
	i->csize = ltmp.csize;
	return 0;
}

static LONG arc_oread(ULONG off, UBYTE *buf, ULONG n) {
	return src_read(&osrc, off, buf, n);
}

static int arc_extend(void) {
	ws.pos = ws.hold_at = ws.added = old_end;
	return 0;
}

static int arc_mkdir(const char *rel) {
	ULONG hlen;
	int r = ws_header(ws.pos, rel, 1, RWED, "", 0, &hlen);
	if (!r)
		r = fm_arc_add(rel, ws.pos, FM_ARC_NEW);
	if (r)
		return r;
	ws.last = ws.pos;
	ws.pos += hlen;
	return 0;
}

// Copy what stays, in runs as long as possible.
static int keep_entries(void) {
	struct fm_arc_blk *b = ws.first;
	struct fm_arc_rec *k;
	ULONG from = 0, to = 0, hlen; // the run
	UWORD i = 0;
	int r = 0, moved;

	// Each entry goes on to the next record that is not only a drawer.
	for (k = fm_arc_each(&b, &i); !r && k && !(k->flags & FM_ARC_NEW);) {
		struct fm_arc_rec *cur = k;
		ULONG end;
		while ((k = fm_arc_each(&b, &i)) != 0 && (k->flags & FM_ARC_SUB)
		       && !(k->flags & FM_ARC_NEW))
			;
		end = k && !(k->flags & FM_ARC_NEW) ? k->at : old_end;
		if (cur->flags & (FM_ARC_GONE | FM_ARC_SUB))
			continue;
		moved = 0;
		if (ws.rens && !(cur->flags & FM_ARC_HID)) {
			r = read_header(&osrc, cur->at, &ltmp);
			if (r != 1)
				return r < 0 ? r : FM_ERR_BADARCHIVE;
			r = 0;
			moved = fm_arc_newname(ltmp.name);
			if (moved < 0)
				return moved;
		}
		if (cur->at != to || moved) {
			r = fm_arc_copy(from, to - from);
			from = to = cur->at;
		}
		if (moved && !r) {
			r = ws_header(ws.pos, ltmp.name, ltmp.is_dir, ltmp.prot,
				      lnote, &ltmp, &hlen);
			ws.pos += hlen;
			from = ltmp.data;
		}
		to = end;
	}
	return r ? r : fm_arc_copy(from, to - from);
}

static int arc_finish(void) {
	static const UBYTE marker = 0;
	int r = ws.mode == FM_ARC_REWRITE ? keep_entries() : 0;

	while (!r) {
		// Bytes after it (an entry cut off by a cancel was longer than
		// what replaced it; KS1.3 cannot shorten a file) are ignored
		// by readers.
		r = fm_arc_put(ws.pos, &marker, 1);
		if (!r || !ws.nnew || ws.mode == FM_ARC_REWRITE)
			break;
		fm_arc_cut(); // no room even for that: without the last one
		if (!fm_arc_put(ws.pos, &marker, 1))
			break; // (r says that something is missing)
		r = 0;
	}
	if (ws.hold_at != FM_ARC_NONE && ws.nnew) { // now they count
		UBYTE first = ws.hold;
		ULONG at = ws.hold_at;
		int e;
		ws.hold_at = FM_ARC_NONE;
		e = fm_arc_put(at, &first, 1);
		if (!r)
			r = e;
	}
	return r;
}

static int arc_check(const char *path, ULONG count) {
	ULONG off = 0;
	int r = src_open(&osrc, path);

	while (!r && (r = read_header(&osrc, off, &ltmp)) > 0) {
		off = ltmp.next;
		count--;
		r = 0;
	}
	src_close(&osrc);
	return r ? r : count ? FM_ERR_BADARCHIVE : 0;
}

static const struct fm_arc_fmt arc_fmt = {
	.split = split,
	.ops = &fm_lha_ops,
	.scan = arc_scan,
	.unscan = arc_unscan,
	.info = arc_info,
	.oread = arc_oread,
	.extend = arc_extend,
	.mkdir = arc_mkdir,
	.finish = arc_finish,
	.check = arc_check,
	.pack = fm_lh5w_init, // the encoder's memory
	.unpack = fm_lh5w_release,
};

// ---- an entry

// Packed bytes from fm_lh5w go straight after the header.
static LONG ws_out(void *ctx, const UBYTE *buf, ULONG n) {
	int r;
	(void)ctx;
	r = fm_arc_put(ws.data + ws.csize, buf, n);
	if (r)
		return r;
	ws.csize += n;
	return (LONG)n;
}

// The announced comment into note; it serves one entry only.
static void use_note(char *note) {
	fm_comment_copy(note, (const UBYTE *)next_note, FM_MAX_COMMENT);
	next_note[0] = 0;
}

static struct fm_file *ws_open(const char *arch, const char *rel, int replace) {
	char note[FM_MAX_COMMENT];
	ULONG hlen = 0;
	int r = fm_arc_begin(&arc_fmt, arch);
	use_note(note);

	if (!r && ws.writing)
		r = FM_ERR_INUSE; // one entry at a time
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
	if (!r)
		r = fm_arc_pack();
	if (!r)
		r = fm_arc_out();
	if (!r)
		r = fm_lh5w_begin(ws_out, 0);
	if (!r) {
		r = ws_header(ws.pos, rel, 0, RWED, note, 0, &hlen);
		if (r)
			fm_lh5w_abort();
	}
	if (r) {
		fail(r);
		return 0;
	}
	ws.cur = ws.pos;
	ws.data = ws.pos + hlen;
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
	ws.crc = fm_crc16((UWORD)ws.crc, (const UBYTE *)buf, len);
	ws.usize += len;
	r = fm_lh5w_write((const UBYTE *)buf, len);
	if (r) {
		ws.failed = r;
		return fail(r);
	}
	return (LONG)len;
}

// Re-read the base header at off into whdr (hs + 2 bytes).
static int ws_base(ULONG off) {
	int r = fm_arc_get(off, whdr, 1);
	if (!r)
		r = fm_arc_get(off, whdr, (ULONG)whdr[0] + 2);
	return r;
}

static int ws_close(void) {
	int r, nl;

	if (!ws.writing)
		return 0;
	ws.writing = 0;
	if (ws.failed) {
		fm_lh5w_abort();
		r = ws.failed;
	} else {
		r = fm_lh5w_end();
	}
	if (!r)
		r = ws_base(ws.cur);
	if (!r) {
		ULONG ext = rd32(whdr + 7); // the extended header bytes
		nl = whdr[21];
		if (ws.usize == 0)
			memcpy(whdr + 2, "-lh0-", 5); // nothing to pack
		wr32(whdr + 7, ext + ws.csize);
		wr32(whdr + 11, ws.usize);
		wr16(whdr + 22 + nl, ws.crc);
		header_sum(whdr);
		r = fm_arc_put(ws.cur, whdr, (ULONG)whdr[0] + 2);
	}
	if (!r) {
		ws.pos = ws.data + ws.csize;
		r = ws_entry(ws.cur, &ltmp);
	}
	if (!r)
		r = fm_arc_add(ltmp.name, ws.cur, FM_ARC_NEW);
	if (r) { // drop the entry: the next one overwrites it
		ws.pos = ws.cur;
		return fail(r);
	}
	ws.last = ws.cur;
	if (ws.replace && (r = fm_arc_replaced()) != 0)
		return fail(r);
	return 0;
}

// ---- provider operations --------------------------------------------------------

// "X.lha/..." and "X.lzh/..." are ours when X.lha/X.lzh is a file (a drawer
// named like an archive stays a drawer) or does not exist yet (copying
// into it creates the archive). Mirrors zip_claims.
static int lha_claims(const char *path) {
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
	u = fm_provider_for_path(arch);
	if (!u || u == &fm_lha_ops)
		return 0; // archives inside archives: not supported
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

static struct fm_file *lha_opendir(const char *path) {
	const char *rel;
	struct ldir *d;
	int r, n;

	if (!split(path, arch, &rel)) {
		fail(FM_ERR_NOTFOUND);
		return 0;
	}
	if (fm_arc_writing(&arc_fmt, arch)) {
		fail(FM_ERR_INUSE); // listable after flush()
		return 0;
	}
	d = ndirs < FM_LHA_MAX_DIRS ? fm_mem_alloc(sizeof(*d)) : 0;
	if (!d) {
		fail(FM_ERR_NOMEM);
		return 0;
	}
	r = src_open(&d->src, arch);
	if (!r && d->src.size == 0)
		r = FM_ERR_BADARCHIVE; // an empty file is no archive
	if (!r) { // the first header must parse: otherwise not an LHA file
		r = read_header(&d->src, 0, &ltmp);
		if (r == 0 && d->src.size > 1) // (an empty archive: one 0)
			r = FM_ERR_BADARCHIVE;
		else if (r > 0)
			r = 0;
	}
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
	d->next = 0;
	d->done = 0;
	ndirs++;
	return (struct fm_file *)d;
}

static LONG lha_readdir(struct fm_file *f, struct fm_entry *e) {
	struct ldir *d = (struct ldir *)f;
	struct lent *z = &ltmp;

	while (!d->done) {
		const char *rest, *slash;
		int r, nlen, dir, i;
		ULONG h;

		r = read_header(&d->src, d->next, z);
		if (r < 0)
			return fail(r);
		if (r == 0) {
			d->done = 1;
			break;
		}
		d->next = z->next;
		if (r == 2 || !prefix_ci(z->name, d->prefix, d->plen))
			continue;
		rest = z->name + d->plen;
		if (!*rest)
			continue; // the directory's own entry
		for (slash = rest; *slash && *slash != '/'; slash++)
			;
		nlen = (int)(slash - rest);
		dir = *slash == '/' || z->is_dir;
		if (nlen == 0)
			continue;
		if (dir) {
			// "a" and "a/x", "a/y" all name directory a: list it once.
			h = name_hash(rest, nlen);
			for (i = 0; i < d->nseen; i++)
				if (d->seen[i] == h)
					break;
			if (i < d->nseen)
				continue;
			if (d->nseen < LSEEN)
				d->seen[d->nseen++] = h;
		}
		fill(e, z, rest, nlen, dir);
		return 1;
	}
	return 0;
}

static int lha_closedir(struct fm_file *f) {
	struct ldir *d = (struct ldir *)f;
	src_close(&d->src);
	fm_mem_free(d, sizeof(*d));
	ndirs--;
	return 0;
}

static int lha_stat(const char *path, struct fm_entry *e) {
	const char *rel, *nm;
	int r, n;

	if (!split(path, arch, &rel))
		return fail(FM_ERR_NOTFOUND);
	if (!*rel) { // the archive root: a directory named like the file
		struct lent none;
		memset(&none, 0, sizeof(none));
		none.prot = RWED;
		for (nm = arch + strlen(arch); nm > arch && nm[-1] != '/'
		     && nm[-1] != ':'; nm--)
			;
		fill(e, &none, nm, (int)strlen(nm), 1);
		e->prot = RWED;
		return 0;
	}
	if (fm_arc_look(&arc_fmt, arch)) {
		struct fm_arc_rec *rec;
		r = fm_arc_find(rel, &rec, 0); // (leaves the entry in ltmp)
		if (r > 0 && (rec->flags & FM_ARC_SUB)) {
			memset(&ltmp, 0, sizeof(ltmp));
			lnote[0] = 0;
		}
	} else {
		r = src_open(&stat_src, arch);
		if (!r)
			r = find_entry(&stat_src, rel, &ltmp);
		src_close(&stat_src);
	}
	if (r < 0)
		return fail(r);
	if (r == 0)
		return fail(FM_ERR_NOTFOUND);
	n = rel_len(rel);
	for (nm = rel + n; nm > rel && nm[-1] != '/'; nm--)
		;
	fill(e, &ltmp, nm, (int)(rel + n - nm), r == 2);
	fm_comment_remember(path, lnote);
	return 0;
}

// Packed bytes for the decoders, up to the entry's packed size.
static int lha_in(void *ctx, UBYTE *buf, ULONG max) {
	struct lfile *lf = (struct lfile *)ctx;
	LONG got;

	if (!lf->left)
		return 0;
	if (max > lf->left)
		max = lf->left;
	got = src_read(&lf->src, lf->pos, buf, max);
	if (got == 0)
		return FM_ERR_BADARCHIVE; // archive shorter than it says
	if (got > 0) {
		lf->pos += (ULONG)got;
		lf->left -= (ULONG)got;
	}
	return (int)got;
}

static struct fm_file *lha_open(const char *path, ULONG mode) {
	const char *rel;
	struct lfile *lf;
	struct lent *z = &ltmp;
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
	lf = nfiles < FM_LHA_MAX_FILES ? fm_mem_alloc(sizeof(*lf)) : 0;
	if (!lf) {
		fail(FM_ERR_NOMEM);
		return 0;
	}
	lf->dec = 0;
	r = src_open(&lf->src, arch);
	if (!r) {
		struct fm_arc_rec *rec;
		if (!fm_arc_look(&arc_fmt, arch))
			r = find_entry(&lf->src, rel, z);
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
			r = (z->kind == K_UNSUP || z->multi) ? FM_ERR_NOTSUP
			    : (z->kind == K_STORE && z->csize != z->usize)
				? FM_ERR_BADARCHIVE
			    : 0;
	}
	if (!r) {
		lf->pos = z->data;
		lf->left = z->csize;
		lf->out = 0;
		lf->usize = z->usize;
		lf->crc = 0;
		lf->want_crc = z->crc;
		lf->kind = z->kind;
		switch (z->kind) {
		case K_LZ5:
			lf->decsize = sizeof(struct fm_lz5) + (1UL << z->ringbits);
			break;
		case K_LH1:
			lf->decsize = sizeof(struct fm_lh1);
			break;
		case K_LH2:
			lf->decsize = sizeof(struct fm_lh2);
			break;
		case K_LZS:
			lf->decsize = sizeof(struct fm_lzs);
			break;
		default:
			lf->decsize = 0;
		}
		if (lf->decsize && z->usize) {
			lf->dec = fm_mem_alloc(lf->decsize);
			if (!lf->dec)
				r = FM_ERR_NOMEM;
		}
	}
	if (!r && lf->dec) {
		if (z->kind == K_LZ5) {
			struct fm_lz5 *s = (struct fm_lz5 *)lf->dec;
			fm_lz5_begin(s, lha_in, lf, (UBYTE *)(s + 1),
				     z->ringbits, z->offbits);
		} else if (z->kind == K_LH1) {
			fm_lh1_begin((struct fm_lh1 *)lf->dec, lha_in, lf);
		} else if (z->kind == K_LH2) {
			fm_lh2_begin((struct fm_lh2 *)lf->dec, lha_in, lf,
				     z->larc);
		} else {
			fm_lzs_begin((struct fm_lzs *)lf->dec, lha_in, lf,
				     z->larc);
		}
	}
	if (r) {
		if (lf->dec)
			fm_mem_free(lf->dec, lf->decsize);
		lf->dec = 0;
		src_close(&lf->src);
		fm_mem_free(lf, sizeof(*lf));
		fail(r);
		return 0;
	}
	nfiles++;
	return (struct fm_file *)lf;
}

static LONG lha_read(struct fm_file *f, void *buf, ULONG len) {
	struct lfile *lf = (struct lfile *)f;
	LONG got;

	if (f == (struct fm_file *)&ws)
		return fail(FM_ERR_IO); // write handle
	if (len > lf->usize - lf->out)
		len = lf->usize - lf->out; // never decode past the entry
	if (!len) {
		got = 0;
	} else if (!lf->dec) { // stored
		got = src_read(&lf->src, lf->pos, (UBYTE *)buf,
			       len > lf->left ? lf->left : len);
		if (got == 0)
			got = FM_ERR_BADARCHIVE; // archive shorter than it says
		if (got > 0) {
			lf->pos += (ULONG)got;
			lf->left -= (ULONG)got;
		}
	} else if (lf->kind == K_LZ5) {
		got = fm_lz5_run((struct fm_lz5 *)lf->dec, (UBYTE *)buf, len);
	} else if (lf->kind == K_LH1) {
		got = fm_lh1_run((struct fm_lh1 *)lf->dec, (UBYTE *)buf, len);
	} else if (lf->kind == K_LH2) {
		got = fm_lh2_run((struct fm_lh2 *)lf->dec, (UBYTE *)buf, len);
	} else {
		got = fm_lzs_run((struct fm_lzs *)lf->dec, (UBYTE *)buf, len);
	}
	if (got < 0)
		return fail((int)got);
	if (got == 0) {
		// End of the entry: it must be complete and intact, or the
		// copy fails and fm_ops removes the partial file.
		if (lf->out != lf->usize || lf->crc != lf->want_crc)
			return fail(FM_ERR_BADARCHIVE);
		return 0;
	}
	lf->out += (ULONG)got;
	lf->crc = fm_crc16(lf->crc, (const UBYTE *)buf, (ULONG)got);
	return got;
}

static int lha_close(struct fm_file *f) {
	struct lfile *lf = (struct lfile *)f;
	if (f == (struct fm_file *)&ws)
		return ws_close();
	if (lf->dec)
		fm_mem_free(lf->dec, lf->decsize);
	lf->dec = 0;
	src_close(&lf->src);
	fm_mem_free(lf, sizeof(*lf));
	nfiles--;
	return 0;
}

static LONG lha_write(struct fm_file *f, const void *buf, ULONG len) {
	if (f != (struct fm_file *)&ws)
		return fail(FM_ERR_NOTSUP);
	return ws_write(buf, len);
}

static int lha_unlink(const char *path, int force) {
	(void)force;
	return fail(fm_arc_at(&arc_fmt, path, FM_ARC_DEL));
}

static int lha_unlink_tree(const char *path, int force) {
	return fail(fm_arc_at(&arc_fmt, path, force ? FM_ARC_FORCE : FM_ARC_TREE));
}

static int lha_added(const char *path) {
	return fm_arc_at(&arc_fmt, path, FM_ARC_ASK_ADDED) > 0;
}

static int lha_rename(const char *oldpath, const char *newpath) {
	return fail(fm_arc_move(&arc_fmt, oldpath, newpath));
}

static int lha_can_change(const char *path, ULONG bytes) {
	return fail(fm_arc_can_change(&arc_fmt, path, bytes));
}

static int make_dir(const char *path) {
	char note[FM_MAX_COMMENT];
	const char *rel;
	ULONG hlen;
	int r = fm_arc_session(&arc_fmt, path, &rel);

	use_note(note);
	if (r || !*rel)
		return r; // the archive itself: created
	r = fm_arc_find(rel, 0, 0);
	if (r)
		return r < 0 ? r : FM_ERR_EXISTS;
	r = fm_arc_out();
	if (!r)
		r = ws_header(ws.pos, rel, 1, RWED, note, 0, &hlen);
	if (!r)
		r = fm_arc_add(rel, ws.pos, FM_ARC_NEW);
	if (!r) {
		ws.last = ws.pos;
		ws.pos += hlen;
	}
	return r;
}

static int lha_mkdir(const char *path) {
	int r = make_dir(path);
	return r ? fail(r) : 0;
}

// The base header of an entry this command has written, into whdr.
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
	return ws_base(*off);
}

static int lha_set_prot(const char *path, ULONG mask, ULONG setbits,
			ULONG clearbits) {
	ULONG off, old;
	int r = own_header(path, &off);

	if (!r && off != FM_ARC_NONE) {
		old = ((ULONG)whdr[19] ^ 0x0F) & FM_PROT_ALL;
		old = ((old & ~(clearbits & mask)) | (setbits & mask))
		      & FM_PROT_ALL;
		whdr[19] = (UBYTE)((old ^ 0x0F) & 0xFF);
		header_sum(whdr);
		r = fm_arc_put(off, whdr, (ULONG)whdr[0] + 2);
		if (r)
			fm_arc_broken(off, r);
	}
	return r ? fail(r) : 0;
}

static int lha_get_comment(const char *path, char *out) {
	struct fm_entry e;
	int r = 0;

	out[0] = 0;
	if (!fm_comment_recall(path, out)) {
		r = lha_stat(path, &e);
		if (!r)
			fm_comment_recall(path, out); // (none: the root)
	}
	return r;
}

static void lha_next_comment(const char *text) {
	fm_comment_copy(next_note, (const UBYTE *)text, FM_MAX_COMMENT);
}

// The entry's own date in place of the time of packing.
static int lha_set_date(const char *path, const struct fm_entry *e) {
	ULONG off;
	int r = own_header(path, &off);

	if (!r && off != FM_ARC_NONE) {
		wr32(whdr + 15, fm_dos_stamp(e));
		header_sum(whdr);
		r = fm_arc_put(off, whdr, (ULONG)whdr[0] + 2);
		if (r)
			fm_arc_broken(off, r);
	}
	return r ? fail(r) : 0;
}

// Finish what was done to the archive.
static int lha_flush(const char *path, int err, fm_flush_step step, void *ctx) {
	const char *rel;
	int r;

	if (!fm_arc_inside(&arc_fmt, path, &rel))
		return 0;
	if (ws.writing) { // an entry left open: drop it
		fm_lh5w_abort();
		ws.writing = 0;
	}
	r = fm_arc_flush(err, step, ctx);
	return r ? fail(r) : 0;
}

const struct fm_provider_ops fm_lha_ops = {
	.name = "lha",
	// Shown, not editable: protection bits come from the archive's Amiga
	// metadata.
	.attributes = FM_ATTR_SIZE | FM_ATTR_DATE | FM_ATTR_PROT,
	.prot_bits = 0,
	.archive_ext = ".lha", // .lzh is read too: create proposes .lha only
	.claims = lha_claims,
	.error = lha_error,
	.opendir = lha_opendir,
	.readdir = lha_readdir,
	.closedir = lha_closedir,
	.stat = lha_stat,
	.open = lha_open,
	.read = lha_read,
	.write = lha_write,
	.close = lha_close,
	.seek = 0,
	.unlink = lha_unlink,
	.rename = lha_rename,
	.mkdir = lha_mkdir,
	.set_prot = lha_set_prot,
	.set_date = lha_set_date,
	.get_comment = lha_get_comment,
	.next_comment = lha_next_comment,
	.volinfo = 0,
	.flush = lha_flush,
	.unlink_tree = lha_unlink_tree,
	.added = lha_added,
	.can_change = lha_can_change,
};
