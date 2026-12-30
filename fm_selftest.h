// fm_selftest - on-guest verification runs printed to the CLI.
#pragma once

// Task 2.2: streamed directory iteration + protection bits (RAM:big,
// RAM:bits). Needs DOSBase open and a console.
void fm_selftest_task22(void);

// Task 2.3: copy/move/rename/delete/mkdir via fm_ops, incl. d-bit blocking,
// cross-volume move RAM: <-> DF0: and cancel cleanup. Needs RAM: (see 2.2).
void fm_selftest_task23(void);

// Change lha-provider task 1.1: provider routing for .lha/.lzh paths.
// Needs no files and no RAM:.
void fm_selftest_lha_route(void);

// Change lha-provider task 2.1: LZ5/LZHUF codec (fm_lz5) against an
// embedded raw -lh5- stream (lhasa test vector). Needs no files.
void fm_selftest_lz5(void);

// Change keep-file-dates: dates set, copied, moved, packed and extracted, on
// RAM: and DF0:, and what they cost in time. Writes to DF0:.
void fm_selftest_dates(void);

// FM_SELFTEST=4: feed the user interface from DF0:keys.txt.
void fm_selftest_keys_start(void);
void fm_selftest_keys_end(void);
