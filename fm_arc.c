// fm_arc - see fm_arc.h.
#include "support/gcc8_c_support.h"
#include "fm_arc.h"
#include "fm_str.h"
#include "fm_sys.h"

struct fm_arc fm_arc;
#define ws fm_arc

// A renamed entry, or drawer with everything in it. In the order they were
// made: a later one may rename the result of an earlier one.
struct fm_arc_ren {
	struct fm_arc_ren *next, *prev;
	UWORD size, flen; // of this piece of memory; of from
	UBYTE dir;
	char s[1];        // from, NUL, to, NUL
};

static struct fm_arc_info tmp_info; // of the record just looked at
static struct fm_arc_info it;       // of the one a command is about

// ---- names -------------------------------------------------------------------

int fm_arc_len(const char *rel) {
	int n = (int)strlen(rel);
	while (n > 0 && rel[n - 1] == '/')
		n--;
	return n;
}

int fm_arc_prefix_ci(const char *s, const char *p, int n) {
	int i;
	for (i = 0; i < n; i++)
		if (fm_lower((UBYTE)s[i]) != fm_lower((UBYTE)p[i]))
			return 0;
	return 1;
}

int fm_arc_same_ci(const char *a, const char *b) {
	int n = (int)strlen(a);
	return n == (int)strlen(b) && fm_arc_prefix_ci(a, b, n);
}

ULONG fm_arc_hash(const char *s, int n) {
	ULONG h = 2166136261UL; // FNV-1a
	int i;
	for (i = 0; i < n; i++)
		h = (h ^ (ULONG)fm_lower((UBYTE)s[i])) * 16777619UL;
	return h;
}

static int same(const char *a, const char *b, int n) {
	int i;
	for (i = 0; i < n; i++)
		if (a[i] != b[i])
			return 0;
	return 1;
}

// Length of the drawer part of a name of n characters.
static int parent_len(const char *s, int n) {
	while (n > 0 && s[n - 1] != '/')
		n--;
	return n ? n - 1 : 0;
}

// ---- the index -----------------------------------------------------------------

struct fm_arc_rec *fm_arc_each(struct fm_arc_blk **b, UWORD *i) {
	while (*b && *i >= (*b)->n) {
		*b = (*b)->next;
		*i = 0;
	}
	return *b ? &(*b)->r[(*i)++] : 0;
}

static int add(ULONG hash, ULONG parent, ULONG at, UWORD flags) {
	struct fm_arc_rec *r;
	if (!ws.tail || ws.tail->n == FM_ARC_BLOCK) {
		struct fm_arc_blk *b = fm_mem_alloc(sizeof(*b));
		if (!b)
			return FM_ERR_NOMEM;
		b->next = 0;
		b->n = 0;
		if (ws.tail)
			ws.tail->next = b;
		else
			ws.first = b;
		ws.tail = b;
	}
	r = &ws.tail->r[ws.tail->n++];
	r->hash = hash;
	r->parent = parent;
	r->at = at;
	r->flags = flags;
	return 0;
}

// The drawer of the entry added last: its drawers are in the index.
static ULONG last_dir;

int fm_arc_add(const char *name, ULONG at, UWORD flags) {
	int n = fm_arc_len(name), p = parent_len(name, n), r;
	ULONG h = fm_arc_hash(name, p);

	if (!ws.first)
		last_dir = fm_arc_hash("", 0);
	r = add(fm_arc_hash(name, n), h, at, flags);
	if (flags & FM_ARC_NEW) {
		struct fm_arc_blk *b = ws.first;
		struct fm_arc_rec *k;
		UWORD i = 0;
		ws.nnew++;
		while (ws.mode == FM_ARC_REWRITE && (k = fm_arc_each(&b, &i)) != 0)
			k->flags &= (UWORD)~FM_ARC_WAS; // that is final now
	} else
		ws.nold++;
	if (flags & FM_ARC_HID)
		return r;
	if (h == last_dir)
		return r; // its drawers are known: most entries end here
	last_dir = h;
	while (!r && p > 0) { // the drawers above it, unless known
		struct fm_arc_blk *b = ws.first;
		struct fm_arc_rec *k;
		UWORD i = 0;
		int up = parent_len(name, p);
		while ((k = fm_arc_each(&b, &i)) != 0)
			if (k->hash == h && (k->flags & FM_ARC_SUB)
			    && !(k->flags & FM_ARC_GONE))
				break;
		if (k)
			break;
		{
			ULONG hu = fm_arc_hash(name, up);
			r = add(h, hu, at, (UWORD)(flags | FM_ARC_SUB));
			h = hu;
			p = up;
		}
	}
	return r;
}

