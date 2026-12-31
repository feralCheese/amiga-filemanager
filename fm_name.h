// fm_name - full names beside the lists (change memory-and-long-names).
//
// The pane, the tree and the drawer picker hold many entries, so each has
// room for 31 characters of its name. A longer name is kept elsewhere and
// the entry refers to it. fm_name_of() is the only way to read a name: a
// name that was cut could be another object's name.
#pragma once

#include "fm_provider.h"

struct fm_kname {
	char s[32]; // s[31] is 0: the whole name. Else see fm_name.c.
};

// Memory for the long names of one list, taken when the first one comes.
struct fm_names {
	struct fm_nblock *first;
};

// Keep name in k. in: the list's memory, or NULL for a piece of its own,
// which fm_name_drop(k) gives back. Without memory for it, fm_name_of()
// gives a cut name that ends in FM_NAME_LOST, which no path can hold.
void fm_name_keep(struct fm_names *in, struct fm_kname *k, const char *name);
const char *fm_name_of(const struct fm_kname *k);
void fm_name_drop(struct fm_kname *k);
// Give the memory of a list back: its long names are gone.
void fm_names_free(struct fm_names *in);
