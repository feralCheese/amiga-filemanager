// Host harness for fm_lha: the real provider (fm_lha.c + codecs) on the PC,
// reading and writing ordinary files through a host-file provider that
// stands in for AmigaDOS. Paths: "W:<path relative to the current dir>".
//
//   lhahost list ARCH                 entries, recursively
//   lhahost extract ARCH OUTDIR [N]   every file (reads of N bytes, default
//                                     4096: fm_ops' copy buffer)
//   lhahost test ARCH                 read everything, report damage
//   lhahost pack ARCH SRC...          create ARCH from files/drawers (prot
//                                     set from a name hash, printed)
//   lhahost packcut ARCH SRC...       as pack, but the last file is cut off
//                                     again (cancel) before the next one
//   lhahost change ARCH OP...         one command that changes ARCH:
//        add:FILE=REL  replace:FILE=REL  cut:FILE=REL (written, taken back)
//        mkdir:REL  del:REL  rm:REL (tree)  force:REL  mv:REL=REL  stat:REL
//        cancel (at the end: drop it)  other: (another program changes ARCH)
//   lhahost op OP...                  fm_ops and fm_find on any paths, each a
//        command of its own (change deep-drawers):
//        copy:SRC=DST  move:SRC=DST  del:PATH  test:ARCH/
//        count:PATH (as Properties)  find:PATH=PATTERN
//        NODIR=text: a drawer with that in its path cannot be read
//        NOMEM=n: the n-th request for memory fails
//
// ARCH may be a .lha or a .zip. For "change", these make the disk fail:
//   FAIL=n:error   the n-th change of the disk fails, later ones work
//   FAIL=n:full    from the n-th on, no file can grow
//   FAIL=n:stop    the n-th is done by half, and the machine stops (exit 9)
//   FREE=kb        the free space the disk reports
// It prints how many changes of the disk there were.
//
// Built by build.sh. Exit status 0 = everything succeeded.
#include <ctype.h>
#include <dirent.h>
#include <direct.h>
#include <errno.h>
#include <io.h>
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "fm_provider.h"
#include "fm_lha.h"
#include "fm_zip.h"
#include "fm_sys.h"
#include "fm_str.h"
#include "fm_ops.h"
#include "fm_find.h"

// ---- stubs for the Amiga side -------------------------------------------------

int fm_lower(int c) {
	return tolower(c);
}

int fm_name_cmp(const char *a, const char *b) {
	return _stricmp(a, b);
}

int fm_append(char *b, int n, int max, const char *s) {
	while (*s && n < max - 1)
		b[n++] = *s++;
	b[n] = 0;
	return n;
}

int fm_append_num(char *b, int n, int max, LONG v) {
	char t[16];
	snprintf(t, sizeof(t), "%ld", (long)v);
	return fm_append(b, n, max, t);
}

void *fm_pool_alloc(int id, ULONG size) {
	(void)id;
	return malloc(size);
}

void fm_pane_results_add(const char *rel, const struct fm_entry *e) {
	(void)e;
	if (getenv("SHOW"))
		printf("found %s\n", rel);
}

void fm_sys_now(struct fm_entry *e) {
	e->year = 2026;
	e->month = 12;
	e->day = 22;
	e->hour = 12;
	e->minute = 34;
}

static long mem_live, mem_calls;

void *fm_mem_alloc(ULONG size) {
	static long fails = -1;
	void *p;
	if (fails < 0)
		fails = getenv("NOMEM") ? atol(getenv("NOMEM")) : 0;
	if (++mem_calls == fails)
		return 0;
	p = malloc(size);
	if (p)
		mem_live += (long)size;
	return p;
}

void fm_mem_free(void *p, ULONG size) {
	if (p) {
		free(p);
		mem_live -= (long)size;
	}
}

// ---- host-file provider ---------------------------------------------------------

static int host_path(const char *path, char *out) {
	if (strncmp(path, "W:", 2))
		return 0;
	snprintf(out, 1024, "%s", path[2] ? path + 2 : ".");
	return 1;
}

struct hfile {
	FILE *f;
	DIR *d;
	char dir[1024];
};