// What rec is: for a drawer that is only part of a path, the drawer.
static int rec_info(const struct fm_arc_rec *rec, struct fm_arc_info *i) {
	int r = ws.fmt->info(rec, i), n;
	if (r < 0)
		return r;
	if (rec->flags & FM_ARC_SUB) {
		for (n = (int)strlen(i->name); n > 0;) {
			n = parent_len(i->name, n);
			if (fm_arc_hash(i->name, n) == rec->hash)
				break;
		}
		i->name[n] = 0;
		i->dir = 1;
		i->csize = 0;
	}
	return 0;
}

// name is dir (n characters) or below it. 2 = with the same case.
static int under(const char *name, const char *dir, int n) {
	int i;
	for (i = 0; i < n; i++)
		if (!name[i] || fm_lower((UBYTE)name[i]) != fm_lower((UBYTE)dir[i]))
			return 0;
	if (name[n] && name[n] != '/')
		return 0;
	return same(name, dir, n) ? 2 : 1;
}

// In name, put to (its new beginning) in place of the first n characters.
static int swap_start(char *name, int n, const char *to) {
	int l = (int)strlen(name) + 1 - n, t = (int)strlen(to), i;
	if (t + l > FM_MAX_PATH)
		return FM_ERR_LONG;
	if (t <= n)
		for (i = 0; i < l; i++)
			name[t + i] = name[n + i];
	else
		for (i = l - 1; i >= 0; i--)
			name[t + i] = name[n + i];
	for (i = 0; i < t; i++)
		name[i] = to[i];
	return 1;
}

int fm_arc_newname(char *name) {
	const struct fm_arc_ren *k;
	int did = 0, r;
	for (k = ws.rens; k; k = k->next) {
		int u = under(name, k->s, k->flen);
		// A drawer in all of its spellings; a file in its own.
		if (!u || (!k->dir && (u != 2 || name[k->flen])))
			continue;
		r = swap_start(name, k->flen, k->s + k->flen + 1);
		if (r < 0)
			return r;
		did = 1;
	}
	if (did && name[strlen(name) - 1] == FM_NAME_CUT)
		return FM_ERR_LONG; // not all of the old one is known
	return did;
}

int fm_arc_find(const char *rel, struct fm_arc_rec **rec, struct fm_arc_info *i) {
	static char old[FM_MAX_PATH]; // its name in the old archive
	const struct fm_arc_ren *k;
	struct fm_arc_blk *b = ws.first;
	struct fm_arc_rec *r, *best = 0;
	int n = fm_arc_len(rel), rank = 0, e;
	ULONG h = fm_arc_hash(rel, n), oh;
	UWORD x = 0;

	if (n >= FM_MAX_PATH)
		return FM_ERR_LONG;
	memcpy(old, rel, (unsigned long)n);
	old[n] = 0;
	for (k = ws.newest; k; k = k->prev) {
		const char *to = k->s + k->flen + 1;
		int t = (int)strlen(to);
		if (under(old, to, t) && (k->dir || !old[t])
		    && swap_start(old, t, k->s) < 0)
			return FM_ERR_LONG;
	}
	oh = fm_arc_hash(old, (int)strlen(old));
	while (rank < 4 && (r = fm_arc_each(&b, &x)) != 0) {
		int neu = r->flags & FM_ARC_NEW, q;
		if ((r->flags & (FM_ARC_GONE | FM_ARC_HID))
		    || r->hash != (neu ? h : oh))
			continue;
		e = rec_info(r, &tmp_info);
		if (!e && !neu)
			e = fm_arc_newname(tmp_info.name);
		if (e < 0)
			return e;
		if (strlen(tmp_info.name) != (unsigned long)n
		    || !fm_arc_prefix_ci(tmp_info.name, rel, n))
			continue;
		// Best: its own entry, spelled the same.
		q = (same(tmp_info.name, rel, n) ? 3 : 1)
		    + !(r->flags & FM_ARC_SUB);
		if (q > rank) {
			rank = q;
			best = r;
		}
	}
	if (rec)
		*rec = best;
	if (!best)
		return 0;
	e = rec_info(best, &tmp_info);
	if (e < 0)
		return e;
	if (i)
		*i = tmp_info;
	return tmp_info.dir ? 2 : 1;
}

// ---- the file being written --------------------------------------------------------

