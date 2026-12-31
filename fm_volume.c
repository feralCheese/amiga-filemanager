// fm_volume - which disk a location is on. See fm_volume.h.
#include "support/gcc8_c_support.h"
#include "fm_volume.h"
#include "fm_doslist.h"
#include "fm_str.h"

#define MAX_ROOTS 16

struct roots { // on the stack: 700 bytes
	char name[MAX_ROOTS][FM_VOL_NAME], dev[MAX_ROOTS][FM_MAX_DEV];
	ULONG id[MAX_ROOTS];
	int n;
};

static void get(struct roots *r) {
	r->n = fm_provider_roots(r->name, r->dev, r->id, MAX_ROOTS);
}

// The part of path before its ':' into out; returns the offset behind the
// ':', or 0 if there is none.
static int prefix(const char *path, char *out) {
	int i;
	for (i = 0; path[i] && path[i] != ':' && i < FM_VOL_NAME - 1; i++)
		out[i] = path[i];
	out[i] = 0;
	return path[i] == ':' ? i + 1 : 0;
}

static void join(const char *root, const char *rest, char *out) {
	char t[FM_MAX_PATH]; // (rest may be in out)
	int n = fm_append(t, 0, sizeof(t), root);
	n = fm_append(t, n, sizeof(t), ":");
	n = fm_append(t, n, sizeof(t), rest);
	memcpy(out, t, (unsigned long)n + 1);
}

ULONG fm_volume_id(const char *path) {
	struct roots r;
	char p[FM_VOL_NAME];
	int i;
	if (!prefix(path, p))
		return 0;
	get(&r);
	for (i = 0; i < r.n; i++)
		if (fm_name_cmp(r.name[i], p) == 0)
			return r.id[i];
	return 0;
}

int fm_volume_find(ULONG id, const char *path, char *out) {
	struct roots r;
	char p[FM_VOL_NAME];
	int i, rest = prefix(path, p), hit = -1, hits = 0;

	if (!rest) {
		join("", "", out);
		out[0] = 0;
		return FM_VOL_AWAY;
	}
	get(&r);
	for (i = 0; id && i < r.n; i++)
		if (r.id[i] == id) {
			hits++;
			// Exact twins have one id: the drive or name decides.
			if (fm_name_cmp(r.name[i], p) == 0
			    || fm_name_cmp(r.dev[i], p) == 0) {
				hit = i;
				hits = 1;
				break;
			}
			hit = i;
		}
	if (hits == 1) {
		join(r.name[hit], path + rest, out);
		return FM_VOL_OK;
	}
	for (i = 0; i < r.n; i++)
		if (fm_name_cmp(r.name[i], p) == 0) {
			if (id)
				return FM_VOL_OTHER;
			join(r.name[i], path + rest, out);
			return FM_VOL_OK;
		}
	// A name that a mounted disk has, though it is not its location, or
	// a drive: both lead to some other disk.
	if (hits > 1 || fm_doslist_leads_somewhere(p, id != 0))
		return FM_VOL_OTHER;
	join(p, path + rest, out);
	return FM_VOL_AWAY;
}

int fm_volume_name(const char *dev, char *out) {
	return fm_doslist_volume_in(dev, out);
}

void fm_volume_label(const char *root, char *out, int max) {
	char v[FM_VOL_NAME];
	int n = fm_append(out, 0, max, root);
	n = fm_append(out, n, max, ":");
	if (fm_volume_name(root, v) && fm_name_cmp(root, v)) { // a drive
		n = fm_append(out, n, max, " (");
		n = fm_append(out, n, max, v);
		fm_append(out, n, max, ")");
	}
}

void fm_volume_fix(LONG lock, char *path) {
	struct roots r;
	char p[FM_VOL_NAME], dev[FM_MAX_DEV];
	ULONG id = fm_doslist_lock_id(lock, dev);
	int i, rest = prefix(path, p);

	if (!id || !rest)
		return;
	get(&r);
	for (i = 0; i < r.n; i++)
		if (r.id[i] == id && fm_name_cmp(r.dev[i], dev) == 0) {
			if (fm_name_cmp(r.name[i], p) != 0)
				join(r.name[i], path + rest, path);
			return;
		}
}

const char *fm_volume_pref_path(const char *path) {
	static char out[FM_MAX_PATH];
	char p[FM_VOL_NAME], v[FM_VOL_NAME];
	int rest = prefix(path, p);
	if (!rest || !fm_volume_name(p, v))
		return path;
	join(v, path + rest, out);
	return out;
}
