// fm_ops - provider-neutral file operations (task 2.3). See fm_ops.h.
//
// Tree walks reuse two static path buffers (append a name, recurse, cut it
// off again), and what they have to know about a drawer is allocated, so
// recursion costs only a small stack frame per level. Where a listing stays
// open for each level, FM_MAX_DEPTH bounds it.
#include "support/gcc8_c_support.h"
#include "fm_str.h"
#include "fm_ops.h"
#include "fm_sys.h"
#include "fm_arc.h"

static UBYTE *copy_buf;              // FM_OPS_BUFSIZE, from FM_POOL_SCRATCH
static char src_buf[FM_MAX_PATH];    // current source path during a walk
static char dst_buf[FM_MAX_PATH];    // current destination path
static char failed_item[FM_MAX_PATH];
static char tmp_buf[FM_MAX_PATH];    // a replace's temporary name
static char rep_buf[FM_MAX_PATH];    // the name it replaces

int fm_ops_init(void) {
	if (!copy_buf)
		copy_buf = (UBYTE *)fm_pool_alloc(FM_POOL_SCRATCH, FM_OPS_BUFSIZE);
	return copy_buf != 0;
}

const char *fm_op_failed_item(void) {
	return failed_item;
}

static void copy_str(char *out, const char *in) {
	int i = 0;
	while (in[i] && i < FM_MAX_PATH - 1) {
		out[i] = in[i];
		i++;
	}
	out[i] = 0;
}

static int set_path(char *buf, const char *path) {
	if (strlen(path) >= FM_MAX_PATH)
		return FM_ERR_LONG;
	copy_str(buf, path);
	return 0;
}

int fm_path_join(char *out, const char *dir, const char *name) {
	int dl = (int)strlen(dir), nl = (int)strlen(name), sep;

	if (nl && name[nl - 1] == FM_NAME_LOST)
		return FM_ERR_NOMEM;
	if (nl && name[nl - 1] == FM_NAME_CUT)
		return FM_ERR_LONG;
	sep = dl > 0 && dir[dl - 1] != ':' && dir[dl - 1] != '/';
	if (dl + sep + nl >= FM_MAX_PATH)
		return FM_ERR_LONG;
	if (out != dir)
		copy_str(out, dir);
	if (sep)
		out[dl++] = '/';
	copy_str(out + dl, name);
	return 0;
}

// Append name to buf in place; returns the old length to restore, or what
// fm_path_join says.
static int push(char *buf, const char *name) {
	int len = (int)strlen(buf), err = fm_path_join(buf, buf, name);
	return err ? err : len;
}

static void pop(char *buf, int len) {
	buf[len] = 0;
}

static int fail_at(const char *path, int err) {
	copy_str(failed_item, path);
	return err;
}

// Report progress; nonzero means the user cancelled.
static int notify(struct fm_progress *pr) {
	return pr && pr->update && pr->update(pr);
}

static const struct fm_provider_ops *prov(const char *path) {
	return fm_provider_for_path(path);
}

#define lower fm_lower

// AmigaDOS names are case-insensitive: is path inside (or equal to) dir?
static int path_within(const char *path, const char *dir) {
	int i = 0;
	if (!dir[0])
		return 0;
	while (dir[i]) {
		if (lower(path[i]) != lower(dir[i]))
			return 0;
		i++;
	}
	return path[i] == 0 || path[i] == '/' || dir[i - 1] == ':'
	       || dir[i - 1] == '/'; // "X.zip/": an archive root
}

int fm_path_same(const char *a, const char *b) {
	while (*a && lower(*a) == lower(*b)) {
		a++;
		b++;
	}
	return *a == 0 && *b == 0;
}

// "needs 512K free on Work:"
static const char *room_text(void) {
	static char t[60];
	char n[8];
	ULONG v = fm_arc_need_kb;
	int l = fm_append(t, 0, sizeof(t), "needs "), i = 7;
	n[i] = 0;
	do
		n[--i] = (char)('0' + v % 10);
	while ((v /= 10) != 0 && i > 0);
	l = fm_append(t, l, sizeof(t), n + i);
	l = fm_append(t, l, sizeof(t), "K free on ");
	for (i = 0; fm_arc.arch[i] && l < (int)sizeof(t) - 1; i++) {
		t[l++] = fm_arc.arch[i];
		if (fm_arc.arch[i] == ':')
			break;
	}
	t[l] = 0;
	return t;
}

const char *fm_err_text(int err) {
	switch (err) {
	case 0:                 return "ok";
	case FM_ERR_NOTFOUND:   return "not found";
	case FM_ERR_DISK:       return "another disk is in its place";
	case FM_ERR_EXISTS:     return "already exists";
	case FM_ERR_PROT:       return "protected";
	case FM_ERR_WPROT:      return "disk is write-protected";
	case FM_ERR_NOMEM:      return "not enough memory";
	case FM_ERR_NOTSUP:     return "not supported";
	case FM_ERR_BADARCHIVE: return "damaged archive";
	case FM_ERR_CANCEL:     return "cancelled";
	case FM_ERR_LONG:       return "name or path too long";
	case FM_ERR_XDEV:       return "other volume";
	case FM_ERR_NOTEMPTY:   return "not empty";
	case FM_ERR_FULL:       return "disk full";
	case FM_ERR_INUSE:      return "in use";
	case FM_ERR_ROOM:       return room_text();
	case FM_ERR_DEEP:       return "drawers nested too deeply";
	default:                return "I/O error";
	}
}