static int seek_to(ULONG off) {
	if (off != ws.fpos) {
		int r = ws.u->seek(ws.f, off);
		if (r)
			return r;
		ws.fpos = off;
	}
	return 0;
}

static int put(ULONG off, const UBYTE *buf, ULONG n) {
	LONG w;
	int r;
	if (!n)
		return 0;
	r = seek_to(off);
	if (r)
		return r;
	w = ws.u->write(ws.f, buf, n);
	if (w != (LONG)n) {
		// A full disk may have taken a part of it: how long is the
		// file now? Seek() does not go beyond its end.
		ULONG lo = ws.high, hi = off + n, mid;
		while (lo < hi) {
			mid = lo + (hi - lo + 1) / 2;
			if (ws.u->seek(ws.f, mid))
				hi = mid - 1;
			else
				lo = mid;
		}
		ws.high = lo;
		ws.fpos = FM_ARC_NONE;
		return w < 0 ? (int)w : FM_ERR_FULL;
	}
	ws.fpos += n;
	if (ws.fpos > ws.high)
		ws.high = ws.fpos;
	return 0;
}

int fm_arc_put(ULONG off, const UBYTE *buf, ULONG n) {
	ULONG k = ws.hold_at - off;
	static const UBYTE zero = 0;
	int r;
	if (ws.hold_at == FM_ARC_NONE || k >= n)
		return put(off, buf, n);
	ws.hold = buf[k];
	r = put(off, buf, k);
	if (!r)
		r = put(off + k, &zero, 1);
	return r ? r : put(off + k + 1, buf + k + 1, n - k - 1);
}

int fm_arc_get(ULONG off, UBYTE *buf, ULONG n) {
	LONG got;
	int r = seek_to(off);
	if (r)
		return r;
	got = ws.u->read(ws.f, buf, n);
	if (got < 0) {
		ws.fpos = FM_ARC_NONE;
		return (int)got;
	}
	ws.fpos += (ULONG)got;
	if (ws.hold_at != FM_ARC_NONE && ws.hold_at - off < (ULONG)got)
		buf[ws.hold_at - off] = ws.hold;
	return got == (LONG)n ? 0 : FM_ERR_BADARCHIVE;
}

static int need_buf(void) {
	ULONG n;
	// Large: on a floppy the heads move between two files for each one.
	for (n = 32768; !ws.buf && n >= 1024; n >>= 1)
		if ((ws.buf = fm_mem_alloc(n)) != 0)
			ws.bufsize = n;
	return ws.buf ? 0 : FM_ERR_NOMEM;
}

static void free_buf(void) {
	if (ws.buf)
		fm_mem_free(ws.buf, ws.bufsize);
	ws.buf = 0;
	ws.buffed = 0;
}

int fm_arc_copy(ULONG off, ULONG n) {
	int r = need_buf();
	while (!r && n) {
		LONG got = ws.fmt->oread(off, ws.buf, n < ws.bufsize ? n : ws.bufsize);
		if (got <= 0)
			return got ? (int)got : FM_ERR_BADARCHIVE;
		r = fm_arc_put(ws.pos, ws.buf, (ULONG)got);
		if (r)
			break;
		ws.pos += (ULONG)got;
		off += (ULONG)got;
		n -= (ULONG)got;
		ws.done += (ULONG)got;
		if (ws.step && ws.step(ws.ctx, ws.done, ws.old_size - ws.gone))
			r = FM_ERR_CANCEL;
	}
	return r;
}

int fm_arc_emit(const UBYTE *buf, ULONG n) {
	int r = need_buf();
	if (!r && (!n || ws.buffed + n > ws.bufsize)) {
		r = fm_arc_put(ws.pos, ws.buf, ws.buffed);
		ws.pos += ws.buffed;
		ws.buffed = 0;
	}
	if (!r && n) {
		memcpy(ws.buf + ws.buffed, buf, n);
		ws.buffed += n;
	}
	return r;
}

// ---- the session ---------------------------------------------------------------

ULONG fm_arc_need_kb; // see FM_ERR_ROOM

int fm_arc_room(const struct fm_provider_ops *u, const char *arch, ULONG bytes) {
	ULONG free_kb, total_kb, need = (bytes >> 10) + (bytes >> 16) + 4;
	if (!u->volinfo || u->volinfo(arch, &free_kb, &total_kb))
		return 0; // unknown: it will show
	if (free_kb >= need)
		return 0;
	fm_arc_need_kb = need;
	return FM_ERR_ROOM;
}

