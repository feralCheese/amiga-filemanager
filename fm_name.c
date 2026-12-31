// fm_name - full names beside the lists. See fm_name.h.
//
// A long name's entry: s[0..25] its beginning, s[26] 0, s[27..30] the
// address of the whole name, s[31] LONG (kept) or LOST.
#include "support/gcc8_c_support.h"
#include "fm_name.h"
#include "fm_sys.h"

#define HEAD 26
#define LONG_NAME 1
#define LOST 2
#define BLOCK 1024

struct fm_nblock {
	struct fm_nblock *next;
	UWORD used;
	char text[BLOCK - 6];
};

static char *take(struct fm_names *in, ULONG n) {
	struct fm_nblock *b;
	if (!in)
		return (char *)fm_mem_alloc(n);
	b = in->first;
	if (!b || b->used + n > sizeof(b->text)) {
		b = (struct fm_nblock *)fm_mem_alloc(sizeof(*b));
		if (!b)
			return 0;
		b->next = in->first;
		b->used = 0;
		in->first = b;
	}
	b->used = (UWORD)(b->used + n);
	return b->text + b->used - n;
}

void fm_name_keep(struct fm_names *in, struct fm_kname *k, const char *name) {
	ULONG n = strlen(name) + 1;
	char *t;
	if (n <= sizeof(k->s)) {
		memcpy(k->s, name, n);
		k->s[31] = 0;
		return;
	}
	memcpy(k->s, name, HEAD);
	k->s[HEAD] = 0;
	t = take(in, n);
	if (!t) {
		k->s[HEAD - 1] = FM_NAME_LOST;
		k->s[31] = LOST;
		return;
	}
	memcpy(t, name, n);
	memcpy(k->s + HEAD + 1, &t, 4);
	k->s[31] = LONG_NAME;
}

const char *fm_name_of(const struct fm_kname *k) {
	const char *t;
	if (k->s[31] != LONG_NAME)
		return k->s;
	memcpy(&t, k->s + HEAD + 1, 4);
	return t;
}

void fm_name_drop(struct fm_kname *k) {
	char *t = (char *)fm_name_of(k);
	if (t != k->s)
		fm_mem_free(t, strlen(t) + 1);
	k->s[0] = k->s[31] = 0;
}

void fm_names_free(struct fm_names *in) {
	while (in->first) {
		struct fm_nblock *b = in->first;
		in->first = b->next;
		fm_mem_free(b, sizeof(*b));
	}
}