void fm_prot_string(ULONG prot, char *out) {
	static const char letters[] = "hsparwed";
	int i;
	for (i = 0; i < 8; i++)
		out[i] = (prot & (1UL << (7 - i))) ? letters[i] : '-';
	out[8] = 0;
}

// ---- name clashes (change replace-existing) -------------------------------------

// Paths a command has to remember: what was skipped in a move by copying,
// and what such a move has copied (see fm_op_flush).
struct noted {
	struct noted *next;
	UWORD size;
	char path[2];
};
static struct noted *skips, *moved;
static int by_copy;    // a move by copying is going on
static int room_asked; // the archive moved from can be changed

static int note(struct noted **list, const char *path) {
	int l = (int)strlen(path);
	struct noted *k = fm_mem_alloc(sizeof(*k) + (ULONG)l);
	if (!k)
		return FM_ERR_NOMEM;
	k->size = (UWORD)(sizeof(*k) + (unsigned long)l);
	memcpy(k->path, path, (unsigned long)l + 1);
	k->next = *list;
	*list = k;
	return 0;
}

static void forget(struct noted **list) {
	while (*list) {
		struct noted *k = *list;
		*list = k->next;
		fm_mem_free(k, k->size);
	}
}

static int is_arc(const struct fm_provider_ops *p) {
	return p && p->unlink_tree;
}

// Length of the archive's own path in path, 0 if path is in none.
static int arc_part(const char *path) {
	int i;
	if (!is_arc(prov(path)))
		return 0;
	for (i = 0; path[i]; i++) {
		int a;
		if (path[i] != '/')
			continue;
		memcpy(tmp_buf, path, (unsigned long)i + 1);
		tmp_buf[i + 1] = 0;
		a = is_arc(prov(tmp_buf));
		if (a)
			return i;
	}
	return 0;
}

int fm_op_in_archive(const char *path) {
	return is_arc(prov(path));
}

int fm_op_same_archive(const char *a, const char *b) {
	int n = arc_part(a), i;
	if (!n || arc_part(b) != n)
		return 0;
	for (i = 0; i < n; i++)
		if (lower(a[i]) != lower(b[i]))
			return 0;
	return 1;
}

static void hold(struct fm_progress *pr) {
	if (pr)
		pr->held = 1;
}

static int skip(struct fm_progress *pr, int why) {
	if (pr) {
		pr->skipped++;
		pr->skip_err = why;
	}
	if (by_copy) { // it must not be deleted with the rest
		int err = note(&skips, src_buf);
		if (err)
			return fail_at(src_buf, err);
	}
	return FM_SKIPPED;
}

// dst_buf is taken by old (a file or drawer) and src (se) wants it: 0 to
// go ahead and replace a file, FM_SKIPPED, or FM_ERR_*. Without a clash
// hook, FM_ERR_EXISTS as before.
static int clash(struct fm_progress *pr, const struct fm_entry *se,
		 const struct fm_entry *old) {
	const struct fm_provider_ops *pd = prov(dst_buf);
	int a;
	if (!pr || !pr->clash || fm_path_same(src_buf, dst_buf))
		return fail_at(dst_buf, FM_ERR_EXISTS);
	if (se->is_dir || old->is_dir || (pd->added && pd->added(dst_buf)))
		return skip(pr, FM_ERR_EXISTS); // (this command's own)
	if (!(old->prot & FM_PROT_DELETE))
		return skip(pr, FM_ERR_PROT);   // the old one may not go
	a = pr->clash(pr, dst_buf, se, old);
	if (a == FM_CLASH_CANCEL)
		return fail_at(src_buf, FM_ERR_CANCEL);
	if (a == FM_CLASH_NOMEM)
		return fail_at(src_buf, FM_ERR_NOMEM);
	return a == FM_CLASH_REPLACE ? 0 : skip(pr, FM_ERR_EXISTS);
}

// A free name beside dst_buf, into tmp_buf.
static int temp_name(const struct fm_provider_ops *p) {
	struct fm_entry e;
	int l = (int)strlen(dst_buf), cut, i;
	for (cut = l; cut > 0 && dst_buf[cut - 1] != '/' && dst_buf[cut - 1] != ':';
	     cut--)
		;
	if (cut + 17 > FM_MAX_PATH)
		return FM_ERR_LONG;
	memcpy(tmp_buf, dst_buf, (unsigned long)cut);
	memcpy(tmp_buf + cut, "FileManager.tmp0", 17);
	for (i = 0; i < 10; i++) {
		tmp_buf[cut + 15] = (char)('0' + i);
		if (p->stat(tmp_buf, &e) != 0)
			return 0;
	}
	return FM_ERR_EXISTS;
}

// ---- names too long for the destination (change memory-and-long-names) ------
// AmigaDOS cuts such a name without a word, and also finds the file that has
// the cut name. So it gets a shorter one here: its beginning, "~" and a
// number, and its ending. What a name became is remembered for the length of
// the command, so that an object and its icon stay a pair.

struct shorter {
	struct shorter *next;
	ULONG dir, key;  // hashes: the destination drawer, the full name
	UWORD size;      // of this piece of memory
	char name[2];
};
static struct shorter *shorts;
static int max_of;                 // characters allowed, 0 = not known yet
static char max_for[FM_VOL_NAME];  // ... on this volume

void fm_op_names_reset(void) {
	while (shorts) {
		struct shorter *s = shorts;
		shorts = s->next;
		fm_mem_free(s, s->size);
	}
	max_of = 0;
}