int fm_arc_active(const struct fm_arc_fmt *fmt, const char *arch) {
	return ws.mode && ws.fmt == fmt && fm_arc_same_ci(ws.arch, arch);
}

int fm_arc_writing(const struct fm_arc_fmt *fmt, const char *arch) {
	return (ws.mode == FM_ARC_CREATE || ws.mode == FM_ARC_APPEND)
	       && fm_arc_active(fmt, arch);
}

static int close_file(void) {
	int r = 0;
	if (ws.f)
		r = ws.u->close(ws.f);
	ws.f = 0;
	return r;
}

// Forget everything but the archive's name.
static void end(void) {
	close_file();
	if (ws.mode && ws.mode != FM_ARC_CREATE)
		ws.fmt->unscan();
	if (ws.packing)
		ws.fmt->unpack();
	ws.packing = ws.writing = ws.replace = 0;
	free_buf();
	while (ws.first) {
		struct fm_arc_blk *b = ws.first;
		ws.first = b->next;
		fm_mem_free(b, sizeof(*b));
	}
	ws.tail = 0;
	while (ws.rens) {
		struct fm_arc_ren *k = ws.rens;
		ws.rens = k->next;
		fm_mem_free(k, k->size);
	}
	ws.newest = 0;
	if (ws.tmp)
		fm_mem_free(ws.tmp, 2 * FM_MAX_PATH);
	ws.tmp = 0;
	ws.mode = FM_ARC_OFF;
}

int fm_arc_pack(void) {
	int r = ws.packing ? 0 : ws.fmt->pack();
	if (!r)
		ws.packing = 1;
	return r;
}

static int open_file(const char *path, ULONG how) {
	ws.f = ws.u->open(path, how);
	ws.fpos = 0;
	return ws.f ? 0 : ws.u->error ? ws.u->error() : FM_ERR_IO;
}

int fm_arc_begin(const struct fm_arc_fmt *fmt, const char *arch) {
	static struct fm_entry e; // (the stack is small)
	int r, i;

	if (fm_arc_active(fmt, arch))
		return 0;
	if (ws.mode == FM_ARC_KEEP)
		end(); // that one was only looked at
	if (ws.mode)
		return FM_ERR_INUSE;
	ws.u = fm_provider_for_path(arch);
	if (!ws.u || ws.u == fmt->ops || !ws.u->seek)
		return FM_ERR_NOTSUP; // archives inside archives
	r = ws.u->stat(arch, &e);
	if (r && r != FM_ERR_NOTFOUND)
		return r;
	ws.fmt = fmt;
	for (i = 0; (ws.arch[i] = arch[i]) != 0; i++)
		;
	ws.pos = ws.high = ws.nold = ws.nnew = ws.gone = ws.done = 0;
	ws.last = ws.hold_at = ws.added = FM_ARC_NONE;
	ws.failed = ws.lost = 0;
	ws.step = 0;
	if (r) {
		ws.mode = FM_ARC_CREATE;
		r = fm_arc_pack(); // before there is an archive to leave behind
		if (!r)
			r = open_file(arch, FM_OPEN_WRITE);
	} else if (e.is_dir || e.size > 0x7FFFFFFFUL) {
		return FM_ERR_NOTSUP;
	} else {
		ws.old_size = e.size;
		ws.old_date = fm_dos_stamp(&e);
		ws.old_prot = e.prot;
		ws.mode = FM_ARC_KEEP;
		r = fmt->scan();
	}
	if (r)
		end();
	fm_sys_now(&e);
	ws.dostime = fm_dos_stamp(&e);
	return r;
}

int fm_arc_look(const struct fm_arc_fmt *fmt, const char *arch) {
	if (fm_arc_active(fmt, arch))
		return 1;
	if (ws.mode > FM_ARC_KEEP)
		return 0;
	{ // (it must be there: begin() would create it)
		static struct fm_entry e;
		const struct fm_provider_ops *u = fm_provider_for_path(arch);
		if (!u || u == fmt->ops || u->stat(arch, &e))
			return 0;
	}
	return fm_arc_begin(fmt, arch) == 0;
}

void fm_arc_let_go(void) {
	if (ws.mode == FM_ARC_KEEP)
		end();
}