static int herr;

// ---- a disk that fails (see above)
static long disk_ops, fail_at_op;
static enum { F_NONE, F_ERROR, F_FULL, F_STOP } fail_how;

// 1 = this change must fail; for F_STOP the caller does half of it.
static int disk_fails(void) {
	disk_ops++;
	return fail_how != F_NONE
	       && (fail_how == F_FULL ? disk_ops >= fail_at_op
				      : disk_ops == fail_at_op);
}

static void machine_stops(void) {
	fflush(0);
	_exit(9);
}

static int host_error(void) {
	return herr;
}

static int host_stat(const char *path, struct fm_entry *e) {
	char p[1024];
	struct stat st;
	const char *nm;

	if (!host_path(path, p) || stat(p, &st))
		return herr = FM_ERR_NOTFOUND;
	memset(e, 0, sizeof(*e));
	nm = strrchr(path, '/');
	nm = nm ? nm + 1 : path + 2;
	snprintf((char *)e->name, FM_MAX_NAME, "%s", nm);
	e->is_dir = S_ISDIR(st.st_mode) ? 1 : 0;
	e->type = e->is_dir ? FM_TYPE_DIR : FM_TYPE_FILE;
	e->size = e->is_dir ? 0 : (ULONG)st.st_size;
	{
		struct tm *t = localtime(&st.st_mtime);
		e->year = (UWORD)(1900 + t->tm_year);
		e->month = (UBYTE)(t->tm_mon + 1);
		e->day = (UBYTE)t->tm_mday;
		e->hour = (UBYTE)t->tm_hour;
		e->minute = (UBYTE)t->tm_min;
		e->second = (UBYTE)t->tm_sec;
	}
	e->prot = FM_PROT_READ | FM_PROT_WRITE | FM_PROT_EXECUTE
		  | FM_PROT_DELETE;
	return 0;
}

static struct fm_file *host_open(const char *path, ULONG mode) {
	char p[1024];
	struct hfile *h;
	FILE *f;

	if (!host_path(path, p)) {
		herr = FM_ERR_NOTFOUND;
		return 0;
	}
	if (mode == FM_OPEN_WRITE && disk_fails()) {
		if (fail_how == F_STOP)
			machine_stops();
		if (fail_how == F_ERROR || access(p, 0)) {
			herr = FM_ERR_FULL;
			return 0;
		}
	}
	f = fopen(p, mode == FM_OPEN_READ ? "rb"
		     : mode == FM_OPEN_CHANGE ? "r+b" : "w+b");
	if (!f) {
		herr = mode == FM_OPEN_READ ? FM_ERR_NOTFOUND : FM_ERR_IO;
		return 0;
	}
	h = calloc(1, sizeof(*h));
	h->f = f;
	return (struct fm_file *)h;
}

static LONG host_read(struct fm_file *f, void *buf, ULONG len) {
	struct hfile *h = (struct hfile *)f;
	fseek(h->f, 0, SEEK_CUR); // C stdio: a seek between write and read
	return (LONG)fread(buf, 1, len, h->f);
}

static LONG host_write(struct fm_file *f, const void *buf, ULONG len) {
	struct hfile *h = (struct hfile *)f;
	fseek(h->f, 0, SEEK_CUR);
	if (disk_fails()) {
		if (fail_how == F_FULL) {
			long at = ftell(h->f), end;
			fseek(h->f, 0, SEEK_END);
			end = ftell(h->f);
			fseek(h->f, at, SEEK_SET);
			if (at + (long)len <= end)
				goto fits; // nothing grows
			fwrite(buf, 1, (size_t)(end - at), h->f);
			// (AmigaDOS uses up the last blocks before it says so)
			fwrite((const char *)buf + (end - at), 1,
			       (len - (size_t)(end - at)) * 2 / 5, h->f);
			fflush(h->f);
			return FM_ERR_FULL;
		}
		fwrite(buf, 1, len / 2, h->f);
		if (fail_how == F_STOP)
			machine_stops();
		fflush(h->f);
		return FM_ERR_IO;
	}
fits:
	len = fwrite(buf, 1, len, h->f) == len ? len : (ULONG)FM_ERR_IO;
	fflush(h->f);
	return (LONG)len;
}