int fm_op_name_max(const char *dir) {
	const struct fm_provider_ops *p = prov(dir);
	int i, r;
	if (!p || !p->name_max)
		return FM_MAX_NAME - 1;
	for (i = 0; dir[i] && dir[i] != ':' && i < FM_VOL_NAME - 1
		    && dir[i] == max_for[i]; i++)
		;
	if (max_of && dir[i] == ':' && !max_for[i])
		return max_of;
	r = p->name_max(dir);
	if (r <= 0)
		return r;
	for (i = 0; dir[i] && dir[i] != ':' && i < FM_VOL_NAME - 1; i++)
		max_for[i] = dir[i];
	max_for[i] = 0;
	return max_of = r;
}

static ULONG hash_of(const char *s, int n) {
	ULONG h = 5381;
	while (n-- > 0 && *s)
		h = h * 33 ^ (ULONG)lower((UBYTE)*s++);
	return h;
}

static int is_info(const char *s, int n) {
	return n > 5 && s[n - 5] == '.' && lower((UBYTE)s[n - 4]) == 'i'
	       && lower((UBYTE)s[n - 3]) == 'n' && lower((UBYTE)s[n - 2]) == 'f'
	       && lower((UBYTE)s[n - 1]) == 'o';
}

int fm_op_dest(const char *src, const char *dir, const char *name, char *out,
	       struct fm_progress *pr) {
	static char probe[FM_MAX_PATH + 6], cand[FM_MAX_NAME];
	static struct fm_entry e;
	const struct fm_provider_ops *p = prov(dir), *ps = prov(src);
	struct shorter *s;
	int n = (int)strlen(name), info = is_info(name, n), paired = info;
	int dl = (int)strlen(dir), base, room, max, dot, num, err;
	ULONG dh, key;

	if (n <= 25 || !p || !p->name_max || (UBYTE)name[n - 1] < ' ')
		return fm_path_join(out, dir, name);
	if (!info) { // with an icon, "X.info" has to fit as well
		memcpy(probe, src, strlen(src) + 1);
		memcpy(probe + strlen(src), ".info", 6);
		paired = strlen(probe) < FM_MAX_PATH && ps
			 && ps->stat(probe, &e) == 0;
	}
	if (n + (paired && !info ? 5 : 0) <= 30)
		return fm_path_join(out, dir, name);
	max = fm_op_name_max(dir);
	if (max <= 0)
		return max;
	if (n + (paired && !info ? 5 : 0) <= max)
		return fm_path_join(out, dir, name);

	base = info ? n - 5 : n;
	room = paired ? max - 5 : max;
	dh = hash_of(dir, dl);
	key = hash_of(name, base);
	if (out != dir)
		copy_str(out, dir);
	for (s = shorts; s; s = s->next)
		if (s->dir == dh && s->key == key) { // its other half
			err = fm_path_join(out, out, s->name);
			if (!err && info) {
				n = (int)strlen(out);
				if (n + 6 > FM_MAX_PATH)
					err = FM_ERR_LONG;
				else
					memcpy(out + n, ".info", 6);
			}
			return err;
		}
	for (dot = base - 1; dot > 0 && name[dot] != '.'; dot--)
		;
	if (dot <= 0 || base - dot > 5)
		dot = base; // no ending to keep
	for (num = 1; num < 1000; num++) {
		char t[6];
		int k = fm_append_num(t, 1, sizeof(t), num), i;
		t[0] = '~';
		i = room - k - (base - dot);
		if (i > dot)
			i = dot;
		memcpy(cand, name, (unsigned long)i);
		memcpy(cand + i, t, (unsigned long)k);
		memcpy(cand + i + k, name + dot, (unsigned long)(base - dot));
		i += k + base - dot;
		cand[i] = 0;
		for (s = shorts; s; s = s->next)
			if (s->dir == dh && fm_name_cmp(s->name, cand) == 0)
				break;
		if (s)
			continue; // given to another one in this command
		out[dl] = 0;
		err = fm_path_join(out, out, cand);
		if (err)
			return err;
		if (p->stat(out, &e) == 0)
			continue;
		if (paired) {
			k = (int)strlen(out);
			if (k + 6 > FM_MAX_PATH)
				return FM_ERR_LONG;
			memcpy(out + k, ".info", 6);
			if (p->stat(out, &e) == 0)
				continue;
			if (!info)
				out[k] = 0;
		}
		s = (struct shorter *)fm_mem_alloc(sizeof(*s) + (ULONG)i);
		if (!s)
			return FM_ERR_NOMEM; // the pair could come apart
		s->size = (UWORD)(sizeof(*s) + (ULONG)i);
		s->dir = dh;
		s->key = key;
		memcpy(s->name, cand, (unsigned long)i + 1);
		s->next = shorts;
		shorts = s;
		if (pr)
			pr->shortened++;
		return 0;
	}
	return FM_ERR_EXISTS;
}

// Append name to dst_buf as a name its disk takes, for the object src_buf.
static int push_dest(const char *name, struct fm_progress *pr) {
	int len = (int)strlen(dst_buf);
	int err = fm_op_dest(src_buf, dst_buf, name, dst_buf, pr);
	if (err)
		dst_buf[len] = 0;
	return err ? err : len;
}

// ---- copy -----------------------------------------------------------------

static int copy_data(const struct fm_entry *se, struct fm_progress *pr,
		     ULONG mode);