// A free name beside the archive, the k-th one, into out.
static int temp_name(char *out, int k) {
	static struct fm_entry e;
	int cut = (int)strlen(ws.arch), i;
	while (cut > 0 && ws.arch[cut - 1] != '/' && ws.arch[cut - 1] != ':')
		cut--;
	if (cut + 17 > FM_MAX_PATH)
		return FM_ERR_LONG;
	memcpy(out, ws.arch, (unsigned long)cut);
	memcpy(out + cut, "FileManager.tmp0", 17);
	for (i = 0; i < 10; i++) {
		out[cut + 15] = (char)('0' + i);
		if (ws.u->stat(out, &e) != 0 && k-- == 0)
			return 0;
	}
	return FM_ERR_EXISTS;
}

// Can the disk be written to? (Asked first: later it would be AmigaDOS that
// asks the user.)
static int writable(void) {
	int r = open_file(ws.arch, FM_OPEN_CHANGE);
	close_file();
	return r;
}

int fm_arc_out(void) {
	int r;
	if (ws.f)
		return 0;
	if (ws.mode == FM_ARC_KEEP) {
		if (!(ws.old_prot & FM_PROT_WRITE))
			return FM_ERR_PROT;
		r = open_file(ws.arch, FM_OPEN_CHANGE);
		if (r)
			return r;
		ws.high = ws.old_size;
		ws.mode = FM_ARC_APPEND;
		r = ws.fmt->extend();
		free_buf(); // the packer may need it
		ws.done = 0;
		if (r) { // nothing was added, and there is nothing to finish
			close_file();
			ws.mode = FM_ARC_KEEP;
		}
		return r;
	}
	r = fm_arc_room(ws.u, ws.arch, ws.old_size - ws.gone);
	if (!r)
		r = writable();
	if (r)
		return r;
	if (!ws.tmp && !(ws.tmp = fm_mem_alloc(2 * FM_MAX_PATH)))
		return FM_ERR_NOMEM;
	r = temp_name(ws.tmp, 0);
	if (!r)
		r = open_file(ws.tmp, FM_OPEN_WRITE);
	ws.pos = ws.high = 0;
	return r;
}

// The archive's own protection bits forbid to replace it.
static int locked(void) {
	return (ws.old_prot & (FM_PROT_DELETE | FM_PROT_WRITE))
	       != (FM_PROT_DELETE | FM_PROT_WRITE);
}

int fm_arc_rewrite(void) {
	int r = 0;
	if (ws.mode == FM_ARC_REWRITE)
		return 0;
	if (ws.mode == FM_ARC_CREATE)
		return FM_ERR_NOTSUP;
	if (locked())
		return FM_ERR_PROT;
	if (ws.mode == FM_ARC_APPEND) { // finish that first
		ULONG added;
		r = ws.fmt->finish();
		added = ws.added;
		if (!r)
			r = close_file();
		if (!r)
			r = ws.lost;
		end();
		if (!r)
			r = fm_arc_begin(ws.fmt, ws.arch);
		ws.added = added;
	}
	if (!r)
		ws.mode = FM_ARC_REWRITE;
	return r;
}

// ---- changes ---------------------------------------------------------------------

// Take back the new entries from offset at on.
static void cut_to(ULONG at) {
	struct fm_arc_blk *b = ws.first;
	struct fm_arc_rec *r;
	UWORD i = 0;

	ws.pos = at;
	ws.last = FM_ARC_NONE;
	last_dir = fm_arc_hash("", 0);
	while ((r = fm_arc_each(&b, &i)) != 0) {
		if (r->flags & FM_ARC_WAS)
			r->flags &= (UWORD)~(FM_ARC_WAS | FM_ARC_GONE);
		if (!(r->flags & FM_ARC_NEW) || (r->flags & FM_ARC_GONE))
			continue;
		if (r->at >= at) {
			r->flags |= FM_ARC_GONE; // with the drawers it implied
			if (!(r->flags & FM_ARC_SUB))
				ws.nnew--;
		} else {
			ws.last = r->at;
		}
	}
}

void fm_arc_cut(void) {
	if (ws.last != FM_ARC_NONE)
		cut_to(ws.last);
}

int fm_arc_broken(ULONG at, int err) {
	cut_to(at);
	ws.lost = err;
	return err;
}

// Mark all old entries with exactly this name, as the old archive has it.
static void mark(const char *name, UWORD flag, ULONG parent) {
	struct fm_arc_blk *b = ws.first;
	int n = (int)strlen(name);
	ULONG h = fm_arc_hash(name, n);
	struct fm_arc_rec *r;
	UWORD i = 0;

	while ((r = fm_arc_each(&b, &i)) != 0) {
		if (r->hash != h || (r->flags & (FM_ARC_NEW | FM_ARC_GONE))
		    || rec_info(r, &tmp_info) < 0
		    || !same(tmp_info.name, name, n + 1))
			continue;
		r->flags |= flag;
		if (flag & FM_ARC_GONE)
			ws.gone += tmp_info.csize;
		else
			r->parent = parent;
	}
}

