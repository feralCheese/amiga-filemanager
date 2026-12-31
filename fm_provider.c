// fm_provider - registry routing locations to providers (design D3).
#include "support/gcc8_c_support.h"
#include "fm_provider.h"

static const struct fm_provider_ops *providers[FM_MAX_PROVIDERS];
static int provider_count;

void fm_provider_register(const struct fm_provider_ops *ops) {
	if (ops && provider_count < FM_MAX_PROVIDERS)
		providers[provider_count++] = ops;
}

const struct fm_provider_ops *fm_provider_for_path(const char *path) {
	const struct fm_provider_ops *best = 0, *fallback = 0;
	int best_score = 0, i;

	for (i = 0; i < provider_count; i++) {
		const struct fm_provider_ops *p = providers[i];
		if (!p->claims) {
			if (!fallback)
				fallback = p;
			continue;
		}
		{
			int score = p->claims(path);
			if (score > best_score) {
				best_score = score;
				best = p;
			}
		}
	}
	return best ? best : fallback;
}

// The seconds went into fm_entry's padding: no list or stack frame grew
// (change keep-file-dates).
_Static_assert(sizeof(void *) != 4 || sizeof(struct fm_entry) == 132,
	       "fm_entry grew");

int fm_date_usable(const struct fm_entry *e) {
	return e->month >= 1 && e->month <= 12 && e->day >= 1 && e->day <= 31
	       && e->hour < 24 && e->minute < 60 && e->second < 60;
}

ULONG fm_dos_stamp(const struct fm_entry *e) {
	if (e->year < 1980)
		return (1UL << 21) | (1UL << 16); // 1-Jan-1980 00:00:00
	if (e->year > 2107)
		return 0xFF9FBF7DUL; // 31-Dec-2107 23:59:58
	return ((ULONG)(e->year - 1980) << 25) | ((ULONG)e->month << 21)
	       | ((ULONG)e->day << 16) | ((ULONG)e->hour << 11)
	       | ((ULONG)e->minute << 5) | (ULONG)(e->second >> 1);
}

static char note_path[FM_MAX_PATH], note_text[FM_MAX_COMMENT];

void fm_comment_copy(char *out, const UBYTE *src, ULONG n) {
	ULONG i;
	for (i = 0; i < n && i < FM_MAX_COMMENT - 1 && src[i]; i++)
		out[i] = (char)src[i];
	out[i] = 0;
}

void fm_comment_remember(const char *path, const char *text) {
	int i;
	for (i = 0; i < FM_MAX_PATH - 1 && path[i]; i++)
		note_path[i] = path[i];
	note_path[i] = 0;
	fm_comment_copy(note_text, (const UBYTE *)text, FM_MAX_COMMENT);
}

int fm_comment_recall(const char *path, char *out) {
	int i;
	for (i = 0; note_path[i] && note_path[i] == path[i]; i++)
		;
	if (!i || note_path[i] || path[i])
		return 0;
	note_path[0] = 0;
	fm_comment_copy(out, (const UBYTE *)note_text, FM_MAX_COMMENT);
	return 1;
}

int fm_provider_list(const struct fm_provider_ops **out, int max) {
	int i;
	for (i = 0; i < provider_count && i < max; i++)
		out[i] = providers[i];
	return provider_count;
}

void fm_provider_idle(void) {
	int i;
	for (i = 0; i < provider_count; i++)
		if (providers[i]->idle)
			providers[i]->idle();
}

int fm_provider_browsable(const char *path) {
	char loc[FM_MAX_PATH];
	const struct fm_provider_ops *inner;
	int n = (int)strlen(path);

	if (n == 0 || n >= FM_MAX_PATH - 1 || path[n - 1] == '/'
	    || path[n - 1] == ':')
		return 0;
	memcpy(loc, path, (unsigned long)n);
	loc[n] = '/';
	loc[n + 1] = 0;
	inner = fm_provider_for_path(loc);
	return inner && inner->claims && inner != fm_provider_for_path(path);
}

int fm_provider_roots(char name[][FM_VOL_NAME], char dev[][FM_MAX_DEV],
		      ULONG id[], int max) {
	int i, n = 0;
	for (i = 0; i < provider_count && n < max; i++) {
		int r;
		if (!providers[i]->roots)
			continue;
		r = providers[i]->roots(name + n, dev + n, id + n, max - n);
		if (r > 0)
			n += r;
	}
	return n;
}