static int host_seek(struct fm_file *f, ULONG pos) {
	struct hfile *h = (struct hfile *)f;
	long end;
	fseek(h->f, 0, SEEK_END);
	end = ftell(h->f);
	if ((long)pos > end) // as Seek() does
		return FM_ERR_IO;
	return fseek(h->f, (long)pos, SEEK_SET) ? FM_ERR_IO : 0;
}

static int host_close(struct fm_file *f) {
	struct hfile *h = (struct hfile *)f;
	if (h->f)
		fclose(h->f);
	free(h);
	return 0;
}

static struct fm_file *host_opendir(const char *path) {
	char p[1024];
	struct hfile *h;
	DIR *d;

	if (getenv("NODIR") && strstr(path, getenv("NODIR"))) {
		herr = FM_ERR_IO;
		return 0;
	}
	if (!host_path(path, p) || !(d = opendir(p))) {
		herr = FM_ERR_NOTFOUND;
		return 0;
	}
	h = calloc(1, sizeof(*h));
	h->d = d;
	snprintf(h->dir, sizeof(h->dir), "%s", path);
	return (struct fm_file *)h;
}

static LONG host_readdir(struct fm_file *f, struct fm_entry *e) {
	struct hfile *h = (struct hfile *)f;
	struct dirent *de;
	char full[1100];

	while ((de = readdir(h->d))) {
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
			continue;
		snprintf(full, sizeof(full), "%s%s%s", h->dir,
			 h->dir[strlen(h->dir) - 1] == ':' ? "" : "/",
			 de->d_name);
		if (host_stat(full, e) == 0)
			return 1;
	}
	return 0;
}

static int host_closedir(struct fm_file *f) {
	struct hfile *h = (struct hfile *)f;
	closedir(h->d);
	free(h);
	return 0;
}

static int host_unlink(const char *path, int force) {
	char p[1024];
	(void)force;
	if (!host_path(path, p) || access(p, 0))
		return FM_ERR_NOTFOUND;
	if (fail_how != F_FULL && disk_fails()) {
		if (fail_how == F_STOP)
			machine_stops();
		return FM_ERR_INUSE;
	}
	return remove(p) && _rmdir(p) ? FM_ERR_INUSE : 0;
}

static int host_rename(const char *a, const char *b) {
	char p[1024], q[1024];
	if (!host_path(a, p) || !host_path(b, q) || access(p, 0))
		return FM_ERR_NOTFOUND;
	if (!access(q, 0))
		return FM_ERR_EXISTS;
	if (fail_how != F_FULL && disk_fails()) {
		if (fail_how == F_STOP)
			machine_stops();
		return FM_ERR_IO;
	}
	return rename(p, q) ? FM_ERR_IO : 0;
}

static int host_mkdir(const char *path) {
	char p[1024];
	if (!host_path(path, p))
		return FM_ERR_NOTFOUND;
	if (_mkdir(p))
		return errno == EEXIST ? FM_ERR_EXISTS : FM_ERR_IO;
	return 0;
}

static int host_set_prot(const char *path, ULONG m, ULONG s, ULONG c) {
	(void)path;
	(void)m;
	(void)s;
	(void)c;
	return 0;
}

static int host_volinfo(const char *path, ULONG *free_kb, ULONG *total_kb) {
	const char *f = getenv("FREE");
	(void)path;
	*free_kb = f ? (ULONG)atol(f) : 1000000;
	*total_kb = 2000000;
	return 0;
}

static const struct fm_provider_ops host_ops = {
	.name = "host",
	.attributes = FM_ATTR_SIZE | FM_ATTR_WRITE | FM_ATTR_NATIVE,
	.prot_bits = FM_PROT_ALL,
	.claims = 0,
	.error = host_error,
	.opendir = host_opendir,
	.readdir = host_readdir,
	.closedir = host_closedir,
	.stat = host_stat,
	.open = host_open,
	.read = host_read,
	.write = host_write,
	.close = host_close,
	.seek = host_seek,
	.unlink = host_unlink,
	.rename = host_rename,
	.mkdir = host_mkdir,
	.set_prot = host_set_prot,
	.volinfo = host_volinfo,
};