// Anything in the drawer rel?
static int occupied(const char *rel, int n) {
	struct fm_arc_blk *b = ws.first;
	ULONG h = fm_arc_hash(rel, n);
	struct fm_arc_rec *r;
	UWORD i = 0;
	while ((r = fm_arc_each(&b, &i)) != 0)
		if (r->parent == h && !(r->flags & (FM_ARC_GONE | FM_ARC_HID)))
			return 1;
	return 0;
}

int fm_arc_unlink(const char *rel) {
	struct fm_arc_rec *rec;
	int r = fm_arc_find(rel, &rec, &it);

	if (r <= 0)
		return r ? r : FM_ERR_NOTFOUND;
	if (r == 2 && occupied(rel, fm_arc_len(rel)))
		return FM_ERR_NOTEMPTY;
	if (rec->flags & FM_ARC_NEW) { // (a cancelled or failed copy)
		if (rec->at != ws.last || ws.writing)
			return FM_ERR_NOTSUP;
		fm_arc_cut();
		return 0;
	}
	r = fm_arc_rewrite();
	if (!r)
		mark(it.name, FM_ARC_GONE, 0);
	return r;
}

int fm_arc_unlink_tree(const char *rel, int force) {
	struct fm_arc_blk *b;
	struct fm_arc_rec *r;
	int n = fm_arc_len(rel), e = fm_arc_find(rel, 0, &it), file = e == 1;
	UWORD i = 0;

	if (e <= 0)
		return e ? e : FM_ERR_NOTFOUND;
	e = fm_arc_rewrite();
	if (e)
		return e;
	if (file) {
		if (!force && !(it.prot & FM_PROT_DELETE))
			return FM_ERR_PROT;
		mark(it.name, FM_ARC_GONE, 0);
		return 0;
	}
	// One pass over the names; the marks count only if nothing in there
	// is protected.
	for (b = ws.first; e >= 0 && (r = fm_arc_each(&b, &i)) != 0;) {
		if (r->flags & (FM_ARC_GONE | FM_ARC_NEW))
			continue;
		e = rec_info(r, &tmp_info);
		if (!e)
			e = fm_arc_newname(tmp_info.name);
		if (e < 0 || !under(tmp_info.name, rel, n))
			continue;
		if (!force && !(r->flags & (FM_ARC_HID | FM_ARC_SUB))
		    && !(tmp_info.prot & FM_PROT_DELETE))
			e = FM_ERR_PROT;
		r->flags |= FM_ARC_TAG;
	}
	for (b = ws.first, i = 0; (r = fm_arc_each(&b, &i)) != 0;) {
		if (!(r->flags & FM_ARC_TAG))
			continue;
		r->flags &= (UWORD)~FM_ARC_TAG;
		if (e >= 0)
			r->flags |= FM_ARC_GONE;
	}
	return e < 0 ? e : 0;
}

int fm_arc_rename(const char *rel, const char *to) {
	struct fm_arc_rec *rec;
	struct fm_arc_ren *k;
	int n = fm_arc_len(rel), t = fm_arc_len(to), r, size;
	int dir = fm_arc_find(rel, &rec, &it);

	if (dir <= 0)
		return dir ? dir : FM_ERR_NOTFOUND;
	if (!n || !t || (rec->flags & FM_ARC_NEW))
		return FM_ERR_NOTSUP;
	if (t == n && same(rel, to, n))
		return 0;
	if (!(t == n && fm_arc_prefix_ci(rel, to, n))) { // (not only its case)
		r = fm_arc_find(to, 0, 0);
		if (r)
			return r < 0 ? r : FM_ERR_EXISTS;
	}
	if (dir == 2 && t > n && under(to, rel, n))
		return FM_ERR_NOTSUP; // a drawer into itself
	r = fm_arc_rewrite();
	if (r)
		return r;
	mark(it.name, FM_ARC_MOVED, fm_arc_hash(to, parent_len(to, t)));
	r = fm_arc_newname(it.name); // what the renames so far made of it
	if (r < 0)
		return r;
	n = (int)strlen(it.name);
	size = (int)sizeof(*k) + n + t + 1;
	k = fm_mem_alloc((ULONG)size);
	if (!k)
		return FM_ERR_NOMEM;
	k->size = (UWORD)size;
	k->flen = (UWORD)n;
	k->dir = dir == 2;
	memcpy(k->s, it.name, (unsigned long)n + 1);
	memcpy(k->s + n + 1, to, (unsigned long)t);
	k->s[n + 1 + t] = 0;
	k->next = 0;
	k->prev = ws.newest;
	if (ws.newest)
		ws.newest->next = k;
	else
		ws.rens = k;
	ws.newest = k;
	return 0;
}