int fm_provider_drive_kind(const char *dev) {
	int i;
	for (i = 0; i < provider_count; i++)
		if (providers[i]->drive_kind)
			return providers[i]->drive_kind(dev);
	return FM_DRIVE_HD;
}

int fm_provider_canonical(const char *in, char *out) {
	int i;
	for (i = 0; i < provider_count; i++)
		if (providers[i]->canonical)
			return providers[i]->canonical(in, out);
	return FM_ERR_NOTFOUND;
}

const char *fm_disk_state_text(int state) {
	switch (state) {
	case FM_DISK_NONE:   return "No disk";
	case FM_DISK_NOTDOS: return "Not a DOS disk";
	case FM_DISK_BAD:    return "Unreadable disk";
	// A DOS disk with no volume of its own: being read or validated, or
	// a twin of a mounted disk (same name and date; AmigaDOS mounts one).
	case FM_DISK_BUSY:   return "Not mounted";
	}
	return "";
}

static int lc(int c) {
	return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
}

// Names without case, runs of digits by value ("DH2" < "DH10").
static int num_cmp(const char *a, const char *b) {
	while (*a && *b) {
		if (*a >= '0' && *a <= '9' && *b >= '0' && *b <= '9') {
			ULONG x = 0, y = 0;
			while (*a >= '0' && *a <= '9')
				x = x * 10 + (ULONG)(*a++ - '0');
			while (*b >= '0' && *b <= '9')
				y = y * 10 + (ULONG)(*b++ - '0');
			if (x != y)
				return x < y ? -1 : 1;
			continue;
		}
		if (lc(*a) != lc(*b))
			return lc(*a) < lc(*b) ? -1 : 1;
		a++;
		b++;
	}
	return *a ? 1 : *b ? -1 : 0;
}

// Kinds in the order shown: RAM, floppy, hard disk, CD, network.
static int kind_rank(int kind) {
	switch (kind) {
	case FM_DRIVE_RAM:    return 0;
	case FM_DRIVE_FLOPPY: return 1;
	case FM_DRIVE_CD:     return 3;
	case FM_DRIVE_NET:    return 4;
	}
	return 2;
}

static int root_cmp(const struct fm_root *a, const struct fm_root *b) {
	int r = kind_rank(a->kind) - kind_rank(b->kind);
	if (r)
		return r;
	if (!a->dev[0] != !b->dev[0]) // no drive known: last in its kind
		return a->dev[0] ? -1 : 1;
	if (a->dev[0] && (r = num_cmp(a->dev, b->dev)) != 0)
		return r;
	return num_cmp(a->name, b->name);
}

int fm_provider_computer(struct fm_root out[], int max) {
	static char vname[16][FM_VOL_NAME];
	static char vdev[16][FM_MAX_DEV];
	static UBYTE st[16];
	ULONG vid[16];
	int n, i, j, k;

	if (max > 16)
		max = 16;
	n = fm_provider_roots(vname, vdev, vid, max);
	for (i = 0; i < n; i++) {
		memcpy(out[i].name, vname[i], FM_VOL_NAME);
		memcpy(out[i].dev, vdev[i], FM_MAX_DEV);
		out[i].state = FM_DISK_OK;
		out[i].id = vid[i];
	}
	for (i = 0; i < provider_count && n < max; i++) {
		if (!providers[i]->empty_drives)
			continue;
		k = providers[i]->empty_drives(vdev, st, max - n);
		for (j = 0; j < k; j++, n++) {
			memcpy(out[n].name, vdev[j], FM_MAX_DEV);
			out[n].name[FM_MAX_DEV - 1] = 0;
			memcpy(out[n].dev, vdev[j], FM_MAX_DEV);
			out[n].state = st[j];
			out[n].id = 0;
		}
	}
	for (i = 0; i < n; i++)
		out[i].kind = (UBYTE)(out[i].dev[0]
				      ? fm_provider_drive_kind(out[i].dev)
				      : FM_DRIVE_HD);
	for (i = 1; i < n; i++) { // a dozen entries: insertion sort
		struct fm_root t = out[i];
		for (j = i; j > 0 && root_cmp(&t, &out[j - 1]) < 0; j--)
			out[j] = out[j - 1];
		out[j] = t;
	}
	return n;
}

const struct fm_provider_ops *fm_provider_archiver(int k) {
	int i;
	for (i = 0; i < provider_count; i++)
		if (providers[i]->archive_ext && k-- == 0)
			return providers[i];
	return 0;
}