// ---- driver ---------------------------------------------------------------------

static const char *errname(int e) {
	switch (e) {
	case FM_ERR_IO: return "IO";
	case FM_ERR_NOTFOUND: return "NOTFOUND";
	case FM_ERR_EXISTS: return "EXISTS";
	case FM_ERR_NOMEM: return "NOMEM";
	case FM_ERR_NOTSUP: return "NOTSUP";
	case FM_ERR_BADARCHIVE: return "BADARCHIVE";
	case FM_ERR_INUSE: return "INUSE";
	case FM_ERR_PROT: return "PROT";
	case FM_ERR_FULL: return "FULL";
	case FM_ERR_ROOM: return "ROOM";
	case FM_ERR_LONG: return "LONG";
	case FM_ERR_CANCEL: return "CANCEL";
	case FM_ERR_NOTEMPTY: return "NOTEMPTY";
	case FM_ERR_XDEV: return "XDEV";
	case FM_ERR_DEEP: return "DEEP";
	}
	return "?";
}

static void prot_str(ULONG p, char *b) {
	static const char l[] = "hsparwed";
	int i;
	for (i = 0; i < 8; i++)
		b[i] = (p & (1UL << (7 - i))) ? l[i] : '-';
	b[8] = 0;
}

static int failures;
static ULONG chunk = 4096;
static const char *outdir;

static int extract_file(const char *loc, const char *rel) {
	const struct fm_provider_ops *p = fm_provider_for_path(loc);
	static UBYTE buf[65536];
	struct fm_file *f = p->open(loc, FM_OPEN_READ);
	FILE *o = 0;
	LONG n;
	unsigned long total = 0;
	char hp[1100];

	if (!f) {
		printf("  OPENFAIL %s %s\n", rel, errname(p->error()));
		failures++;
		return 0;
	}
	if (outdir) {
		snprintf(hp, sizeof(hp), "%s/%s", outdir, rel);
		o = fopen(hp, "wb");
	}
	while ((n = p->read(f, buf, chunk)) > 0) {
		if (o)
			fwrite(buf, 1, (size_t)n, o);
		total += (unsigned long)n;
	}
	p->close(f);
	if (o)
		fclose(o);
	if (n < 0) {
		printf("  READFAIL %s %s after %lu\n", rel, errname((int)n),
		       total);
		failures++;
		if (outdir)
			remove(hp);
	}
	return 0;
}

// Walk loc (a location inside the archive), rel = path below the root.
static void walk(const char *loc, const char *rel, int mode) {
	const struct fm_provider_ops *p = fm_provider_for_path(loc);
	struct fm_file *d = p->opendir(loc);
	struct fm_entry e;
	LONG r;

	if (!d) {
		printf("OPENDIR %s failed: %s\n", loc, errname(p->error()));
		failures++;
		return;
	}
	while ((r = p->readdir(d, &e)) > 0) {
		char sub[FM_MAX_PATH * 2], subrel[FM_MAX_PATH * 2], pr[9];
		snprintf(sub, sizeof(sub), "%s%s%s", loc,
			 loc[strlen(loc) - 1] == '/' ? "" : "/", e.name);
		snprintf(subrel, sizeof(subrel), "%s%s%s", rel, *rel ? "/" : "",
			 e.name);
		prot_str(e.prot, pr);
		if (mode == 0)
			printf("%s%s %lu %lu %s %04u-%02u-%02u %02u:%02u:%02u\n", subrel,
			       e.is_dir ? "/" : "", (unsigned long)e.size,
			       (unsigned long)e.disk_size, pr, e.year, e.month,
			       e.day, e.hour, e.minute, e.second);
		if (e.is_dir) {
			if (outdir) {
				char hp[1100];
				snprintf(hp, sizeof(hp), "%s/%s", outdir, subrel);
				_mkdir(hp);
			}
			walk(sub, subrel, mode);
		} else if (mode) {
			extract_file(sub, subrel);
		}
	}
	if (r < 0) {
		printf("READDIR %s failed: %s\n", loc, errname((int)r));
		failures++;
	}
	p->closedir(d);
}