int fm_arc_added(const char *rel) {
	struct fm_arc_rec *rec;
	if (fm_arc_find(rel, &rec, 0) <= 0)
		return 0;
	return (rec->flags & FM_ARC_NEW) || rec->at >= ws.added;
}

int fm_arc_replaced(void) {
	struct fm_arc_rec *r, *neu = 0;
	struct fm_arc_blk *b = ws.first;
	UWORD i = 0;
	int e;

	while ((r = fm_arc_each(&b, &i)) != 0)
		if ((r->flags & (FM_ARC_NEW | FM_ARC_SUB | FM_ARC_GONE)) == FM_ARC_NEW
		    && r->at == ws.last)
			neu = r;
	if (!neu)
		return FM_ERR_IO;
	e = rec_info(neu, &it);
	if (e < 0)
		return e;
	neu->flags |= FM_ARC_GONE; // to find the one behind it
	e = fm_arc_find(it.name, 0, &it);
	neu->flags &= (UWORD)~FM_ARC_GONE;
	for (b = ws.first, i = 0; (r = fm_arc_each(&b, &i)) != 0;)
		r->flags &= (UWORD)~FM_ARC_WAS;
	if (e == 1)
		mark(it.name, FM_ARC_GONE | FM_ARC_WAS, 0);
	return e == 2 ? FM_ERR_EXISTS : e < 0 ? e : 0;
}

// ---- by path ----------------------------------------------------------------------

static char the_arch[FM_MAX_PATH]; // of the path an operation was given

int fm_arc_inside(const struct fm_arc_fmt *fmt, const char *path,
		  const char **rel) {
	return fmt->split(path, the_arch, rel) && fm_arc_active(fmt, the_arch);
}

int fm_arc_session(const struct fm_arc_fmt *fmt, const char *path,
		   const char **rel) {
	int r;
	if (!fmt->split(path, the_arch, rel))
		return FM_ERR_NOTSUP;
	r = fm_arc_begin(fmt, the_arch);
	return r ? r : ws.writing ? FM_ERR_INUSE : 0;
}

int fm_arc_at(const struct fm_arc_fmt *fmt, const char *path, int what) {
	const char *rel;
	int r = fm_arc_session(fmt, path, &rel);
	if (r)
		return r;
	if (!*rel)
		return FM_ERR_NOTSUP;
	return what == FM_ARC_DEL ? fm_arc_unlink(rel)
	       : what == FM_ARC_ASK_ADDED ? fm_arc_added(rel)
	       : fm_arc_unlink_tree(rel, what == FM_ARC_FORCE);
}

int fm_arc_move(const struct fm_arc_fmt *fmt, const char *from, const char *to) {
	const char *a, *b;
	int r = fm_arc_session(fmt, from, &a);
	return r ? r : fm_arc_inside(fmt, to, &b) ? fm_arc_rename(a, b)
						  : FM_ERR_XDEV;
}

int fm_arc_can_change(const struct fm_arc_fmt *fmt, const char *path,
		      ULONG bytes) {
	const char *rel;
	int r = fm_arc_session(fmt, path, &rel);
	if (r)
		return r;
	r = ws.mode == FM_ARC_CREATE ? FM_ERR_NOTSUP
	    : locked() ? FM_ERR_PROT
	    : fm_arc_room(ws.u, ws.arch, ws.old_size + bytes);
	return r ? r : ws.f ? 0 : writable();
}

// ---- the end -----------------------------------------------------------------------

