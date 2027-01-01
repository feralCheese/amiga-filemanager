// fm_src - reading an archive file. See fm_src.h.
#include "support/gcc8_c_support.h"
#include "fm_src.h"
#include "fm_arc.h"
#include "fm_sys.h"

static struct fm_src_file *files; // the open ones

// In use at a time: a listing, an entry, and the archive being changed, old
// and new.
#define WINDOWS 4
static struct fm_src_win wins[WINDOWS];
static ULONG now;

// The window of s if off is in it.
static struct fm_src_win *at(struct fm_src *s, ULONG off) {
	struct fm_src_win *w = s->w;
	if (!w || w->owner != s || off < w->base || off >= w->base + w->len)
		return 0;
	w->used = ++now;
	return w;
}

void fm_src_forget(struct fm_src *s) {
	if (s->w && s->w->owner == s)
		s->w->owner = 0;
	s->w = 0;
}

static int open_file(struct fm_src_file *h, const char *arch,
		     const struct fm_provider_ops *self) {
	struct fm_entry e;
	int r;

	h->u = fm_provider_for_path(arch);
	if (!h->u || h->u == self || !h->u->seek)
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
	h->size = e.size;
	h->fpos = 0;
	h->refs = 0;
	return 0;
}

int fm_src_open(struct fm_src *s, const char *arch,
		const struct fm_provider_ops *self) {
	struct fm_src_file *h;

	s->h = 0;
	s->w = 0;
	for (h = files; h && !fm_arc_same_ci(h->arch, arch); h = h->next)
		;
	if (!h) {
		int r;
		h = fm_mem_alloc(sizeof(*h));
		if (!h)
			return FM_ERR_NOMEM;
		r = open_file(h, arch, self);
		if (r) {
			fm_mem_free(h, sizeof(*h));
			return r;
		}
		h->next = files;
		files = h;
	}
	h->refs++;
	s->h = h;
	s->size = h->size;
	return 0;
}

void fm_src_close(struct fm_src *s) {
	struct fm_src_file *h = s->h;
	struct fm_src_file **p = &files;
	fm_src_forget(s);
	s->h = 0;
	if (!h || --h->refs)
		return;
	h->u->close(h->f);
	while (*p != h)
		p = &(*p)->next;
	*p = h->next;
	fm_mem_free(h, sizeof(*h));
}

static int src_at(struct fm_src *s, ULONG off) {
	struct fm_src_file *h = s->h;
	if (off != h->fpos) {
		int r = h->u->seek(h->f, off);
		if (r)
			return r;
		h->fpos = off;
	}
	return 0;
}

int fm_src_fill(struct fm_src *s, ULONG off) {
	struct fm_src_win *w = s->w;
	ULONG want;
	LONG n;
	int r, i;

	if (off >= s->size)
		return FM_ERR_BADARCHIVE;
	want = s->size - off;
	if (want > FM_SRC_BUF)
		want = FM_SRC_BUF;
	r = src_at(s, off);
	if (r)
		return r;
	if (!w || w->owner != s) {
		w = wins;
		for (i = 1; i < WINDOWS; i++)
			if (!wins[i].owner || (w->owner && wins[i].used < w->used))
				w = &wins[i];
		w->owner = s;
		s->w = w;
	}
	w->used = ++now;
	w->len = 0;
	n = s->h->u->read(s->h->f, w->buf, want);
	if (n <= 0)
		return n < 0 ? (int)n : FM_ERR_BADARCHIVE;
	s->h->fpos += (ULONG)n;
	if (s->h->f == fm_arc.f && fm_arc.hold_at != FM_ARC_NONE
	    && fm_arc.hold_at - off < (ULONG)n) // (0 in the file so far)
		w->buf[fm_arc.hold_at - off] = fm_arc.hold;
	w->base = off;
	w->len = (UWORD)n;
	return 0;
}

int fm_src_get(struct fm_src *s, ULONG off, UBYTE *dst, ULONG n) {
	if (off > s->size || n > s->size - off)
		return FM_ERR_BADARCHIVE;
	while (n) {
		struct fm_src_win *w = at(s, off);
		ULONG k;
		if (!w) {
			int r = fm_src_fill(s, off);
			if (r)
				return r;
			w = s->w;
		}
		k = w->base + w->len - off;
		if (k > n)
			k = n;
		memcpy(dst, w->buf + (off - w->base), k);
		dst += k;
		off += k;
		n -= k;
	}
	return 0;
}

LONG fm_src_read(struct fm_src *s, ULONG off, UBYTE *dst, ULONG n) {
	struct fm_src_win *w = at(s, off);
	ULONG k;
	LONG got;
	int r;

	if (n >= FM_SRC_BUF && !w) {
		r = src_at(s, off);
		if (r)
			return r;
		got = s->h->u->read(s->h->f, dst, n);
		if (got > 0)
			s->h->fpos += (ULONG)got;
		return got;
	}
	if (!w) {
		r = fm_src_fill(s, off);
		if (r)
			return r;
		w = s->w;
	}
	k = w->base + w->len - off;
	if (k > n)
		k = n;
	memcpy(dst, w->buf + (off - w->base), k);
	return (LONG)k;
}