// Replace the file dst_buf with a copy of src_buf: the copy goes to a
// temporary name, then the old file is deleted and the copy renamed. An
// archive does the like itself.
static int replace_file(const struct fm_entry *se, struct fm_progress *pr) {
	const struct fm_provider_ops *pd = prov(dst_buf);
	int err;
	if (is_arc(pd)) {
		hold(pr);
		return copy_data(se, pr, FM_OPEN_REPLACE);
	}
	err = temp_name(pd);
	if (err)
		return fail_at(dst_buf, err);
	copy_str(rep_buf, dst_buf);
	copy_str(dst_buf, tmp_buf);
	err = copy_data(se, pr, FM_OPEN_WRITE); // (removes a partial copy)
	copy_str(dst_buf, rep_buf);
	if (err)
		return err;
	err = pd->unlink(dst_buf, 0);
	if (err) {
		pd->unlink(tmp_buf, 1);
		return fail_at(dst_buf, err);
	}
	err = pd->rename(tmp_buf, dst_buf);
	return err ? fail_at(tmp_buf, err) : 0; // (the copy stays, renamed)
}

// Copy the single file src_buf -> dst_buf, asking about a clash.
static int copy_file(const struct fm_entry *se, struct fm_progress *pr) {
	static struct fm_entry de; // (part of copy_tree: not on the stack)
	int err;
	if (prov(dst_buf)->stat(dst_buf, &de) == 0) {
		err = clash(pr, se, &de);
		return err ? err : replace_file(se, pr);
	}
	return copy_data(se, pr, FM_OPEN_WRITE);
}

// Give the new object dst_buf the date of its original. Last of all: for a
// drawer, after its contents. The result is ignored: a good copy does not
// fail over its date (change keep-file-dates).
static void keep_date(const struct fm_provider_ops *pd,
		      const struct fm_entry *se) {
	if (pd->set_date && fm_date_usable(se))
		pd->set_date(dst_buf, se);
}

// The comment of the object being copied (change keep-file-comments). One
// buffer is enough: a drawer's is used up before its contents are copied.
static char comment[FM_MAX_COMMENT];

// Read src_buf's comment, and announce it to a destination that has to know
// it before it creates the entry (archives).
static void take_comment(const struct fm_provider_ops *ps,
			 const struct fm_provider_ops *pd) {
	comment[0] = 0;
	if (ps->get_comment && ps->get_comment(src_buf, comment))
		comment[0] = 0;
	if (pd->next_comment)
		pd->next_comment(comment);
}

// Give the new object dst_buf that comment. Before its protection bits and
// date, which SetComment must not disturb. A refusal is only counted.
static void keep_comment(const struct fm_provider_ops *pd,
			 struct fm_progress *pr) {
	if (!comment[0] || pd->next_comment)
		return;
	if ((!pd->set_comment || pd->set_comment(dst_buf, comment)) && pr)
		pr->comments_lost++;
}

// Copy the file's data src_buf -> dst_buf (a new name). On any failure or
// cancel the partial destination is removed.
static int copy_data(const struct fm_entry *se, struct fm_progress *pr,
		     ULONG mode) {
	const struct fm_provider_ops *ps = prov(src_buf), *pd = prov(dst_buf);
	struct fm_file *in, *out;
	int err = 0, end;

	if (pr) {
		pr->item = src_buf;
		pr->bytes_done = 0;
		pr->bytes_total = se->size;
	}
	if (notify(pr))
		return fail_at(src_buf, FM_ERR_CANCEL);
	in = ps->open(src_buf, FM_OPEN_READ);
	if (!in)
		return fail_at(src_buf, ps->error());
	take_comment(ps, pd);
	out = pd->open(dst_buf, mode);
	if (!out) {
		err = pd->error();
		ps->close(in);
		return fail_at(dst_buf, err);
	}
	for (;;) {
		LONG n = ps->read(in, copy_buf, FM_OPS_BUFSIZE), w;
		if (n < 0) {
			err = fail_at(src_buf, (int)n);
			break;
		}
		if (n == 0)
			break;
		w = pd->write(out, copy_buf, (ULONG)n);
		if (w < 0) {
			err = fail_at(dst_buf, (int)w);
			break;
		}
		if (pr) {
			pr->bytes_done += (ULONG)n;
			pr->bytes_all += (ULONG)n;
		}
		if (notify(pr)) {
			err = fail_at(src_buf, FM_ERR_CANCEL);
			break;
		}
	}
	ps->close(in);
	end = pd->close(out);
	if (!err && end < 0)
		err = fail_at(dst_buf, end);
	if (err) {
		// Partial file cleanup. (An archive's entry that could not be
		// completed is gone; the one it was to replace is there.)
		if (!is_arc(pd) || end >= 0)
			pd->unlink(dst_buf, 1);
		if (pr)
			pr->bytes_all -= pr->bytes_done; // it no longer exists
		return err;
	}
	keep_comment(pd, pr);
	// Preserve every protection bit (lossless, design D4).
	err = pd->set_prot(dst_buf, ~0UL, se->prot, ~se->prot);
	if (err)
		return fail_at(dst_buf, err);
	keep_date(pd, se);
	if (pr) {
		pr->items_done++;
		if (notify(pr))
			return fail_at(src_buf, FM_ERR_CANCEL);
	}
	return 0;
}

// A drawer whose contents are being copied.
struct level {
	struct fm_file *d;
	ULONG prot;  // its bits and date, for its copy when that is complete
	UWORD year;
	UBYTE month, day, hour, minute, second;
	UBYTE merged;
};
static int depth; // drawers being copied, merged or tested, in each other