// A drawer that existed only because of what was in it stays when the last
// of that has gone: as on a disk.
static int keep_drawers(void) {
	char *const rel = it.name;
	ULONG seen = FM_ARC_NONE;
	struct fm_arc_blk *b = ws.first;
	struct fm_arc_rec *r, *s;
	UWORD i = 0;
	int e, n;

	while ((r = fm_arc_each(&b, &i)) != 0) {
		if (!(r->flags & (FM_ARC_GONE | FM_ARC_MOVED))
		    || (r->flags & (FM_ARC_NEW | FM_ARC_HID | FM_ARC_SUB)))
			continue;
		e = rec_info(r, &it);
		if (e < 0)
			return e;
		n = parent_len(rel, (int)strlen(rel));
		if (fm_arc_hash(rel, n) == seen)
			continue; // as for the entry before
		seen = fm_arc_hash(rel, n);
		for (; n > 0; n = parent_len(rel, n)) {
			struct fm_arc_blk *q = ws.first;
			ULONG h = fm_arc_hash(rel, n);
			UWORD j = 0;
			int went = 0;
			rel[n] = 0;
			// Deleted itself, or renamed? Then it is not missed,
			// but the one above it may be.
			while ((s = fm_arc_each(&q, &j)) != 0)
				if (s->hash == h && !(s->flags & FM_ARC_NEW)
				    && (s->flags & (FM_ARC_GONE | FM_ARC_MOVED)))
					went = 1;
			if (went)
				continue;
			if (occupied(rel, n))
				break;
			for (q = ws.first, j = 0; (s = fm_arc_each(&q, &j)) != 0;)
				if (s->hash == h && (s->flags & FM_ARC_SUB))
					s->flags |= FM_ARC_GONE;
			e = fm_arc_find(rel, 0, 0);
			if (e < 0)
				return e;
			if (!e && !(e = fm_arc_out()))
				e = ws.fmt->mkdir(rel);
			if (e < 0)
				return e;
			break;
		}
	}
	return 0;
}

// The finished new file takes the old one's place. Whatever fails, one of
// them has the archive's name afterwards, or both are there.
static int take_place(void) {
	static struct fm_entry e;
	static char note[FM_MAX_COMMENT];
	char *aside = ws.tmp + FM_MAX_PATH;
	int r = ws.u->stat(ws.arch, &e);

	if (r)
		return r;
	if (e.size != ws.old_size || fm_dos_stamp(&e) != ws.old_date)
		return FM_ERR_INUSE; // changed by someone else
	note[0] = 0;
	if (ws.u->get_comment && ws.u->get_comment(ws.arch, note))
		note[0] = 0;
	r = temp_name(aside, 0);
	if (r)
		return r;
	r = ws.u->rename(ws.arch, aside);
	if (r)
		return r;
	r = ws.u->rename(ws.tmp, ws.arch);
	if (r) {
		ws.u->rename(aside, ws.arch);
		return r;
	}
	r = ws.u->unlink(aside, 1);
	if (r) { // open somewhere else
		if (!ws.u->rename(ws.arch, ws.tmp))
			ws.u->rename(aside, ws.arch);
		return r;
	}
	if (note[0] && ws.u->set_comment)
		ws.u->set_comment(ws.arch, note);
	ws.u->set_prot(ws.arch, ~0UL, ws.old_prot, ~ws.old_prot);
	return 0;
}

int fm_arc_flush(int err, fm_flush_step step, void *ctx) {
	int r = 0, made = 0;

	ws.step = step;
	ws.ctx = ctx;
	switch (ws.mode) {
	case FM_ARC_CREATE:
	case FM_ARC_APPEND:
		ws.step = 0;
		r = ws.fmt->finish();
		break;
	case FM_ARC_REWRITE:
		if (ws.packing) // the memory is better used for copying
			ws.fmt->unpack();
		ws.packing = 0;
		r = err;
		made = ws.f != 0;
		if (!r)
			r = ws.lost;
		if (!r)
			r = keep_drawers();
		if (!r)
			r = fm_arc_out();
		made |= ws.f != 0;
		if (!r)
			r = ws.fmt->finish();
		break;
	}
	{
		int c = close_file();
		if (!r)
			r = c ? c : ws.lost;
	}
	if (ws.mode == FM_ARC_REWRITE) {
		ULONG n = 0;
		struct fm_arc_blk *b = ws.first;
		struct fm_arc_rec *k;
		UWORD i = 0;
		while ((k = fm_arc_each(&b, &i)) != 0)
			if (!(k->flags & (FM_ARC_SUB | FM_ARC_GONE)))
				n++;
		ws.fmt->unscan(); // the old file must be free
		if (!r)
			r = ws.fmt->check(ws.tmp, n);
		if (!r)
			r = take_place();
		if (r && made)
			ws.u->unlink(ws.tmp, 1);
	}
	end();
	return r;
}