// "path<TAB>comment" of everything below loc; each comment is read twice, after
// a stat() and without one.
static void notes(const char *loc, const char *rel) {
	const struct fm_provider_ops *p = fm_provider_for_path(loc);
	struct fm_file *d = p->opendir(loc);
	struct fm_entry e, x;

	while (d && p->readdir(d, &e) > 0) {
		char sub[FM_MAX_PATH * 2], sr[FM_MAX_PATH * 2];
		char a[FM_MAX_COMMENT], b[FM_MAX_COMMENT];
		snprintf(sub, sizeof(sub), "%s%s%s", loc,
			 loc[strlen(loc) - 1] == '/' ? "" : "/", e.name);
		snprintf(sr, sizeof(sr), "%s%s%s", rel, *rel ? "/" : "", e.name);
		if (p->stat(sub, &x) || p->get_comment(sub, a)
		    || p->get_comment(sub, b) || strcmp(a, b)) {
			printf("NOTE %s failed\n", sr);
			failures++;
		}
		printf("%s%s\t%s\n", sr, e.is_dir ? "/" : "", a);
		if (e.is_dir)
			notes(sub, sr);
	}
	if (d)
		p->closedir(d);
}

static ULONG prot_for(const char *name) {
	ULONG h = 5381;
	while (*name)
		h = h * 33 + (UBYTE)*name++;
	// Always readable, some variety in the rest.
	return (h & FM_PROT_ALL) | FM_PROT_READ;
}

// A date for each name (change keep-file-dates): fixed ones at the edges of
// what LHA can store, a different one for everything else. Prints what the
// archive must then hold.
static void date_for(const char *name, struct fm_entry *e) {
	const char *base = strrchr(name, '/');
	ULONG h = 5381;
	const char *p;

	base = base ? base + 1 : name;
	for (p = name; *p; p++)
		h = h * 33 + (UBYTE)*p;
	memset(e, 0, sizeof(*e));
	e->year = (UWORD)(1980 + h % 57);
	e->month = (UBYTE)(1 + h / 57 % 12);
	e->day = (UBYTE)(1 + h / 684 % 28);
	e->hour = (UBYTE)(4 + h / 19152 % 20); // (no daylight-saving gap)
	e->minute = (UBYTE)(h / 7 % 60);
	e->second = (UBYTE)(h / 11 % 60);
	if (!strcmp(base, "one.txt")) { // an Amiga without a clock
		e->year = 1978;
		e->month = e->day = 1;
	}
	if (!strcmp(base, "text.txt")) {
		e->year = 1992;
		e->month = 2;
		e->day = 29;
		e->hour = 23;
		e->minute = e->second = 59;
	}
	if (e->year < 1980)
		printf("dated %s 1980-01-01 00:00:00\n", name);
	else
		printf("dated %s %04u-%02u-%02u %02u:%02u:%02u\n", name, e->year,
		       e->month, e->day, e->hour, e->minute, e->second & ~1);
}

static const struct fm_provider_ops *arc_ops; // of the archive given

static void set_date(const char *loc, const char *rel) {
	struct fm_entry e;
	int r;

	date_for(rel, &e);
	r = arc_ops->set_date(loc, &e);
	if (r) {
		printf("SETDATE %s %s\n", rel, errname(r));
		failures++;
	}
}

// A comment for each name (change keep-file-comments), "" for some. Off for
// "packplain".
static int with_notes = 1;
static void note_for(const char *name, char *out) {
	ULONG h = 5381, i, n;
	const char *p;

	for (p = name; *p; p++)
		h = h * 33 + (UBYTE)*p;
	n = h % 4 == 0 ? 0 : h % 4 == 1 ? 79 : 1 + h / 7 % 60;
	if (!with_notes)
		n = 0;
	for (i = 0; i < n; i++)
		out[i] = (char)('!' + (h / 5 + i * 7) % 90);
	out[n] = 0;
	for (i = 0; out[i]; i++)
		if (out[i] == '%') // delharc's escape character
			out[i] = '_';
}