// Copy the file or tree at src_buf to dst_buf.
static int copy_tree(struct fm_progress *pr) {
	const struct fm_provider_ops *ps = prov(src_buf), *pd = prov(dst_buf);
	static struct fm_entry se, e; // (static: not used after a level below)
	struct level *k;
	int err;
	LONG r;

	err = ps->stat(src_buf, &se);
	if (err)
		return fail_at(src_buf, err);
	if (!se.is_dir)
		return copy_file(&se, pr);

	if (depth >= FM_MAX_DEPTH)
		return fail_at(src_buf, FM_ERR_DEEP);
	k = (struct level *)fm_mem_alloc(sizeof(*k));
	if (!k)
		return fail_at(src_buf, FM_ERR_NOMEM);
	k->prot = se.prot;
	k->year = se.year;
	k->month = se.month;
	k->day = se.day;
	k->hour = se.hour;
	k->minute = se.minute;
	k->second = se.second;
	k->merged = 0;
	err = 0;
	if (pd->stat(dst_buf, &e) == 0) { // the name is taken
		if (!pr || !pr->clash || fm_path_same(src_buf, dst_buf))
			err = fail_at(dst_buf, FM_ERR_EXISTS);
		else if (!e.is_dir)
			err = skip(pr, FM_ERR_EXISTS); // a file has that name
		k->merged = 1; // a drawer: the contents go into it
	} else {
		take_comment(ps, pd);
		err = pd->mkdir(dst_buf);
		if (err)
			fail_at(dst_buf, err);
		else
			keep_comment(pd, pr);
	}
	if (!err) {
		k->d = ps->opendir(src_buf);
		if (!k->d)
			err = fail_at(src_buf, ps->error());
	}
	if (err)
		goto out;
	depth++;
	while ((r = ps->readdir(k->d, &e)) > 0) {
		int sl = push(src_buf, (const char *)e.name), dl;
		if (sl < 0) {
			err = fail_at(src_buf, sl);
			break;
		}
		dl = push_dest((const char *)e.name, pr);
		if (dl < 0) {
			err = fail_at(src_buf, dl);
			pop(src_buf, sl);
			break;
		}
		err = copy_tree(pr);
		pop(src_buf, sl);
		pop(dst_buf, dl);
		if (err == FM_SKIPPED)
			err = 0; // counted; the rest goes on
		if (err)
			break;
	}
	depth--;
	ps->closedir(k->d);
	if (!err && r < 0)
		err = fail_at(src_buf, (int)r);
	if (!err && !k->merged) { // (a drawer merged into keeps its own bits)
		err = pd->set_prot(dst_buf, ~0UL, k->prot, ~k->prot);
		if (err)
			fail_at(dst_buf, err);
		se.year = k->year;
		se.month = k->month;
		se.day = k->day;
		se.hour = k->hour;
		se.minute = k->minute;
		se.second = k->second;
		if (!err)
			keep_date(pd, &se);
	}
	if (!err && pr)
		pr->items_done++;
out:
	fm_mem_free(k, sizeof(*k));
	return err;
}

int fm_op_copy(const char *src, const char *dst, struct fm_progress *pr) {
	failed_item[0] = 0;
	if (!copy_buf)
		return FM_ERR_NOMEM;
	if (set_path(src_buf, src) || set_path(dst_buf, dst))
		return fail_at(src, FM_ERR_LONG);
	if (!prov(src_buf) || !prov(dst_buf))
		return fail_at(src, FM_ERR_NOTSUP);
	if (path_within(dst_buf, src_buf) // copying a directory into itself
	    || fm_op_same_archive(src_buf, dst_buf))
		return fail_at(dst, FM_ERR_NOTSUP);
	if (pr && !pr->op)
		pr->op = "Copy";
	depth = 0;
	return copy_tree(pr);
}

// ---- delete ---------------------------------------------------------------

// Delete the file or tree at src_buf. A directory is emptied by reopening
// it and deleting its first entry until none is left: deleting while an
// ExNext() walk is in progress is not safe on AmigaDOS.
// An archive is being written anew: its name, and how far that has got.
static int flush_step(void *ctx, ULONG n, ULONG total) {
	struct fm_progress *pr = (struct fm_progress *)ctx;
	if (!pr)
		return 0;
	pr->item = fm_arc.arch;
	pr->bytes_done = n;
	pr->bytes_total = total > n ? total : n;
	return notify(pr);
}

// Complete the archive that is being changed, or drop the changes (err).
static int end_archive(int err, struct fm_progress *pr) {
	const struct fm_provider_ops *p;
	if (!fm_arc.mode)
		return 0;
	copy_str(tmp_buf, fm_arc.arch);
	copy_str(tmp_buf + strlen(tmp_buf), "/"); // (what is in it is longer)
	p = prov(tmp_buf);
	if (!err && fm_arc.mode == FM_ARC_REWRITE)
		flush_step(pr, 0, 1); // (its name, before the first bytes)
	return p && p->flush ? p->flush(tmp_buf, err, flush_step, pr) : 0;
}

static int delete_tree(int force, struct fm_progress *pr) {
	const struct fm_provider_ops *p = prov(src_buf);
	static struct fm_entry e; // (as in copy_tree)
	int err;

	err = p->stat(src_buf, &e);
	if (err)
		return fail_at(src_buf, err);
	if (!(e.prot & FM_PROT_DELETE) && !force)
		return fail_at(src_buf, FM_ERR_PROT); // before touching contents
	if (pr) {
		pr->item = src_buf;
		pr->bytes_done = pr->bytes_total = 0;
	}
	if (notify(pr))
		return fail_at(src_buf, FM_ERR_CANCEL);
	if (is_arc(p)) { // with everything in it
		if (fm_arc.mode && !path_within(src_buf, fm_arc.arch)
		    && (err = end_archive(0, pr)) != 0) // another one before
			return fail_at(src_buf, err);
		hold(pr);
		err = p->unlink_tree(src_buf, force);
		if (err)
			return fail_at(src_buf, err);
		if (pr && !pr->no_items)
			pr->items_done++;
		return 0;
	}
	if (e.is_dir) {
		for (;;) {
			struct fm_file *d = p->opendir(src_buf);
			static struct fm_entry c;
			LONG r;
			int len;

			if (!d)
				return fail_at(src_buf, p->error());
			r = p->readdir(d, &c);
			p->closedir(d);
			if (r < 0)
				return fail_at(src_buf, (int)r);
			if (r == 0)
				break;
			len = push(src_buf, (const char *)c.name);
			if (len < 0)
				return fail_at(src_buf, len);
			err = delete_tree(force, pr);
			pop(src_buf, len);
			if (err)
				return err;
		}
	}
	err = p->unlink(src_buf, force);
	if (err)
		return fail_at(src_buf, err);
	if (pr && !pr->no_items)
		pr->items_done++;
	return 0;
}

int fm_op_delete(const char *path, int force, struct fm_progress *pr) {
	failed_item[0] = 0;
	if (set_path(src_buf, path))
		return fail_at(path, FM_ERR_LONG);
	if (!prov(src_buf))
		return fail_at(path, FM_ERR_NOTSUP);
	if (pr && !pr->op)
		pr->op = "Delete";
	return delete_tree(force, pr);
}

// ---- tally (Properties) ------------------------------------------------------------

static struct {
	struct fm_file *d;
	UWORD len; // length of tally_path for this level
} tally_st[FM_MAX_DEPTH + 1];
static int tally_depth;
static const struct fm_provider_ops *tally_p; // (archives are not entered)
static char tally_path[FM_MAX_PATH];

static int tally_push(void) {
	struct fm_file *d = tally_p->opendir(tally_path);
	if (!d)
		return tally_p->error();
	tally_st[tally_depth].d = d;
	tally_st[tally_depth].len = (UWORD)strlen(tally_path);
	tally_depth++;
	return 0;
}

int fm_tally_begin(const char *path) {
	tally_depth = 0;
	if (set_path(tally_path, path))
		return FM_ERR_LONG;
	tally_p = prov(tally_path);
	return tally_p ? tally_push() : FM_ERR_NOTSUP;
}

int fm_tally_step(struct fm_tally *t) {
	struct fm_entry e;
	int n;

	for (n = 0; n < 4 && tally_depth > 0; n++) {
		int top = tally_depth - 1;
		LONG r = tally_p->readdir(tally_st[top].d, &e);
		if (r <= 0) { // this drawer is done (or unreadable from here)
			if (r < 0)
				t->partial = 1;
			tally_p->closedir(tally_st[top].d);
			tally_depth--;
			if (tally_depth > 0)
				tally_path[tally_st[tally_depth - 1].len] = 0;
			continue;
		}
		t->disk += e.disk_size;
		if (!e.is_dir) {
			t->files++;
			t->bytes += e.size;
			continue;
		}
		t->dirs++;
		if (tally_depth >= FM_MAX_DEPTH)
			t->deep = 1;
		if (tally_depth > FM_MAX_DEPTH
		    || fm_path_join(tally_path, tally_path, (const char *)e.name)) {
			t->partial = 1;
			continue;
		}
		if (tally_push()) { // cannot open it: count it, skip inside
			t->partial = 1;
			tally_path[tally_st[tally_depth - 1].len] = 0;
		}
	}
	return tally_depth > 0;
}

void fm_tally_end(void) {
	while (tally_depth > 0) {
		tally_depth--;
		tally_p->closedir(tally_st[tally_depth].d);
	}
}

// ---- flush / test ---------------------------------------------------------------

int fm_op_archives(void) {
	return fm_arc.mode == FM_ARC_REWRITE ? 2
	       : fm_arc.mode > FM_ARC_KEEP
		 || (moved && is_arc(prov(moved->path)));
}

static ULONG test_files;

// Read the file src_buf to its end.
static int test_file(const struct fm_entry *e, struct fm_progress *pr) {
	const struct fm_provider_ops *p = prov(src_buf);
	struct fm_file *f;
	LONG n;
	int err = 0;

	if (pr) {
		pr->item = src_buf;
		pr->bytes_done = 0;
		pr->bytes_total = e->size;
	}
	if (notify(pr))
		return fail_at(src_buf, FM_ERR_CANCEL);
	f = p->open(src_buf, FM_OPEN_READ);
	if (!f)
		return fail_at(src_buf, p->error());
	while ((n = p->read(f, copy_buf, FM_OPS_BUFSIZE)) > 0) {
		if (pr) {
			pr->bytes_done += (ULONG)n;
			pr->bytes_all += (ULONG)n;
		}
		if (notify(pr)) {
			err = fail_at(src_buf, FM_ERR_CANCEL);
			break;
		}
	}
	p->close(f);
	if (!err && n < 0)
		err = fail_at(src_buf, (int)n);
	if (!err) {
		test_files++;
		if (pr)
			pr->items_done++;
	}
	return err;
}

static int test_tree(struct fm_progress *pr) {
	const struct fm_provider_ops *p = prov(src_buf);
	static struct fm_entry e; // (as in copy_tree)
	struct fm_file *d;
	int err = 0;
	LONG r;

	if (depth > FM_MAX_DEPTH) // (the archive itself is none)
		return fail_at(src_buf, FM_ERR_DEEP);
	d = p->opendir(src_buf);
	if (!d)
		return fail_at(src_buf, p->error());
	depth++;
	while ((r = p->readdir(d, &e)) > 0) {
		int sl = push(src_buf, (const char *)e.name);
		if (sl < 0) {
			err = fail_at(src_buf, sl);
			break;
		}
		err = e.is_dir ? test_tree(pr) : test_file(&e, pr);
		pop(src_buf, sl);
		if (err)
			break;
	}
	depth--;
	p->closedir(d);
	if (!err && r < 0)
		err = fail_at(src_buf, (int)r);
	return err;
}