static int cut_last;

static int pack_one(const char *arch, const char *src, const char *rel) {
	struct stat st;
	char loc[FM_MAX_PATH * 2];

	char note[FM_MAX_COMMENT];

	snprintf(loc, sizeof(loc), "%s/%s", arch, rel);
	if (stat(src, &st))
		return printf("no %s\n", src), failures++, 0;
	note_for(rel, note);
	printf("noted %s\t%s\n", rel, note);
	arc_ops->next_comment(note);
	if (S_ISDIR(st.st_mode)) {
		DIR *d;
		struct dirent *de;
		int r = arc_ops->mkdir(loc);
		if (r) {
			printf("MKDIR %s %s\n", rel, errname(r));
			failures++;
		}
		d = opendir(src);
		while ((de = readdir(d))) {
			char s2[1024], r2[1024];
			if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
				continue;
			snprintf(s2, sizeof(s2), "%s/%s", src, de->d_name);
			snprintf(r2, sizeof(r2), "%s/%s", rel, de->d_name);
			pack_one(arch, s2, r2);
		}
		closedir(d);
		set_date(loc, rel); // after the contents, as fm_ops does
	} else {
		static UBYTE buf[70000];
		FILE *in = fopen(src, "rb");
		struct fm_file *f = arc_ops->open(loc, FM_OPEN_WRITE);
		size_t n, k = 1;
		ULONG prot = prot_for(rel);
		char pr[9];
		int r;

		if (!f) {
			printf("OPENW %s %s\n", rel, errname(arc_ops->error()));
			failures++;
			fclose(in);
			return 0;
		}
		// Varying write sizes, like a copy of mixed buffer fills.
		while ((n = fread(buf, 1, k, in)) > 0) {
			if (arc_ops->write(f, buf, (ULONG)n) != (LONG)n) {
				printf("WRITE %s failed\n", rel);
				failures++;
				break;
			}
			k = k * 7 % 9001 + 1;
		}
		fclose(in);
		r = arc_ops->close(f);
		if (r) {
			printf("CLOSE %s %s\n", rel, errname(r));
			failures++;
		}
		r = arc_ops->set_prot(loc, FM_PROT_ALL, prot, ~prot);
		prot_str(prot, pr);
		printf("packed %s %s%s%s\n", rel, pr, r ? " SETPROT FAILED " : "", r ? errname(r) : "");
		set_date(loc, rel);
		if (cut_last) {
			// A cancelled copy: the partial entry is removed and the
			// next entry overwrites it.
			r = arc_ops->unlink(loc, 1);
			printf("cut %s %s\n", rel, r ? errname(r) : "ok");
		}
	}
	return 0;
}

// ---- change --------------------------------------------------------------------

static int cancelled;
static int step(void *ctx, ULONG done, ULONG total) {
	(void)ctx;
	if (done > total && getenv("STEPS"))
		printf("STEP %lu of %lu\n", (unsigned long)done,
		       (unsigned long)total);
	return 0;
}

static int put_file(const char *loc, const char *src, ULONG mode) {
	static UBYTE buf[4096];
	FILE *in = fopen(src, "rb");
	struct fm_file *f;
	size_t n;
	int r = 0, c;

	if (!in)
		return FM_ERR_NOTFOUND;
	f = arc_ops->open(loc, mode);
	if (!f) {
		fclose(in);
		return arc_ops->error();
	}
	while (!r && (n = fread(buf, 1, sizeof(buf), in)) > 0) {
		LONG w = arc_ops->write(f, buf, (ULONG)n);
		if (w < 0)
			r = (int)w;
	}
	fclose(in);
	c = arc_ops->close(f);
	return r ? r : c;
}