int fm_op_test(const char *path, ULONG *files, struct fm_progress *pr) {
	int err;
	failed_item[0] = 0;
	test_files = 0;
	if (!copy_buf)
		return FM_ERR_NOMEM;
	if (set_path(src_buf, path))
		return fail_at(path, FM_ERR_LONG);
	if (!prov(src_buf))
		return fail_at(path, FM_ERR_NOTSUP);
	depth = 0;
	err = test_tree(pr);
	if (files)
		*files = test_files;
	return err;
}

// ---- move / rename / mkdir --------------------------------------------------

// Remove the original after its copy: the copy counted every item already,
// so this is part of the same items, not more of them.
static int remove_source(struct fm_progress *pr) {
	int err;
	if (pr)
		pr->no_items = 1;
	err = delete_tree(0, pr);
	if (pr)
		pr->no_items = 0;
	return err;
}

static int move_tree(struct fm_progress *pr);

// Move the entries of drawer src_buf into the existing drawer dst_buf one
// at a time (a merge). What stays (skipped) keeps its drawer at the
// source. The walk reopens the drawer for each entry, passing over those
// that stayed: moving entries out during one ExNext() walk is not safe.
static int move_merge(struct fm_progress *pr) {
	const struct fm_provider_ops *ps = prov(src_buf);
	struct fm_file *d = 0;
	ULONG kept = 0, k;
	int err = 0;

	if (depth >= FM_MAX_DEPTH)
		return fail_at(src_buf, FM_ERR_DEEP);
	depth++;
	for (;;) {
		// An archive's listing stays what it was: once is enough.
		int again = !d || !is_arc(ps);
		if (again)
			d = ps->opendir(src_buf);
		static struct fm_entry c, x; // (as in copy_tree)
		LONG r;
		int sl, dl;
		if (!d) {
			err = fail_at(src_buf, ps->error());
			break;
		}
		r = ps->readdir(d, &c);
		for (k = 0; again && r > 0 && k < kept; k++)
			r = ps->readdir(d, &c);
		if (r <= 0 || !is_arc(ps))
			ps->closedir(d);
		if (r <= 0) {
			d = 0;
			if (r)
				err = fail_at(src_buf, (int)r);
			break;
		}
		sl = push(src_buf, (const char *)c.name);
		if (sl < 0) {
			err = fail_at(src_buf, sl);
			break;
		}
		dl = push_dest((const char *)c.name, pr);
		if (dl < 0) {
			err = fail_at(src_buf, dl);
			pop(src_buf, sl);
			break;
		}
		err = move_tree(pr);
		if (err >= 0 && ps->stat(src_buf, &x) == 0)
			kept++; // skipped, or a drawer with something skipped
		pop(src_buf, sl);
		pop(dst_buf, dl);
		if (err < 0)
			break;
		err = 0;
	}
	depth--;
	if (err) {
		if (d && is_arc(ps))
			ps->closedir(d);
		return err;
	}
	if (!kept) { // all of it went: the drawer goes too
		err = ps->unlink(src_buf, 0);
		if (err)
			return fail_at(src_buf, err);
	}
	return 0;
}

// Move src_buf to dst_buf.
static int move_tree(struct fm_progress *pr) {
	const struct fm_provider_ops *ps = prov(src_buf), *pd = prov(dst_buf);
	static struct fm_entry se, de; // (as in copy_tree)
	int err;

	err = ps->stat(src_buf, &se);
	if (err)
		return fail_at(src_buf, err);
	// The source must be deletable or the move would leave two copies.
	if (!(se.prot & FM_PROT_DELETE))
		return fail_at(src_buf, FM_ERR_PROT);
	if (pd->stat(dst_buf, &de) != 0) { // a free name
		if (ps == pd) {
			if (is_arc(pd))
				hold(pr);
			err = ps->rename(src_buf, dst_buf);
			if (err != FM_ERR_XDEV) {
				if (!err && pr) {
					pr->item = src_buf;
					pr->items_done++;
					notify(pr); // done: cancel has nothing to undo
				}
				return err ? fail_at(src_buf, err) : 0;
			}
		}
		err = copy_tree(pr); // another volume: copy, then remove
		return err ? err : remove_source(pr);
	}
	// The name is taken: merge drawers, ask about files.
	if (se.is_dir && de.is_dir && pr && pr->clash
	    && !fm_path_same(src_buf, dst_buf))
		return move_merge(pr);
	err = clash(pr, &se, &de);
	if (err)
		return err;
	if (is_arc(pd)) { // (within one archive: nothing happens before flush)
		hold(pr);
		err = pd->unlink(dst_buf, 1);
		if (!err)
			err = pd->rename(src_buf, dst_buf);
		if (!err && pr) {
			pr->item = src_buf;
			pr->items_done++;
			notify(pr);
		}
		return err ? fail_at(src_buf, err) : 0;
	}
	if (ps == pd) { // the old one aside, the new one in, the old one out
		err = temp_name(pd);
		if (!err)
			err = pd->rename(dst_buf, tmp_buf);
		if (err)
			return fail_at(dst_buf, err);
		err = ps->rename(src_buf, dst_buf);
		if (!err) {
			pd->unlink(tmp_buf, 1); // (its d bit allowed it)
			if (pr) {
				pr->item = src_buf;
				pr->items_done++;
				notify(pr);
			}
			return 0;
		}
		pd->rename(tmp_buf, dst_buf); // put the old one back
		if (err != FM_ERR_XDEV)
			return fail_at(src_buf, err);
	}
	err = replace_file(&se, pr); // another volume
	return err ? err : remove_source(pr);
}

// Move src_buf to dst_buf with an archive on one side: copy all of it now,
// and delete the source when the archive is complete.
static int move_by_copy(struct fm_progress *pr) {
	const struct fm_provider_ops *ps = prov(src_buf);
	struct fm_entry se;
	int err = ps->stat(src_buf, &se);

	if (err)
		return fail_at(src_buf, err);
	if (!(se.prot & FM_PROT_DELETE))
		return fail_at(src_buf, FM_ERR_PROT);
	if (is_arc(ps) && !room_asked) {
		// Can the entries be deleted from the archive afterwards? The
		// copies may take room on the same disk.
		int i;
		for (i = 0; src_buf[i] != ':' && lower(src_buf[i]) == lower(dst_buf[i]);
		     i++)
			;
		err = ps->can_change(src_buf, pr && src_buf[i] == dst_buf[i]
						  ? pr->bytes_sum : 0);
		if (err)
			return fail_at(src_buf, err);
		room_asked = 1;
	}
	by_copy = 1;
	err = copy_tree(pr);
	by_copy = 0;
	if (!err && (err = note(&moved, src_buf)) != 0)
		fail_at(src_buf, err);
	return err;
}

int fm_op_move(const char *src, const char *dst, struct fm_progress *pr) {
	failed_item[0] = 0;
	if (set_path(src_buf, src) || set_path(dst_buf, dst))
		return fail_at(src, FM_ERR_LONG);
	if (!prov(src_buf) || !prov(dst_buf))
		return fail_at(src, FM_ERR_NOTSUP);
	if (!fm_path_same(src_buf, dst_buf) && path_within(dst_buf, src_buf))
		return fail_at(dst, FM_ERR_NOTSUP); // a drawer into itself
	if (pr && !pr->op)
		pr->op = "Move";
	depth = 0;
	if ((is_arc(prov(src_buf)) || is_arc(prov(dst_buf)))
	    && !fm_op_same_archive(src_buf, dst_buf))
		return move_by_copy(pr);
	return move_tree(pr);
}

// ---- the end of a command (change changing-archives) -------------------------------

// Delete src_buf, which was moved by copying, except what was skipped in it.
static int remove_moved(struct fm_progress *pr) {
	const struct fm_provider_ops *p = prov(src_buf);
	struct fm_file *d = 0;
	const struct noted *k;
	static struct fm_entry c; // (as in copy_tree)
	ULONG kept = 0, i;
	int err = 0, len;
	LONG r;

	for (k = skips; k && !path_within(k->path, src_buf); k = k->next)
		;
	if (!k)
		return remove_source(pr);
	for (k = skips; k; k = k->next)
		if (fm_path_same(k->path, src_buf))
			return 0;
	while (!err) {
		int again = !d || !is_arc(p); // (see move_merge)
		if (again)
			d = p->opendir(src_buf);
		if (!d)
			return fail_at(src_buf, p->error());
		r = p->readdir(d, &c);
		for (i = 0; again && r > 0 && i < kept; i++)
			r = p->readdir(d, &c);
		if (r <= 0 || !is_arc(p))
			p->closedir(d);
		if (r <= 0)
			return r ? fail_at(src_buf, (int)r) : 0;
		len = push(src_buf, (const char *)c.name);
		if (len < 0) {
			err = fail_at(src_buf, len);
			break;
		}
		err = remove_moved(pr);
		if (!err && !is_arc(p) && p->stat(src_buf, &c) == 0)
			kept++;
		pop(src_buf, len);
	}
	if (is_arc(p))
		p->closedir(d);
	return err;
}

int fm_op_flush(int err, struct fm_progress *pr) {
	int r = end_archive(err, pr), e;
	int lost = r && pr && pr->held;
	ULONG n = 0;

	while (!r && moved) { // all of these are in their new place now
		struct noted *k = moved;
		copy_str(src_buf, k->path);
		if (fm_arc.mode && !path_within(src_buf, fm_arc.arch)) {
			e = end_archive(0, pr);
			n = 0;
		} else {
			e = 0;
		}
		if (!e)
			e = remove_moved(pr);
		n++;
		if (e) {
			if (pr)
				pr->undone++;
			if (!err)
				err = e;
			if (e == FM_ERR_CANCEL)
				r = e;
		}
		moved = k->next;
		fm_mem_free(k, k->size);
	}
	if (fm_arc.mode) {
		e = end_archive(r, pr);
		if (e && pr)
			pr->undone += n;
		if (e && !r)
			r = e;
	}
	forget(&moved);
	forget(&skips);
	room_asked = 0;
	if (pr)
		pr->held = (UBYTE)lost;
	return r ? r : err;
}

int fm_op_rename(const char *oldpath, const char *newpath) {
	const struct fm_provider_ops *p = prov(oldpath);
	int err;

	failed_item[0] = 0;
	if (!p || p != prov(newpath))
		return fail_at(oldpath, FM_ERR_XDEV);
	err = p->rename(oldpath, newpath);
	return err ? fail_at(oldpath, err) : 0;
}

int fm_op_mkdir(const char *path) {
	const struct fm_provider_ops *p = prov(path);
	int err;

	failed_item[0] = 0;
	if (!p)
		return fail_at(path, FM_ERR_NOTSUP);
	err = p->mkdir(path);
	return err ? fail_at(path, err) : 0;
}