// One operation, as fm_ops would do it. 0 or FM_ERR_*.
static int change(const char *arch, char *op) {
	char loc[FM_MAX_PATH * 2], to[FM_MAX_PATH * 2];
	char *a = strchr(op, ':'), *b;
	struct fm_entry e;
	ULONG prot;
	int r;

	if (!a)
		return FM_ERR_NOTSUP;
	*a++ = 0;
	b = strchr(a, '=');
	if (b)
		*b++ = 0;
	snprintf(loc, sizeof(loc), "%s/%s", arch, b && strcmp(op, "mv") ? b : a);
	if (!strcmp(op, "add") || !strcmp(op, "replace") || !strcmp(op, "cut")) {
		char note[FM_MAX_COMMENT];
		note_for(b, note);
		arc_ops->next_comment(note);
		r = put_file(loc, a, op[0] == 'r' ? FM_OPEN_REPLACE : FM_OPEN_WRITE);
		if (r)
			return r;
		if (op[0] == 'c')
			return arc_ops->unlink(loc, 1);
		prot = prot_for(b) | FM_PROT_DELETE;
		r = arc_ops->set_prot(loc, FM_PROT_ALL, prot, ~prot);
		date_for(b, &e);
		return r ? r : arc_ops->set_date(loc, &e);
	}
	if (!strcmp(op, "other")) {
		FILE *f = fopen(arch + 2, "ab");
		fputc('!', f);
		return fclose(f);
	}
	if (!strcmp(op, "mkdir"))
		return arc_ops->mkdir(loc);
	if (!strcmp(op, "del"))
		return arc_ops->unlink(loc, 0);
	if (!strcmp(op, "rm") || !strcmp(op, "force"))
		return arc_ops->unlink_tree(loc, op[0] == 'f');
	if (!strcmp(op, "mv")) {
		snprintf(to, sizeof(to), "%s/%s", arch, b);
		return arc_ops->rename(loc, to);
	}
	if (!strcmp(op, "stat")) {
		r = arc_ops->stat(loc, &e);
		printf("stat %s: %s %lu added %d\n", a, r ? errname(r)
		       : e.is_dir ? "drawer" : "file", (unsigned long)e.size,
		       arc_ops->added(loc));
		return 0;
	}
	return FM_ERR_NOTSUP;
}

// ---- fm_ops --------------------------------------------------------------------

static int ask(struct fm_progress *p, const char *dst, const struct fm_entry *a,
	       const struct fm_entry *b) {
	(void)p;
	(void)dst;
	(void)a;
	(void)b;
	return FM_CLASH_REPLACE;
}

static int op(char *o) {
	struct fm_progress pr;
	char p[FM_MAX_PATH * 2], q[FM_MAX_PATH * 2];
	char *a = strchr(o, ':'), *b;
	int r;

	if (!a)
		return 2;
	*a++ = 0;
	b = strchr(a, '=');
	if (b)
		*b++ = 0;
	snprintf(p, sizeof(p), "W:%s", a);
	snprintf(q, sizeof(q), "W:%s", b ? b : "");
	memset(&pr, 0, sizeof(pr));
	pr.clash = ask;
	printf("%s %s: ", o, a);
	if (!strcmp(o, "count")) {
		struct fm_tally t;
		memset(&t, 0, sizeof(t));
		r = fm_tally_begin(p);
		if (!r) {
			while (fm_tally_step(&t))
				;
			fm_tally_end();
			printf("%u files, %u drawers, %u bytes%s: ", t.files,
			       t.dirs, t.bytes, t.partial ? " (some unread)" : "");
			if (t.deep)
				printf("too deep to copy: ");
		}
	} else if (!strcmp(o, "find")) {
		r = fm_find_start(p, b, 1);
		if (!r) {
			while (fm_find_step())
				;
			printf("%u found%s: ", fm_find_found(),
			       fm_find_skipped() ? " (some drawers not searched)" : "");
		}
	} else if (!strcmp(o, "test")) {
		ULONG n = 0;
		r = fm_op_flush(fm_op_test(p, &n, &pr), &pr);
		printf("%u files: ", n);
	} else {
		fm_op_names_reset();
		r = !strcmp(o, "copy") ? fm_op_copy(p, q, &pr)
		    : !strcmp(o, "move") ? fm_op_move(p, q, &pr)
		    : fm_op_delete(p, 0, &pr);
		if (r > 0)
			r = 0;
		r = fm_op_flush(r, &pr);
		printf("%u items: ", pr.items_done);
	}
	printf("%s\n", fm_err_text(r));
	fm_provider_idle();
	return r ? 1 : 0;
}

int main(int argc, char **argv) {
	char loc[FM_MAX_PATH * 2];

	fm_provider_register(&host_ops);
	fm_provider_register(&fm_lha_ops);
	fm_provider_register(&fm_zip_ops);
	if (argc < 3) {
		fprintf(stderr, "usage: see host.c\n");
		return 2;
	}
	if (!strcmp(argv[1], "op")) {
		int i, bad = 0;
		fm_ops_init();
		for (i = 2; i < argc; i++) {
			char o[2048];
			snprintf(o, sizeof(o), "%s", argv[i]);
			bad |= op(o);
		}
		if (getenv("NOMEM"))
			printf("%ld requests\n", mem_calls);
		if (mem_live) {
			printf("LEAK: %ld bytes\n", mem_live);
			bad = 1;
		}
		return bad;
	}
	snprintf(loc, sizeof(loc), "W:%s/", argv[2]);
	arc_ops = fm_provider_for_path(loc);
	if (getenv("FAIL")) {
		const char *f = getenv("FAIL"), *h = strchr(f, ':');
		fail_at_op = atol(f);
		fail_how = !h ? F_ERROR : h[1] == 's' ? F_STOP : h[1] == 'f' ? F_FULL : F_ERROR;
	}
	if (!strcmp(argv[1], "list")) {
		walk(loc, "", 0);
	} else if (!strcmp(argv[1], "notes")) {
		notes(loc, "");
	} else if (!strcmp(argv[1], "extract") && argc >= 4) {
		outdir = argv[3];
		if (argc >= 5)
			chunk = (ULONG)atol(argv[4]);
		walk(loc, "", 1);
	} else if (!strcmp(argv[1], "test")) {
		walk(loc, "", 1);
	} else if (!strncmp(argv[1], "pack", 4) && argc >= 4) {
		char arch[FM_MAX_PATH * 2];
		int i, r;
		cut_last = !strcmp(argv[1], "packcut");
		with_notes = strcmp(argv[1], "packplain") != 0;
		snprintf(arch, sizeof(arch), "W:%s", argv[2]);
		r = arc_ops->mkdir(loc); // the archive itself
		if (r) {
			printf("create %s: %s\n", arch, errname(r));
			return 1;
		}
		for (i = 3; i < argc; i++) {
			const char *base = strrchr(argv[i], '/');
			pack_one(arch, argv[i], base ? base + 1 : argv[i]);
		}
		r = arc_ops->flush(loc, 0, 0, 0);
		if (r) {
			printf("flush %s\n", errname(r));
			failures++;
		}
	} else if (!strcmp(argv[1], "change")) {
		char arch[FM_MAX_PATH * 2];
		int i, r = 0, f;
		snprintf(arch, sizeof(arch), "W:%s", argv[2]);
		if (!arc_ops->flush)
			return printf("not an archive\n"), 1;
		for (i = 3; i < argc && !r; i++) {
			char op[2048];
			if (!strcmp(argv[i], "cancel")) {
				r = FM_ERR_CANCEL;
				cancelled = 1;
				break;
			}
			snprintf(op, sizeof(op), "%s", argv[i]);
			r = change(arch, op);
			if (r)
				printf("%s: %s\n", argv[i], errname(r));
		}
		f = arc_ops->flush(loc, r, step, 0);
		if (f)
			printf("flush: %s\n", errname(f));
		if ((r && !cancelled) || (f && !cancelled))
			failures++;
		printf("disk changes: %ld\n", disk_ops);
	} else {
		fprintf(stderr, "bad command\n");
		return 2;
	}
	arc_ops->flush(loc, 0, 0, 0); // (it was only looked at)
	fm_provider_idle();
	if (mem_live) {
		printf("LEAK: %ld bytes of decoder/encoder memory\n", mem_live);
		failures++;
	}
	printf(failures ? "FAILURES: %d\n" : "ok\n", failures);
	return failures ? 1 : 0;
}
