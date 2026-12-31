// fm_selftest - on-guest verification for provider tasks, printed to the
// CLI so a screenshot can confirm the result (no UI exists yet).
//
// Task 2.2: checks the fixed handle table on DF0:, then builds RAM:big
// (200 files, every combination of the 7 classic protection bits, varied
// sizes), streams it through the AmigaDOS provider
// while printing progress, and checks every entry against the bits that
// were set and against stat(). Then builds RAM:bits (8 distinct patterns)
// and prints it in List-like form for comparison with C:List.
#include "support/gcc8_c_support.h"
#include "fm_selftest.h"
#include "fm_amigados.h"
#include "fm_ops.h"
#include "fm_sys.h"
#include "fm_provider.h"
#include "fm_zip.h"
#include "fm_lha.h"

#include <exec/types.h>
#include <exec/memory.h>
#include <proto/dos.h>
#include <dos/dos.h>
#include <inline/dos.h>
#include <inline/exec.h>

extern struct ExecBase *SysBase;

#define BIG_COUNT 200
// 1 = also print RAM:bits List-style (verified against C:List in task 2.2).
#define FM_SELFTEST_BITS_LISTING 0
#define AMIGADOS_DENY_BITS 0x0F // r/w/e/d are stored inverted

#if FM_SELFTEST >= 2
// Kept, and written to DF0:result.txt at the end (t-dates.ps1 reads it).
static char out_log[4000];
static int out_len;
#endif

static void out(const char *s) {
	BPTR o = Output();
	if (o)
		Write(o, (STRPTR)s, (unsigned long)strlen(s));
#if FM_SELFTEST >= 2
	while (*s && out_len < (int)sizeof(out_log))
		out_log[out_len++] = *s++;
#endif
}

static void out_num(ULONG v) {
	char b[12];
	int i = 11;
	b[i] = 0;
	do {
		b[--i] = (char)('0' + v % 10);
		v /= 10;
	} while (v && i > 0);
	out(&b[i]);
}

static void out_num_w(ULONG v, int width) {
	ULONG t = v;
	int digits = 1;
	while (t >= 10) {
		t /= 10;
		digits++;
	}
	while (digits++ < width)
		out(" ");
	out_num(v);
}

static void out_2(ULONG v) {
	char b[3] = { (char)('0' + v / 10 % 10), (char)('0' + v % 10), 0 };
	out(b);
}

// "sparwed", positive logic: letter shown = flag present.
static void out_prot(ULONG prot) {
	static const char letters[] = "sparwed";
	char b[8];
	int i;
	for (i = 0; i < 7; i++)
		b[i] = (prot & (1UL << (6 - i))) ? letters[i] : '-';
	b[7] = 0;
	out(b);
}

static void out_date(const struct fm_entry *e) {
	static const char mon[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
	char m[4];
	int k = (e->month - 1) * 3;
	m[0] = mon[k];
	m[1] = mon[k + 1];
	m[2] = mon[k + 2];
	m[3] = 0;
	out_2(e->day);
	out("-");
	out(m);
	out("-");
	out_2(e->year % 100);
	out(" ");
	out_2(e->hour);
	out(":");
	out_2(e->minute);
}

// Builds "<dir>/<prefix><NNN>" into buf.
static void make_name(char *buf, const char *dir, char prefix, int n) {
	int l = 0;
	while (*dir)
		buf[l++] = *dir++;
	buf[l++] = '/';
	buf[l++] = prefix;
	buf[l++] = (char)('0' + n / 100);
	buf[l++] = (char)('0' + n / 10 % 10);
	buf[l++] = (char)('0' + n % 10);
	buf[l] = 0;
}

static int parse_index(const UBYTE *name) {
	if (name[0] != 'f' || name[4] != 0)
		return -1;
	return (name[1] - '0') * 100 + (name[2] - '0') * 10 + (name[3] - '0');
}

// Create a file with `size` bytes and AmigaDOS protection `fibprot`.
static int make_file(const char *path, ULONG size, LONG fibprot) {
	static const char fill[] = "0123456789abcdef";
	BPTR fh = Open((CONST_STRPTR)path, MODE_NEWFILE);
	if (!fh)
		return 0;
	if (size)
		Write(fh, (STRPTR)fill, size);
	Close(fh);
	return SetProtection((CONST_STRPTR)path, fibprot) != 0;
}

// Pattern for file i: all 128 combinations of bits 0-6 (s p a r w e d),
// stored AmigaDOS-style (r/w/e/d set = denied).
static LONG big_fibprot(int i) {
	return (LONG)(i & 0x7F);
}

static ULONG big_size(int i) {
	return (ULONG)(i % 13);
}

static void test_big(void) {
	static UBYTE seen[(BIG_COUNT + 7) / 8];
	char path[40];
	struct fm_entry e, st;
	struct fm_file *d;
	ULONG pool_before[FM_POOL_COUNT];
	ULONG mem_before, mem_after;
	int i, count = 0, prot_bad = 0, size_bad = 0, stat_bad = 0, dup = 0,
	    alien = 0, created = 0;
	LONG r;

	UnLock(CreateDir((CONST_STRPTR)"RAM:big")); // UnLock(0) is a no-op
	for (i = 0; i < BIG_COUNT; i++) {
		make_name(path, "RAM:big", 'f', i);
		created += make_file(path, big_size(i), big_fibprot(i));
	}
	out("task2.2 big: created ");
	out_num((ULONG)created);
	out("\nstream:");

	for (i = 0; i < FM_POOL_COUNT; i++)
		pool_before[i] = fm_pool_used(i);
	memset(seen, 0, sizeof(seen));
	mem_before = AvailMem(MEMF_ANY);

	d = fm_ados_opendir("RAM:big");
	if (!d) {
		out(" opendir failed, IoErr ");
		out_num((ULONG)fm_ados_last_error());
		out("\n");
		return;
	}
	while ((r = fm_ados_readdir(d, &e)) > 0) {
		int idx = parse_index(e.name);
		count++;
		if (count % 25 == 0) { // progressive: printed while streaming
			out(" ");
			out_num((ULONG)count);
		}
		if (idx < 0 || idx >= BIG_COUNT) {
			alien++;
			continue;
		}
		if (seen[idx >> 3] & (1 << (idx & 7)))
			dup++;
		seen[idx >> 3] |= (UBYTE)(1 << (idx & 7));
		if ((e.prot & 0x7F) != ((ULONG)big_fibprot(idx) ^ AMIGADOS_DENY_BITS))
			prot_bad++;
		if (e.size != big_size(idx) || e.is_dir)
			size_bad++;
		make_name(path, "RAM:big", 'f', idx);
		if (fm_ados_stat(path, &st) != 0 || st.prot != e.prot
			|| st.size != e.size)
			stat_bad++;
	}
	fm_ados_closedir(d);
	mem_after = AvailMem(MEMF_ANY);

	out("\ntask2.2 big: ");
	out_num((ULONG)count);
	out(" listed, prot bad=");
	out_num((ULONG)prot_bad);
	out(" size bad=");
	out_num((ULONG)size_bad);
	out(" stat bad=");
	out_num((ULONG)stat_bad);
	out(" dup=");
	out_num((ULONG)dup);
	out(" other=");
	out_num((ULONG)alien);
	out(r < 0 ? " ERR" : "");
	{
		int pool_grew = 0;
		for (i = 0; i < FM_POOL_COUNT; i++)
			if (fm_pool_used(i) != pool_before[i])
				pool_grew = 1;
		out("\ntask2.2 mem: pools ");
		out(pool_grew ? "GREW" : "unchanged");
		out(", free before=");
		out_num(mem_before);
		out(" after=");
		out_num(mem_after);
	}
	out((count == BIG_COUNT && !prot_bad && !size_bad && !stat_bad && !dup
	     && !alien && r == 0) ? "\ntask2.2 big: PASS\n" : "\ntask2.2 big: FAIL\n");
}

// Handle table bound: FM_ADOS_MAX_DIRS opens succeed, the next fails, and
// closing frees the slots again.
static void test_handles(void) {
	struct fm_file *h[FM_ADOS_MAX_DIRS + 1];
	int i, ok = 1;

	for (i = 0; i <= FM_ADOS_MAX_DIRS; i++)
		h[i] = fm_ados_opendir("DF0:");
	for (i = 0; i < FM_ADOS_MAX_DIRS; i++)
		if (!h[i])
			ok = 0;
	if (h[FM_ADOS_MAX_DIRS])
		ok = 0;
	for (i = 0; i <= FM_ADOS_MAX_DIRS; i++)
		if (h[i])
			fm_ados_closedir(h[i]);
	h[0] = fm_ados_opendir("DF0:");
	if (!h[0])
		ok = 0;
	else
		fm_ados_closedir(h[0]);
	if (fm_ados_opendir("DF0:nonexistent"))
		ok = 0;
	out(ok ? "task2.2 handles: PASS\n" : "task2.2 handles: FAIL\n");
}

// Eight distinct patterns for a side-by-side check against C:List.
static void test_bits(void) {
	static const LONG pat[8] = { 0x00, 0x01, 0x0F, 0x10, 0x20, 0x40, 0x05,
				     0x78 };
	char path[40];
	struct fm_entry e;
	struct fm_file *d;
	int i;

	UnLock(CreateDir((CONST_STRPTR)"RAM:bits"));
	for (i = 0; i < 8; i++) {
		make_name(path, "RAM:bits", 'b', i);
		make_file(path, (ULONG)(i * 2), pat[i]);
	}
	out("task2.2 RAM:bits via provider:\n");
	d = fm_ados_opendir("RAM:bits");
	if (!d) {
		out(" opendir failed\n");
		return;
	}
	while (fm_ados_readdir(d, &e) > 0) {
		out(" ");
		out((const char *)e.name);
		out_num_w(e.size, 4);
		out(" ");
		out_prot(e.prot);
		out(" ");
		out_date(&e);
		out("\n");
	}
	fm_ados_closedir(d);
}

// KS1.3 loads the RAM: handler from L:Ram-Handler on first use; the boot
// floppy has none, so RAM: only works once L: points at a disk that does
// (e.g. "assign L: DF1:L").
static int ram_available(const char *who) {
	BPTR ram = Lock((CONST_STRPTR)"RAM:", ACCESS_READ);
	if (!ram) {
		LONG err = IoErr(); // before Write() overwrites it
		out(who);
		out(": RAM: unavailable, IoErr ");
		out_num((ULONG)err);
		out(" (needs L:Ram-Handler)\n");
		return 0;
	}
	UnLock(ram);
	return 1;
}

void fm_selftest_task22(void) {
	if (!DOSBase || !Output())
		return;
	test_handles();
	if (!ram_available("task2.2"))
		return;
	test_big();
#if FM_SELFTEST_BITS_LISTING
	test_bits();
#else
	(void)test_bits;
#endif
}

// ---- task 2.3: file operations ----------------------------------------------

#define T23_SIZE 10000UL // > 2 copy buffers, so a copy takes several steps

static int t23_fails;

static void check(const char *what, int ok, int err) {
	out(ok ? " ok " : " FAIL ");
	out(what);
	if (!ok) {
		out("(");
		if (err < 0) {
			out("-");
			out_num((ULONG)-err);
		} else
			out_num((ULONG)err);
		out(" ");
		out(fm_op_failed_item());
		out(")");
		t23_fails++;
	}
}

static UBYTE pattern(ULONG i, int seed) {
	return (UBYTE)(i * 7 + (ULONG)seed);
}

static const struct fm_provider_ops *P(const char *path) {
	return fm_provider_for_path(path);
}

static int exists(const char *path) {
	struct fm_entry e;
	return P(path)->stat(path, &e) == 0;
}

static ULONG prot_of(const char *path) {
	struct fm_entry e;
	return P(path)->stat(path, &e) == 0 ? e.prot : 0xFFFFFFFFUL;
}

// Write `size` bytes of pattern(seed) through the provider.
static int write_pattern(const char *path, ULONG size, int seed) {
	static UBYTE buf[500];
	struct fm_file *f = P(path)->open(path, FM_OPEN_WRITE);
	ULONG done = 0;

	if (!f)
		return P(path)->error();
	while (done < size) {
		ULONG n = size - done > sizeof(buf) ? sizeof(buf) : size - done, i;
		for (i = 0; i < n; i++)
			buf[i] = pattern(done + i, seed);
		if (P(path)->write(f, buf, n) != (LONG)n) {
			P(path)->close(f);
			return FM_ERR_IO;
		}
		done += n;
	}
	P(path)->close(f);
	return 0;
}

// 1 if the file holds exactly `size` bytes of pattern(seed).
static int verify_pattern(const char *path, ULONG size, int seed) {
	static UBYTE buf[500];
	struct fm_file *f = P(path)->open(path, FM_OPEN_READ);
	ULONG done = 0;
	LONG n;
	int ok = 1;

	if (!f)
		return 0;
	while ((n = P(path)->read(f, buf, sizeof(buf))) > 0) {
		LONG i;
		for (i = 0; i < n; i++)
			if (buf[i] != pattern(done + (ULONG)i, seed))
				ok = 0;
		done += (ULONG)n;
	}
	P(path)->close(f);
	return ok && n == 0 && done == size;
}

static int count_entries(const char *dir) {
	struct fm_entry e;
	struct fm_file *d = P(dir)->opendir(dir);
	int n = 0;
	if (!d)
		return -1;
	while (P(dir)->readdir(d, &e) > 0)
		n++;
	P(dir)->closedir(d);
	return n;
}

struct t23_hook {
	int calls;
	ULONG cancel_after_items; // cancel once this many items are done...
	int cancel;               // ...and the next item is part-way copied
};

static int t23_update(struct fm_progress *p) {
	struct t23_hook *h = (struct t23_hook *)p->user;
	h->calls++;
	// Only mid-file, so the partial-file cleanup path is exercised.
	return h->cancel && p->items_done >= h->cancel_after_items
	       && p->bytes_done > 0 && p->bytes_done < p->bytes_total;
}

// Name clashes (change replace-existing): the hook answers t23_answer and
// counts its questions.
static int t23_answer, t23_asked;
static int t23_clash(struct fm_progress *p, const char *dst,
		     const struct fm_entry *src, const struct fm_entry *old) {
	(void)p;
	(void)dst;
	(void)src;
	(void)old;
	t23_asked++;
	return t23_answer;
}

static void t23_clash_pr(struct fm_progress *pr, int answer) {
	memset(pr, 0, sizeof(*pr));
	pr->clash = t23_clash;
	t23_answer = answer;
	t23_asked = 0;
}

static void t23_line(const char *title) {
	out("\nt23 ");
	out(title);
	out(":");
}

void fm_selftest_task23(void) {
	struct fm_progress pr;
	struct t23_hook hook;
	ULONG want;
	int r, i;

	if (!DOSBase || !Output() || !ram_available("task2.3"))
		return;
	if (!fm_ops_init()) {
		out("task2.3: no copy buffer\n");
		return;
	}
	t23_fails = 0;
	fm_op_delete("RAM:t23", 1, 0); // leftovers from an earlier run
	fm_op_delete("DF0:a23", 1, 0);
	fm_op_delete("DF0:e23", 1, 0);

	// mkdir, read/write round trip, protection-checked open.
	t23_line("basic");
	r = fm_op_mkdir("RAM:t23");
	check("mkdir", r == 0, r);
	r = fm_op_mkdir("RAM:t23");
	check("mkdir-exists", r == FM_ERR_EXISTS, r);
	fm_op_mkdir("RAM:t23/sub");
	r = write_pattern("RAM:t23/a", T23_SIZE, 1);
	check("write", r == 0, r);
	check("read", verify_pattern("RAM:t23/a", T23_SIZE, 1), 0);
	write_pattern("RAM:t23/b", 10, 2);
	P("RAM:t23/b")->set_prot("RAM:t23/b", FM_PROT_READ, 0, FM_PROT_READ);
	check("r-bit", !P("RAM:t23/b")->open("RAM:t23/b", FM_OPEN_READ)
	      && P("RAM:t23/b")->error() == FM_ERR_PROT, 0);
	P("RAM:t23/b")->set_prot("RAM:t23/b", FM_PROT_ALL, FM_PROT_READ,
				 FM_PROT_WRITE);
	check("w-bit", !P("RAM:t23/b")->open("RAM:t23/b", FM_OPEN_WRITE)
	      && P("RAM:t23/b")->error() == FM_ERR_PROT, 0);

	// Copy preserves data + every protection bit, reports progress.
	t23_line("copy");
	P("RAM:t23/a")->set_prot("RAM:t23/a", FM_PROT_ALL,
				 FM_PROT_SCRIPT | FM_PROT_ARCHIVE,
				 FM_PROT_EXECUTE);
	want = prot_of("RAM:t23/a");
	memset(&pr, 0, sizeof(pr));
	memset(&hook, 0, sizeof(hook));
	pr.update = t23_update;
	pr.user = &hook;
	r = fm_op_copy("RAM:t23/a", "RAM:t23/sub/a", &pr);
	check("file", r == 0, r);
	check("data", verify_pattern("RAM:t23/sub/a", T23_SIZE, 1), 0);
	check("prot", prot_of("RAM:t23/sub/a") == want, 0);
	check("progress", hook.calls >= 4 && pr.bytes_done == T23_SIZE
	      && pr.items_done == 1, hook.calls);
	r = fm_op_copy("RAM:t23/a", "RAM:t23/sub/a", 0);
	check("no-overwrite", r == FM_ERR_EXISTS, r);
	r = fm_op_copy("RAM:t23/sub", "RAM:t23/sub2", 0);
	check("tree", r == 0 && verify_pattern("RAM:t23/sub2/a", T23_SIZE, 1)
	      && prot_of("RAM:t23/sub2/a") == want, r);
	r = fm_op_copy("RAM:t23/sub", "RAM:t23/sub/x", 0);
	check("into-self", r == FM_ERR_NOTSUP, r);

	// Rename within a volume.
	t23_line("rename");
	r = fm_op_rename("RAM:t23/sub2", "RAM:t23/sub3");
	check("dir", r == 0 && !exists("RAM:t23/sub2")
	      && exists("RAM:t23/sub3/a"), r);

	// Delete honours the d bit (file, and file inside a directory).
	t23_line("delete");
	write_pattern("RAM:t23/c", 10, 3);
	P("RAM:t23/c")->set_prot("RAM:t23/c", FM_PROT_DELETE, 0,
				 FM_PROT_DELETE);
	r = fm_op_delete("RAM:t23/c", 0, 0);
	check("d-bit-blocks", r == FM_ERR_PROT && exists("RAM:t23/c"), r);
	P("RAM:t23/sub3/a")->set_prot("RAM:t23/sub3/a", FM_PROT_DELETE, 0,
				      FM_PROT_DELETE);
	r = fm_op_delete("RAM:t23/sub3", 0, 0);
	check("tree-blocks", r == FM_ERR_PROT && exists("RAM:t23/sub3/a"), r);
	r = fm_op_delete("RAM:t23/sub3", 1, 0);
	check("force", r == 0 && !exists("RAM:t23/sub3"), r);
	r = fm_op_delete("RAM:t23/b", 0, 0);
	check("file", r == 0 && !exists("RAM:t23/b"), r);

	// Cross-volume move RAM: <-> DF0: (copy + delete), and a d-protected
	// source that must not be copied at all.
	t23_line("xvol move");
	r = fm_op_move("RAM:t23/sub/a", "DF0:a23", 0);
	check("to-DF0", r == 0 && !exists("RAM:t23/sub/a")
	      && verify_pattern("DF0:a23", T23_SIZE, 1)
	      && prot_of("DF0:a23") == want, r);
	r = fm_op_move("DF0:a23", "RAM:t23/back", 0);
	check("back", r == 0 && !exists("DF0:a23")
	      && verify_pattern("RAM:t23/back", T23_SIZE, 1)
	      && prot_of("RAM:t23/back") == want, r);
	r = fm_op_move("RAM:t23/c", "DF0:e23", 0);
	check("d-bit-blocks", r == FM_ERR_PROT && exists("RAM:t23/c")
	      && !exists("DF0:e23"), r);

	// Cancel a 5-file directory copy once 3 files are done: those stay,
	// the partial 4th is removed.
	t23_line("cancel");
	fm_op_mkdir("RAM:t23/m");
	for (i = 0; i < 5; i++) {
		char path[24];
		make_name(path, "RAM:t23/m", 'f', i);
		write_pattern(path, T23_SIZE, i);
	}
	memset(&pr, 0, sizeof(pr));
	memset(&hook, 0, sizeof(hook));
	hook.cancel = 1;
	hook.cancel_after_items = 3;
	pr.update = t23_update;
	pr.user = &hook;
	r = fm_op_copy("RAM:t23/m", "RAM:t23/m2", &pr);
	check("stops", r == FM_ERR_CANCEL, r);
	check("3-kept", count_entries("RAM:t23/m2") == 3,
	      count_entries("RAM:t23/m2"));
	check("source-intact", count_entries("RAM:t23/m") == 5, 0);

	// Replace, skip, cancel; drawers merge (change replace-existing).
	t23_line("replace");
	write_pattern("RAM:t23/n", T23_SIZE, 7);
	write_pattern("RAM:t23/o", T23_SIZE, 8);
	t23_clash_pr(&pr, FM_CLASH_SKIP);
	r = fm_op_copy("RAM:t23/n", "RAM:t23/o", &pr);
	check("skip", r == FM_SKIPPED && pr.skipped == 1 && t23_asked == 1
	      && verify_pattern("RAM:t23/o", T23_SIZE, 8), r);
	t23_clash_pr(&pr, FM_CLASH_CANCEL);
	r = fm_op_copy("RAM:t23/n", "RAM:t23/o", &pr);
	check("cancel", r == FM_ERR_CANCEL
	      && verify_pattern("RAM:t23/o", T23_SIZE, 8), r);
	t23_clash_pr(&pr, FM_CLASH_REPLACE);
	r = fm_op_copy("RAM:t23/n", "RAM:t23/o", &pr);
	check("copy", r == 0 && verify_pattern("RAM:t23/o", T23_SIZE, 7)
	      && !exists("RAM:t23/FileManager.tmp0"), r);
	P("RAM:t23/o")->set_prot("RAM:t23/o", FM_PROT_DELETE, 0, FM_PROT_DELETE);
	t23_clash_pr(&pr, FM_CLASH_REPLACE);
	r = fm_op_copy("RAM:t23/m/f000", "RAM:t23/o", &pr);
	check("d-bit-kept", r == FM_SKIPPED && t23_asked == 0
	      && pr.skip_err == FM_ERR_PROT
	      && verify_pattern("RAM:t23/o", T23_SIZE, 7), r);
	P("RAM:t23/o")->set_prot("RAM:t23/o", FM_PROT_DELETE, FM_PROT_DELETE, 0);
	write_pattern("RAM:t23/p", T23_SIZE, 9); // move onto o, same volume
	t23_clash_pr(&pr, FM_CLASH_REPLACE);
	r = fm_op_move("RAM:t23/p", "RAM:t23/o", &pr);
	check("move", r == 0 && !exists("RAM:t23/p")
	      && verify_pattern("RAM:t23/o", T23_SIZE, 9)
	      && !exists("RAM:t23/FileManager.tmp0"), r);
	// m holds f000-f004, m2 f000-f002 (the cancel above). Copy merges: 3 asked.
	t23_clash_pr(&pr, FM_CLASH_REPLACE);
	r = fm_op_copy("RAM:t23/m", "RAM:t23/m2", &pr);
	check("merge-copy", r == 0 && t23_asked == 3
	      && count_entries("RAM:t23/m2") == 5
	      && count_entries("RAM:t23/m") == 5, r);
	// Move merges m into m3 (holding f001): f001 is skipped and stays in m.
	fm_op_mkdir("RAM:t23/m3");
	write_pattern("RAM:t23/m3/f001", 10, 5);
	t23_clash_pr(&pr, FM_CLASH_SKIP);
	r = fm_op_move("RAM:t23/m", "RAM:t23/m3", &pr);
	check("merge-move", r == 0 && t23_asked == 1 && pr.skipped == 1
	      && count_entries("RAM:t23/m") == 1 && exists("RAM:t23/m/f001")
	      && count_entries("RAM:t23/m3") == 5
	      && verify_pattern("RAM:t23/m3/f001", 10, 5), r);
	// Then all of m goes: the drawer goes too.
	t23_clash_pr(&pr, FM_CLASH_REPLACE);
	r = fm_op_move("RAM:t23/m", "RAM:t23/m3", &pr);
	check("merge-all", r == 0 && !exists("RAM:t23/m")
	      && count_entries("RAM:t23/m3") == 5, r);
	// Another volume: replace DF0:o23 by a move from RAM:.
	write_pattern("DF0:o23", 10, 1);
	t23_clash_pr(&pr, FM_CLASH_REPLACE);
	r = fm_op_move("RAM:t23/o", "DF0:o23", &pr);
	check("xvol", r == 0 && !exists("RAM:t23/o")
	      && verify_pattern("DF0:o23", T23_SIZE, 9)
	      && !exists("DF0:FileManager.tmp0"), r);
	fm_op_delete("DF0:o23", 1, 0);

	r = fm_op_delete("RAM:t23", 1, 0);
	t23_line("cleanup");
	check("tree", r == 0 && !exists("RAM:t23"), r);
	out(t23_fails ? "\ntask2.3: FAIL\n" : "\ntask2.3: PASS\n");
}

// ---- change lha-provider, task 1.1: provider registration and routing -----
// No files are needed. Always: fm_lha_ops is registered and appears in the
// provider list. Once FM_LHA_READY (task 5.1): locations inside an unknown
// "X.lha/" are claimed (copying into it would create the archive), ".LZH/"
// too, while the archive FILE "X.lha" stays with its drawer's provider (the
// AmigaDOS default), as "X.zip" does; ".zip/" goes to zip, anything else to
// the default. While claims() is dormant, .lha/.lzh must keep routing
// exactly as before. The CLI print lets a screenshot confirm the wiring.

void fm_selftest_lha_route(void) {
	const struct fm_provider_ops *list[FM_MAX_PROVIDERS];
	int n = fm_provider_list(list, FM_MAX_PROVIDERS);
	int registered = 0, i;

	if (!DOSBase || !Output())
		return;
	for (i = 0; i < n; i++)
		if (list[i] == &fm_lha_ops)
			registered = 1;
	out(registered ? "lha.route: registered" : "lha.route: NOT REGISTERED");
	if (!registered) {
		out(" FAIL\n");
		return;
	}
	if (!FM_LHA_READY) {
		// Dormant claims: every path keeps its pre-lha provider.
		const struct fm_provider_ops *p = fm_provider_for_path("DF0:x.lha");
		out(", claims dormant -> ");
		out(p && !p->claims ? "amigados default\nlha.route: PASS\n"
				    : "WRONG PROVIDER\nlha.route: FAIL\n");
		return;
	}
	{
		static const struct {
			const char *path;
			const struct fm_provider_ops *want;
		} cases[] = {
			{ "DF0:x.lha/", &fm_lha_ops },
			{ "DF0:x.LZH/inner", &fm_lha_ops },
			{ "DF0:dir/Sub.Games.lha/a/b", &fm_lha_ops },
			{ "DF0:x.zip/", &fm_zip_ops },
			{ "DF0:x.lha", 0 }, // the file itself: its drawer's provider
			{ "DF0:x.zip", 0 },
			{ "DF0:x.txt", 0 }, // the default provider (amigados)
			{ "DF0:drawer.lhh/a", 0 },
		};
		int bad = 0;

		out(":\n");
		for (i = 0; i < (int)(sizeof(cases) / sizeof(cases[0])); i++) {
			const struct fm_provider_ops *p =
				fm_provider_for_path(cases[i].path);
			int ok;
			// want==0 means "not zip, not lha" (the amigados
			// default): any provider without claims() qualifies.
			if (cases[i].want)
				ok = (p == cases[i].want);
			else
				ok = (p && !p->claims);
			bad += !ok;
			out(ok ? " ok " : " FAIL ");
			out(cases[i].path);
		}
		out(bad ? "\nlha.route: FAIL\n" : "\nlha.route: PASS\n");
	}
}

// ---- change lha-provider, task 2.1: LZ5 codec (fm_lz5) --------------------
// Raw -lh5- stream from the lhasa test suite (test/compressed/lh5.bin,
// generated into fm_lz5vec.h): 18092 bytes of output, CRC32 0x4E46F4A1.
// Checks: decode length, FNV-1a hash of the output, chunk-independence
// (512-byte feeds vs 1-byte feeds must produce identical bytes - refill
// mid-tree/mid-block must not disturb decoding), and a truncated stream
// failing cleanly instead of hanging.

#include "fm_lz5.h"
#include "fm_lz5vec.h"

struct lsrc {
	const UBYTE *p;
	ULONG left;
	ULONG chunk;
};

// Byte loop, not fm_selftest's memcpy: that one only copies src > dst,
// which matters if a source ever overlaps its destination.
static int lsrc_feed(void *ctx, UBYTE *dst, ULONG want) {
	struct lsrc *s = (struct lsrc *)ctx;
	ULONG n = s->left < want ? s->left : want;
	ULONG i;

	n = n < s->chunk ? n : s->chunk;
	for (i = 0; i < n; i++)
		dst[i] = s->p[i];
	s->p += n;
	s->left -= n;
	return (int)n;
}

static ULONG fnv1a(const UBYTE *b, ULONG n) {
	ULONG h = 2166136261UL;

	while (n--)
		h = (h ^ *b++) * 16777619UL;
	return h;
}

// Decode the whole vector: source fed in pieces of chunk bytes, output
// asked for in pieces of out bytes. Returns the bytes decoded.
static ULONG lz5_pass(struct fm_lz5 *dec, UBYTE *ring, UBYTE *data,
		      ULONG in_len, ULONG chunk, ULONG out) {
	static struct lsrc src;
	ULONG got = 0;

	src.p = fm_lz5vec_data;
	src.left = in_len;
	src.chunk = chunk;
	fm_lz5_begin(dec, lsrc_feed, &src, ring, 13, 4); // -lh5-: 8K history
	while (got < (ULONG)fm_lz5vec_usize) {
		ULONG w = (ULONG)fm_lz5vec_usize - got;
		int r = fm_lz5_run(dec, data + got, w > out ? out : w);

		if (r <= 0)
			break;
		got += (ULONG)r;
	}
	return got;
}

void fm_selftest_lz5(void) {
	static UBYTE ring[1 << 13];
	static UBYTE data[fm_lz5vec_usize];
	static struct fm_lz5 dec; // ~2.9K: not on the stack
	ULONG got;
	int bad = 0, ok;

	if (!DOSBase || !Output())
		return;
	// 512-byte source chunks (the provider window), whole output.
	got = lz5_pass(&dec, ring, data, fm_lz5vec_n, 512, fm_lz5vec_usize);
	ok = got == (ULONG)fm_lz5vec_usize
	     && fnv1a(data, fm_lz5vec_usize) == fm_lz5vec_fnv;
	bad += !ok;
	out(ok ? "lz5.512: ok\n" : "lz5.512: FAIL\n");
	// 1-byte source chunks (refills mid-code) and 7-byte output requests
	// (matches straddle calls): the same bytes.
	memset(data, 0, sizeof(data));
	got = lz5_pass(&dec, ring, data, fm_lz5vec_n, 1, 7);
	ok = got == (ULONG)fm_lz5vec_usize
	     && fnv1a(data, fm_lz5vec_usize) == fm_lz5vec_fnv;
	bad += !ok;
	out(ok ? "lz5.1byte: ok\n" : "lz5.1byte: FAIL\n");
	// A truncated stream must stop short (or fail), never hang or overrun.
	got = lz5_pass(&dec, ring, data, fm_lz5vec_n / 2, 512, fm_lz5vec_usize);
	ok = got < (ULONG)fm_lz5vec_usize;
	bad += !ok;
	out(ok ? "lz5.truncated: ok\n" : "lz5.truncated: FAIL\n");
	out(bad ? "lz5.codec: FAIL\n" : "lz5.codec: PASS\n");
}

// ---- change keep-file-dates -------------------------------------------------
// (And keep-file-comments.) FM_SELFTEST=2 runs only this and exits
// (tools/tests/t-dates.ps1). Prints
// one line per group and every failure. Leaves DF0:src, DF0:Test.zip and
// DF0:Test.lha for tools/tests/check-pack.py and check-lha-adf.py --dates.

struct day { UWORD y; UBYTE mo, d, h, mi, s; };

static void set_day(struct fm_entry *e, const struct day *t) {
	memset(e, 0, sizeof(*e));
	e->year = t->y;
	e->month = t->mo;
	e->day = t->d;
	e->hour = t->h;
	e->minute = t->mi;
	e->second = t->s;
}

// What the file system itself holds, not through fm_amigados's conversion.
static int raw_stamp(const char *path, struct DateStamp *ds) {
	static struct FileInfoBlock fib __attribute__((aligned(4)));
	BPTR l = Lock((CONST_STRPTR)path, ACCESS_READ);
	int ok = l && Examine(l, &fib);
	if (l)
		UnLock(l);
	*ds = fib.fib_Date;
	return ok;
}

static int seed(const char *path, const struct day *t) {
	struct fm_entry e;
	set_day(&e, t);
	return P(path)->set_date(path, &e);
}

// The date of path is t; slack 1 = the odd second an archive drops.
static int is_day(const char *path, const struct day *t, int slack) {
	struct fm_entry e;
	return P(path)->stat(path, &e) == 0 && e.year == t->y
	       && e.month == t->mo && e.day == t->d && e.hour == t->h
	       && e.minute == t->mi
	       && (e.second == t->s || (slack && e.second == (t->s & ~1)));
}

// Written within the last two minutes, by the file system's own date.
static int is_now(const char *path) {
	struct DateStamp a, n;
	DateStamp(&n);
	return raw_stamp(path, &a)
	       && (n.ds_Days - a.ds_Days) * 1440 + n.ds_Minute - a.ds_Minute <= 2
	       && (n.ds_Days - a.ds_Days) * 1440 + n.ds_Minute >= a.ds_Minute;
}

// Quiet unless it fails.
static int dt_n, dt_bad;
static void expect(const char *what, int ok, int err) {
	dt_n++;
	if (!ok) {
		dt_bad++;
		check(what, 0, err);
	}
}
static void dt_group(const char *name) {
	static int n0, bad0;
	static const char *cur;
	if (cur) {
		out(dt_bad == bad0 ? " PASS " : " FAIL ");
		out_num((ULONG)(dt_n - n0));
		out(" checks\n");
	}
	cur = name;
	n0 = dt_n;
	bad0 = dt_bad;
	if (name) {
		out("dates ");
		out(name);
		out(":");
	}
}

// "RAM:dt/refuse..." cannot set dates, "RAM:dt/nodate..." knows none: the
// AmigaDOS provider with one thing changed.
static struct fm_provider_ops odd_ops;
static int odd_claims(const char *p) {
	static const char a[] = "RAM:dt/refuse", b[] = "RAM:dt/nodate";
	int i;
	for (i = 0; i < 13 && p[i] == a[i]; i++)
		;
	if (i == 13)
		return 100;
	for (i = 0; i < 13 && p[i] == b[i]; i++)
		;
	return i == 13 ? 100 : 0;
}
static int odd_set_comment(const char *path, const char *text) {
	(void)path;
	(void)text;
	return FM_ERR_NOTSUP;
}
static int odd_set_date(const char *path, const struct fm_entry *e) {
	(void)path;
	(void)e;
	return FM_ERR_NOTSUP;
}
static int odd_stat(const char *path, struct fm_entry *e) {
	int r = fm_ados_stat(path, e);
	if (path[7] == 'n')
		e->year = e->month = e->day = 0;
	return r;
}

static const struct day d91 = { 1991, 3, 12, 14, 5, 31 };
static const struct day d94 = { 1994, 11, 2, 23, 59, 58 };
static const struct day d92 = { 1992, 2, 29, 0, 0, 1 };
static const struct day d78 = { 1978, 1, 1, 0, 3, 7 };

static void path2(char *b, const char *root, const char *rest) {
	while (*root)
		*b++ = *root++;
	while ((*b++ = *rest++))
		;
}

// ---- comments (change keep-file-comments) ----
static char c79[FM_MAX_COMMENT]; // the longest AmigaDOS takes
#define C_FILE "Final version, do not edit"
#define C_BOX  "drawer note"

static int note(const char *path, const char *text) {
	return P(path)->set_comment(path, text);
}

static int has_note(const char *path, const char *text) {
	char b[FM_MAX_COMMENT];
	int i = 0;
	if (P(path)->get_comment(path, b))
		return 0;
	while (b[i] && b[i] == text[i])
		i++;
	return b[i] == text[i];
}

// The comments of a copy of DF0:src (see fm_selftest_dates).
static int src_notes(const char *root) {
	static const char *const rel[6] = { "", "/f91", "/f94", "/f78", "/sub",
					    "/sub/f94" };
	const char *want[6] = { C_BOX, C_FILE, "p", "", c79, "c" };
	char p[60];
	int i;
	for (i = 0; i < 6; i++) {
		path2(p, root, rel[i]);
		if (!has_note(p, want[i])) {
			out(" [");
			out(p);
			out("]");
			return 0;
		}
	}
	return 1;
}

// SetComment on one file system: lengths, date and bits undisturbed.
static void cm_system(const char *root) {
	char f[40], d[40], m[40];
	int r, k;

	path2(f, root, "cm1");
	path2(d, root, "cmdir");
	path2(m, root, "cm2");
	fm_op_delete(f, 1, 0);
	fm_op_delete(m, 1, 0);
	fm_op_delete(d, 1, 0);
	write_pattern(f, 700, 1);
	fm_op_mkdir(d);
	for (k = 0; k < 2; k++) {
		const char *p = k ? d : f;
		expect("none", has_note(p, ""), k);
		seed(p, &d91);
		r = note(p, "short");
		expect("short", r == 0 && has_note(p, "short"), r);
		out(is_day(p, &d91, 0) ? " date kept," : " date CHANGED,");
		r = note(p, c79);
		expect("79", r == 0 && has_note(p, c79), r);
		r = note(p, "");
		expect("empty", r == 0 && has_note(p, ""), r);
	}
	expect("data", verify_pattern(f, 700, 1), 0);
	fm_ados_set_prot(f, FM_PROT_ALL, 0, FM_PROT_WRITE | FM_PROT_DELETE);
	r = note(f, "locked");
	out(r == 0 && has_note(f, "locked") ? " w/d clear: taken,"
					    : " w/d clear: REFUSED,");
	expect("bits", !(prot_of(f) & (FM_PROT_WRITE | FM_PROT_DELETE)), 0);
	fm_ados_set_prot(f, FM_PROT_ALL, FM_PROT_ALL, 0);
	note(f, c79);
	r = fm_op_move(f, m, 0); // a rename
	expect("move", r == 0 && has_note(m, c79), r);
	fm_op_delete(m, 1, 0);
	fm_op_delete(d, 1, 0);
}

static void cm_clash(void) {
	struct fm_progress pr;
	int r;

	// Replace: with -> without, without -> with.
	write_pattern("RAM:dt/n1", 50, 5);
	write_pattern("RAM:dt/n2", 60, 6);
	note("RAM:dt/n2", "old one's");
	t23_clash_pr(&pr, FM_CLASH_REPLACE);
	r = fm_op_copy("RAM:dt/n1", "RAM:dt/n2", &pr);
	expect("replace-none", r == 0 && has_note("RAM:dt/n2", "")
	       && verify_pattern("RAM:dt/n2", 50, 5), r);
	note("RAM:dt/n1", "new one's");
	t23_clash_pr(&pr, FM_CLASH_REPLACE);
	r = fm_op_copy("RAM:dt/n1", "RAM:dt/n2", &pr);
	expect("replace", r == 0 && has_note("RAM:dt/n2", "new one's")
	       && pr.comments_lost == 0, r);
	// A drawer merged into keeps its own.
	fm_op_mkdir("RAM:dt/m2");
	note("RAM:dt/m2", "mine");
	t23_clash_pr(&pr, FM_CLASH_REPLACE);
	r = fm_op_copy("DF0:src", "RAM:dt/m2", &pr);
	expect("merge", r == 0 && has_note("RAM:dt/m2", "mine")
	       && has_note("RAM:dt/m2/f91", C_FILE)
	       && has_note("RAM:dt/m2/sub", c79), r);
	// Refused: three files moved, two with comments: 2 counted, no error.
	memset(&pr, 0, sizeof(pr));
	fm_op_mkdir("RAM:dt/m3");
	write_pattern("RAM:dt/m3/a", 50, 1);
	write_pattern("RAM:dt/m3/b", 50, 2);
	write_pattern("RAM:dt/m3/c", 50, 3);
	note("RAM:dt/m3/a", "one");
	note("RAM:dt/m3/c", "two");
	r = fm_op_copy("RAM:dt/m3", "RAM:dt/refuse3", &pr);
	expect("refused", r == 0 && pr.comments_lost == 2
	       && count_entries("RAM:dt/refuse3") == 3
	       && has_note("RAM:dt/refuse3/a", ""), (int)pr.comments_lost);
}

// Fixtures (tools/tests/make-note-fixtures.py) copied out of an archive.
static void cm_read(const char *arch) {
	char a[60];
	int r;
	fm_op_delete("RAM:dt/fx", 1, 0);
	path2(a, arch, "box");
	r = fm_op_copy(a, "RAM:dt/fx", 0);
	expect(arch, r == 0 && has_note("RAM:dt/fx", C_BOX)
	       && has_note("RAM:dt/fx/a", C_FILE)
	       && has_note("RAM:dt/fx/plain", "")
	       && has_note("RAM:dt/fx/long", c79)
	       && count_entries("RAM:dt/fx") == 3, r);
}

// The packet on one file system: a file, a drawer, a protected file; then
// moves within the volume.
static void dt_packet(const char *root) {
	static const struct { struct day t; LONG days, min, tick; } conv[] = {
		{ { 1978, 1, 1, 0, 0, 0 }, 0, 0, 0 },
		{ { 1991, 3, 12, 14, 5, 31 }, 4818, 845, 1550 },
		{ { 1992, 2, 29, 23, 59, 59 }, 5172, 1439, 2950 },
		{ { 1999, 12, 31, 12, 0, 0 }, 8034, 720, 0 },
		{ { 2000, 1, 1, 0, 0, 30 }, 8035, 0, 1500 },
		{ { 2000, 3, 1, 1, 1, 1 }, 8095, 61, 50 },
		{ { 1975, 6, 15, 10, 10, 10 }, 0, 0, 0 }, // before AmigaDOS
	};
	char f[40], d[40], m[40], in[40];
	struct DateStamp ds = { 0, 0, 0 };
	ULONG prot;
	int i, r;

	path2(f, root, "dt1");
	path2(d, root, "dtdir");
	path2(in, root, "dtdir/x");
	path2(m, root, "dtdir2");
	fm_op_delete(m, 1, 0);
	fm_op_delete(d, 1, 0);
	fm_op_delete(f, 1, 0);
	r = write_pattern(f, 700, 1);
	expect("write", r == 0, r);
	for (i = 0; i < (int)(sizeof(conv) / sizeof(conv[0])); i++) {
		r = seed(f, &conv[i].t);
		expect("set", r == 0, r ? (int)fm_ados_last_error() : 0);
		expect("raw", raw_stamp(f, &ds) && ds.ds_Days == conv[i].days
		       && ds.ds_Minute == conv[i].min
		       && ds.ds_Tick == conv[i].tick, (int)ds.ds_Days);
		if (i < 6)
			expect("back", is_day(f, &conv[i].t, 0), i);
	}
	expect("data", verify_pattern(f, 700, 1), 0);
	// Clear w and d, set s p a h: the date is accepted, the bits stay.
	fm_ados_set_prot(f, FM_PROT_ALL, FM_PROT_ALL,
			 FM_PROT_WRITE | FM_PROT_DELETE);
	fm_ados_set_prot(f, FM_PROT_WRITE | FM_PROT_DELETE, 0,
			 FM_PROT_WRITE | FM_PROT_DELETE);
	prot = prot_of(f);
	r = seed(f, &d91);
	expect("protected", r == 0 && is_day(f, &d91, 0), r);
	expect("bits-kept", prot_of(f) == prot
	       && !(prot & (FM_PROT_WRITE | FM_PROT_DELETE)), (int)prot);
	fm_ados_set_prot(f, FM_PROT_ALL, FM_PROT_ALL, 0);
	expect("prot-keeps-date", is_day(f, &d91, 0), 0);
	// A drawer, and a file in it.
	fm_op_mkdir(d);
	write_pattern(in, 10, 2);
	r = seed(in, &d92);
	expect("inner", r == 0 && is_day(in, &d92, 0), r);
	r = seed(d, &d94);
	expect("drawer", r == 0 && is_day(d, &d94, 0), r);
	// A move within the volume is a rename.
	r = fm_op_move(d, m, 0);
	expect("move-drawer", r == 0 && is_day(m, &d94, 0), r);
	path2(in, root, "dtdir2/y");
	r = fm_op_move(f, in, 0);
	expect("move-file", r == 0 && is_day(in, &d91, 0), r);
	fm_op_delete(m, 1, 0);
}

// Copy dir's entries out of an archive on DF0: the dates are the listing's.
static void dt_extract(const char *arch) {
	struct fm_file *d = P(arch)->opendir(arch);
	struct fm_entry e;
	int r, n = 0;

	expect("open", d != 0, 0);
	if (!d)
		return;
	while (n < 4 && P(arch)->readdir(d, &e) > 0) {
		char s[FM_MAX_PATH];
		struct day t;
		if (e.is_dir)
			continue;
		n++;
		t.y = e.year;
		t.mo = e.month;
		t.d = e.day;
		t.h = e.hour;
		t.mi = e.minute;
		t.s = e.second;
		fm_path_join(s, arch, (const char *)e.name);
		fm_op_delete("RAM:dt/x", 1, 0);
		r = fm_op_copy(s, "RAM:dt/x", 0);
		expect("extract", r == 0 && t.y >= 1980 && t.mo
		       && is_day("RAM:dt/x", &t, 0), r);
	}
	P(arch)->closedir(d);
	expect("entries", n > 0, n);
}

static void dt_pack(const char *root, const char *file) {
	static const struct day d80 = { 1980, 1, 1, 0, 0, 0 };
	char a[60];
	int r;

	fm_op_delete(file, 1, 0);
	r = fm_op_mkdir(root);
	path2(a, root, "src");
	if (!r)
		r = fm_op_copy("DF0:src", a, 0);
	expect("pack", r == 0, r);
	r = fm_op_flush(r, 0);
	expect("flush", r == 0, r);
	{
		ULONG n = 0;
		r = fm_op_test(root, &n, 0);
		expect("test", r == 0 && n == 4, r);
	}
	path2(a, root, "src/f91");
	expect("in-91", is_day(a, &d91, 1), 0);
	path2(a, root, "src/f78");
	expect("in-78", is_day(a, &d80, 0), 0);
	path2(a, root, "src/sub");
	expect("in-sub", is_day(a, &d92, 1), 0);
	fm_op_delete("RAM:dt/un", 1, 0);
	path2(a, root, "src");
	expect("in-notes", src_notes(a), 0);
	r = fm_op_copy(a, "RAM:dt/un", 0);
	expect("notes", src_notes("RAM:dt/un"), 0);
	expect("prot", prot_of("RAM:dt/un/f94") == prot_of("DF0:src/f94"), 0);
	expect("unpack", r == 0 && is_day("RAM:dt/un", &d91, 1)
	       && is_day("RAM:dt/un/f91", &d91, 1)
	       && is_day("RAM:dt/un/f94", &d94, 0)
	       && is_day("RAM:dt/un/f78", &d80, 0)
	       && is_day("RAM:dt/un/sub", &d92, 1)
	       && is_day("RAM:dt/un/sub/f94", &d94, 0), r);
}

// A host folder (WinUAE's PC0:), where there is one: the copy works and
// raises no error whether or not that file system takes dates.
static void dt_host(void) {
	struct fm_progress pr;
	APTR old = fm_sys_quiet();
	BPTR l = Lock((CONST_STRPTR)"PC0:", ACCESS_READ);
	int r;
	fm_sys_loud(old);
	if (!l)
		return;
	UnLock(l);
	dt_group("PC0:");
	fm_op_delete("PC0:dt-tmp", 1, 0);
	memset(&pr, 0, sizeof(pr));
	r = fm_op_copy("DF0:src", "PC0:dt-tmp", &pr);
	expect("copy", r == 0 && verify_pattern("PC0:dt-tmp/f91", T23_SIZE, 1), r);
	out(is_day("PC0:dt-tmp/f91", &d91, 0) ? " file date kept," : " file date NOT kept,");
	out(is_day("PC0:dt-tmp/sub", &d92, 0) ? " drawer date kept," : " drawer date NOT kept,");
	out(src_notes("PC0:dt-tmp") ? " comments kept," : " comments NOT kept,");
	{
		char t[FM_MAX_COMMENT];
		P("PC0:")->get_comment("PC0:dt-tmp/sub", t);
		out(" 79 characters came back as ");
		out_num((ULONG)strlen(t));
		out(",");
	}
	out(" lost=");
	out_num(pr.comments_lost);
	r = fm_op_delete("PC0:dt-tmp", 1, 0);
	expect("clean", r == 0, r);
}

// FM_SELFTEST=3 (t-dates.ps1 -Time): what dates and comments cost. 20 files
// of 300 bytes RAM: -> DF0:, in 1/50 s, on three kinds of copy: neither (a
// provider that sets no dates), dates, dates and comments. The first copy
// after a boot is slower whatever it does, so one is thrown away, and the
// kinds are run forwards and backwards.
static int timing_claims(const char *p) {
	static const char a[] = "DF0:t2x";
	int i;
	for (i = 0; i < 7 && p[i] == a[i]; i++)
		;
	return i == 7 ? 100 : 0;
}

static void dt_timing(void) {
	static const UBYTE order[7] = { 1, 0, 1, 2, 2, 1, 0 };
	static struct fm_provider_ops nodate;
	struct DateStamp a, b;
	char n[40];
	int i, k, r;

	nodate = fm_amigados_ops;
	nodate.claims = timing_claims;
	nodate.set_date = 0;
	fm_provider_register(&nodate);
	fm_op_mkdir("RAM:dt/t20");
	for (i = 0; i < 20; i++) {
		make_name(n, "RAM:dt/t20", 'f', i);
		write_pattern(n, 300, i);
	}
	for (k = 0; k < 7; k++) {
		const char *to = order[k] ? "DF0:t20" : "DF0:t2x";
		for (i = 0; i < 20; i++) {
			make_name(n, "RAM:dt/t20", 'f', i);
			note(n, order[k] == 2 ? C_FILE : "");
		}
		Delay(200); // the drive has finished and stopped
		DateStamp(&a);
		r = fm_op_copy("RAM:dt/t20", to, 0);
		DateStamp(&b);
		out(k == 0 ? "(warm-up) " : order[k] == 0 ? "neither "
		    : order[k] == 1 ? "dates " : "dates+comments ");
		out_num((ULONG)((b.ds_Minute - a.ds_Minute) * 3000 + b.ds_Tick
				- a.ds_Tick));
		out(r ? " FAILED\n" : "\n");
		fm_op_delete(to, 1, 0);
	}
}

void fm_selftest_dates(void) {
	struct fm_progress pr;
	int r, i;

	if (!DOSBase || !Output() || !ram_available("dates") || !fm_ops_init())
		return;
	fm_op_delete("RAM:dt", 1, 0);
	fm_op_delete("DF0:src", 1, 0);
	fm_op_mkdir("RAM:dt");
	odd_ops = fm_amigados_ops;
	odd_ops.claims = odd_claims;
	odd_ops.set_date = odd_set_date;
	odd_ops.stat = odd_stat;
	odd_ops.set_comment = odd_set_comment;
	for (i = 0; i < FM_MAX_COMMENT - 1; i++)
		c79[i] = (char)('0' + i % 10);
	fm_provider_register(&odd_ops);

#if FM_SELFTEST == 3
	dt_timing();
	goto done;
#endif
	dt_group("packet RAM:");
	dt_packet("RAM:");
	dt_group("packet DF0:");
	dt_packet("DF0:");

	dt_group("comments RAM:");
	cm_system("RAM:");
	dt_group("comments DF0:");
	cm_system("DF0:");

	// The tree the copies start from.
	dt_group("copy");
	fm_op_mkdir("DF0:src");
	fm_op_mkdir("DF0:src/sub");
	write_pattern("DF0:src/f91", T23_SIZE, 1);
	write_pattern("DF0:src/f94", 300, 2);
	write_pattern("DF0:src/f78", 300, 3);
	write_pattern("DF0:src/sub/f94", 300, 4);
	note("DF0:src", C_BOX);
	note("DF0:src/f91", C_FILE);
	note("DF0:src/f94", "p");
	note("DF0:src/sub", c79);
	note("DF0:src/sub/f94", "c");
	seed("DF0:src/f91", &d91);
	seed("DF0:src/f94", &d94);
	seed("DF0:src/f78", &d78);
	seed("DF0:src/sub/f94", &d94);
	seed("DF0:src/sub", &d92);
	seed("DF0:src", &d91);
	fm_ados_set_prot("DF0:src/f94", FM_PROT_ALL, FM_PROT_SCRIPT,
			 FM_PROT_WRITE | FM_PROT_DELETE);
	r = fm_op_copy("DF0:src/f91", "RAM:dt/f91", 0);
	expect("file", r == 0 && is_day("RAM:dt/f91", &d91, 0)
	       && is_day("DF0:src/f91", &d91, 0), r);
	r = fm_op_copy("DF0:src", "RAM:dt/c", 0);
	expect("tree", r == 0 && is_day("RAM:dt/c", &d91, 0)
	       && is_day("RAM:dt/c/sub", &d92, 0)
	       && is_day("RAM:dt/c/f91", &d91, 0)
	       && is_day("RAM:dt/c/f78", &d78, 0)
	       && is_day("RAM:dt/c/sub/f94", &d94, 0), r);
	expect("comments", src_notes("RAM:dt/c") && src_notes("DF0:src")
	       && has_note("RAM:dt/f91", C_FILE), 0);
	expect("protected", is_day("RAM:dt/c/f94", &d94, 0)
	       && prot_of("RAM:dt/c/f94") == prot_of("DF0:src/f94"), 0);
	write_pattern("RAM:dt/o", 50, 5); // replace a newer file
	t23_clash_pr(&pr, FM_CLASH_REPLACE);
	r = fm_op_copy("DF0:src/f91", "RAM:dt/o", &pr);
	expect("replace", r == 0 && t23_asked == 1 && is_day("RAM:dt/o", &d91, 0)
	       && verify_pattern("RAM:dt/o", T23_SIZE, 1), r);
	fm_op_delete("DF0:mv", 1, 0);
	r = fm_op_move("RAM:dt/c", "DF0:mv", 0); // f94 has no d bit: stays
	fm_ados_set_prot("RAM:dt/c/f94", FM_PROT_DELETE, FM_PROT_DELETE, 0);
	expect("xvol-notes", src_notes("DF0:mv"), 0);
	expect("xvol-tree", is_day("DF0:mv", &d91, 0)
	       && is_day("DF0:mv/sub", &d92, 0), r);
	fm_op_delete("DF0:mv", 1, 0);
	r = fm_op_move("RAM:dt/f91", "DF0:mv", 0);
	expect("xvol-file", r == 0 && !exists("RAM:dt/f91")
	       && is_day("DF0:mv", &d91, 0), r);
	fm_op_delete("DF0:mv", 1, 0);

	dt_group("exceptions");
	fm_op_mkdir("RAM:dt/mg");
	seed("RAM:dt/mg", &d94);
	t23_clash_pr(&pr, FM_CLASH_REPLACE);
	r = fm_op_copy("DF0:src", "RAM:dt/mg", &pr);
	expect("merged", r == 0 && !is_day("RAM:dt/mg", &d91, 0)
	       && is_day("RAM:dt/mg/f91", &d91, 0)
	       && is_day("RAM:dt/mg/sub", &d92, 0), r);
	r = fm_op_copy("DF0:src", "RAM:dt/refuse", 0);
	expect("refused", r == 0 && is_now("RAM:dt/refuse/f91")
	       && verify_pattern("RAM:dt/refuse/f91", T23_SIZE, 1)
	       && prot_of("RAM:dt/refuse/f94") == prot_of("DF0:src/f94"), r);
	write_pattern("RAM:dt/nodate", 40, 6);
	r = fm_op_copy("RAM:dt/nodate", "RAM:dt/nd2", 0);
	expect("no-date", r == 0 && is_now("RAM:dt/nd2"), r);

	dt_group("clashes");
	cm_clash();
	dt_group("read comments");
	cm_read("DF0:Notes/amiga.lha/");
	cm_read("DF0:Notes/x3f.lha/");
	cm_read("DF0:Notes/x71.lha/");
	cm_read("DF0:Notes/notes.zip/");
	dt_group("extract");
	dt_extract("DF0:ZipTest/amiga.zip/");
	dt_extract("DF0:LhaTest/lh5.lha/");
	dt_group("pack ZIP");
	dt_pack("DF0:Test.zip/", "DF0:Test.zip");
	dt_group("pack LHA");
	dt_pack("DF0:Test.lha/", "DF0:Test.lha");

	dt_host();

	dt_group(0);
#if FM_SELFTEST == 3
done:
#endif
	fm_op_delete("RAM:dt", 1, 0);
	out(dt_bad ? "dates: FAIL " : "dates: ALL PASS ");
	out_num((ULONG)dt_n);
	out(" checks\nEND\n");
#if FM_SELFTEST >= 2
	{
		BPTR fh = Open((CONST_STRPTR)"DF0:result.txt", MODE_NEWFILE);
		if (fh) {
			Write(fh, out_log, out_len);
			Close(fh);
		}
	}
#endif
}

// ---- FM_SELFTEST=4: the user interface, driven by a script -----------------
// The normal program, but a task feeds input.device with the keys and clicks
// in DF0:keys.txt, so tests need neither the PC's keyboard nor the front
// window (tools/tests/t-card.ps1). One command a line:
//   t text      type it
//   k [A-][S-]name   a key: ret esc bs del up down left right f10 space, or
//               a character; A- with right Amiga, S- with Shift, L- with
//               left Amiga (L-v, L-b: the left, right button of a requester)
//   n count name     the key count times
//   m x y       pointer to a place on the screen, y in half lines;  c   click there
//   d, u        the button down, and up again (m between them drags)
//   o x y dir|name   as if Workbench dropped that file at x y in the window
//   e bytes     use up the memory, all but so much;  r   give it back
//   a name      note the free memory, its largest block, and the least of
//               both since the last "a" (in result.txt)
//   l n   and  z     do the lines between them n times
//   i tenths    wait until File Manager is idle, but no longer
//   q tenths    wait until a question is on the screen, but no longer
//   w tenths    wait;  s   hold still for a screenshot
//   x option value   change WinUAE's configuration: floppy1 "FILE" inserts a
//               disk into DF1:, floppy1 "" takes it out
//   F           (first line) the system font is topaz 9, as Font prefs can
//               set it on 2.0+: the tallest one the cards are made for
// When the script is through and the program has quit, DF0:result.txt is
// written.
#if FM_SELFTEST == 4
#include <devices/input.h>
#include <devices/inputevent.h>
#include <devices/timer.h>
#include <exec/tasks.h>
#include <exec/memory.h>
#include <graphics/gfxbase.h>
#include <intuition/intuitionbase.h>
#include <proto/graphics.h>
#include "fm_str.h"

static char keys_text[4000];
static volatile int keys_done;
static ULONG *keys_eaten;
static UWORD keys_held; // the mouse button, while "d" holds it
static struct MsgPort keys_mark;
static int keys_mine;   // (a second File Manager leaves the script alone)
static struct Task keys_task;
static UBYTE keys_stack[4096] __attribute__((aligned(4)));
static struct MsgPort keys_port;
static struct IOStdReq keys_io;
static struct timerequest keys_tr;

static ULONG low_free = ~0UL, low_big = ~0UL;
static char meas[2000];
static int nmeas;
static void meas_num(ULONG v) {
	char t[12]; int i = 0;
	do t[i++] = (char)('0' + v % 10); while ((v /= 10));
	meas[nmeas++] = ' ';
	while (i) meas[nmeas++] = t[--i];
}
// Two commands used the shared path buffers at once (fm_ui.c).
void fm_selftest_note(const char *a, const char *b) {
	if (nmeas > 1800)
		return;
	nmeas = fm_append(meas, nmeas, sizeof(meas), "BUFFERS USED TWICE: ");
	nmeas = fm_append(meas, nmeas, sizeof(meas), a);
	nmeas = fm_append(meas, nmeas, sizeof(meas), " ");
	nmeas = fm_append(meas, nmeas, sizeof(meas), b);
	meas[nmeas++] = '\n';
}

static void keys_wait(ULONG tenths) {
	while (tenths--) {
		ULONG f = AvailMem(MEMF_PUBLIC), l = AvailMem(MEMF_PUBLIC | MEMF_LARGEST);
		if (f < low_free) low_free = f;
		if (l < low_big) low_big = l;
		keys_tr.tr_node.io_Command = TR_ADDREQUEST;
		keys_tr.tr_time.tv_secs = 0;
		keys_tr.tr_time.tv_micro = 100000;
		DoIO((struct IORequest *)&keys_tr);
	}
}

static void keys_event(UBYTE cls, UWORD code, UWORD qual, WORD x, WORD y) {
	static struct InputEvent ie;
	memset(&ie, 0, sizeof(ie));
	ie.ie_Class = cls;
	ie.ie_Code = code;
	ie.ie_Qualifier = qual;
	ie.ie_X = x;
	ie.ie_Y = y;
	keys_tr.tr_node.io_Command = TR_GETSYSTIME; // else 1.3 sees double clicks
	DoIO((struct IORequest *)&keys_tr);
	ie.ie_TimeStamp = keys_tr.tr_time;
	keys_io.io_Command = IND_WRITEEVENT;
	keys_io.io_Data = &ie;
	keys_io.io_Length = sizeof(ie);
	keys_io.io_Flags = 0;
	DoIO((struct IORequest *)&keys_io);
}

static void keys_press(UWORD raw, UWORD qual) {
	keys_event(IECLASS_RAWKEY, raw, qual, 0, 0);
	keys_event(IECLASS_RAWKEY, (UWORD)(raw | IECODE_UP_PREFIX), qual, 0, 0);
	keys_wait(1);
}

// Raw key of an ASCII character (US keymap); *shift for its upper half.
static int keys_raw(char c, int *shift) {
	static const char low[] = "`1234567890-=\\\001\001qwertyuiop[]\001\001\001\001"
				  "asdfghjkl;'\001\001\001\001\001\001zxcvbnm,./";
	static const char up[] = "~!@#$%^&*()_+|\001\001QWERTYUIOP{}\001\001\001\001"
				 "ASDFGHJKL:\"\001\001\001\001\001\001ZXCVBNM<>?";
	int i;
	*shift = 0;
	if (c == ' ')
		return 0x40;
	for (i = 0; low[i]; i++)
		if (low[i] == c)
			return i;
	*shift = 1;
	for (i = 0; up[i]; i++)
		if (up[i] == c)
			return i;
	return 0x40;
}

// WinUAE's trap for programs in the emulated Amiga, function 82: change the
// configuration (as its uae-configuration command does).
static UWORD keys_trap;
static ULONG keys_uae_result;
static void keys_uae(const char *p) {
	static char opt[300], res[64];
	ULONG (*trap)(ULONG, ...) = (ULONG (*)(ULONG, ...))0xF0FF60;
	int n = 0;
	while (p[n] >= ' ' && n < (int)sizeof(opt) - 1) {
		opt[n] = p[n];
		n++;
	}
	opt[n] = 0;
	keys_trap = *(volatile UWORD *)0xF0FF60;
	if (keys_trap != 0xA00E)
		return; // no such emulator, or its boot ROM is off
	keys_uae_result = trap(82, (ULONG)-1, opt, (ULONG)n, res, (ULONG)sizeof(res));
}

static int keys_num(const char **p) {
	int n = 0;
	while (**p == ' ')
		(*p)++;
	while (**p >= '0' && **p <= '9')
		n = n * 10 + *(*p)++ - '0';
	while (**p == ' ')
		(*p)++;
	return n;
}

static void keys_named(const char *p, int count) {
	static const struct { char name[6]; UBYTE raw; } named[] = {
		{ "ret", 0x44 }, { "esc", 0x45 }, { "bs", 0x41 }, { "del", 0x46 },
		{ "up", 0x4C }, { "down", 0x4D }, { "left", 0x4F },
		{ "right", 0x4E }, { "f10", 0x59 }, { "space", 0x40 },
	};
	UWORD qual = 0;
	int i, k, raw = -1, shift = 0;
	for (; p[1] == '-' && p[2] > ' '; p += 2)
		qual |= p[0] == 'A' ? IEQUALIFIER_RCOMMAND
			: p[0] == 'L' ? IEQUALIFIER_LCOMMAND : IEQUALIFIER_LSHIFT;
	for (i = 0; p[1] > ' ' && i < (int)(sizeof(named) / sizeof(named[0])); i++) {
		for (k = 0; named[i].name[k] && named[i].name[k] == p[k]; k++)
			;
		if (!named[i].name[k] && p[k] <= ' ')
			raw = named[i].raw;
	}
	if (raw < 0)
		raw = keys_raw(*p, &shift);
	if (shift)
		qual |= IEQUALIFIER_LSHIFT;
	while (count-- > 0)
		keys_press((UWORD)raw, qual);
}

static void keys_run(void) {
	const char *p = keys_text, *loop = p;
	int n, sh, loops = 0;

	keys_port.mp_Node.ln_Type = NT_MSGPORT;
	keys_port.mp_SigBit = (UBYTE)AllocSignal(-1);
	keys_port.mp_SigTask = FindTask(0);
	keys_port.mp_MsgList.lh_Head = (struct Node *)&keys_port.mp_MsgList.lh_Tail;
	keys_port.mp_MsgList.lh_TailPred = (struct Node *)&keys_port.mp_MsgList.lh_Head;
	keys_io.io_Message.mn_ReplyPort = &keys_port;
	keys_tr.tr_node.io_Message.mn_ReplyPort = &keys_port;
	OpenDevice((CONST_STRPTR)"timer.device", UNIT_VBLANK,
		   (struct IORequest *)&keys_tr, 0);
	OpenDevice((CONST_STRPTR)"input.device", 0, (struct IORequest *)&keys_io, 0);
	while (*p) {
		char cmd = *p++;
		if (*p == ' ')
			p++;
		switch (cmd) {
		case 't':
			for (; *p >= ' '; p++) {
				n = keys_raw(*p, &sh);
				keys_press((UWORD)n, sh ? IEQUALIFIER_LSHIFT : 0);
			}
			break;
		case 'k': keys_named(p, 1); break;
		case 'n': n = keys_num(&p); keys_named(p, n); break;
		case 'm':
			n = keys_num(&p);
			keys_event(IECLASS_POINTERPOS, 0, keys_held, (WORD)n,
				   (WORD)keys_num(&p));
			keys_wait(2);
			break;
		case 'c':
			keys_event(IECLASS_RAWMOUSE, IECODE_LBUTTON,
				   IEQUALIFIER_RELATIVEMOUSE | IEQUALIFIER_LEFTBUTTON, 0, 0);
			keys_wait(1);
			keys_event(IECLASS_RAWMOUSE, IECODE_LBUTTON | IECODE_UP_PREFIX,
				   IEQUALIFIER_RELATIVEMOUSE, 0, 0);
			keys_wait(3);
			break;
		case 'd':
			keys_event(IECLASS_RAWMOUSE, IECODE_LBUTTON,
				   IEQUALIFIER_RELATIVEMOUSE | IEQUALIFIER_LEFTBUTTON, 0, 0);
			keys_held = IEQUALIFIER_LEFTBUTTON;
			keys_wait(3);
			break;
		case 'u':
			keys_held = 0;
			keys_event(IECLASS_RAWMOUSE, IECODE_LBUTTON | IECODE_UP_PREFIX,
				   IEQUALIFIER_RELATIVEMOUSE, 0, 0);
			keys_wait(3);
			break;
		case 'o': { // (seen at the next event: a tick or the pointer)
			extern const char *volatile fm_wb_test_drop;
			fm_wb_test_drop = p;
			keys_event(IECLASS_POINTERPOS, 0, 0, 300, 300);
			keys_press(0x60, 0); // a Shift alone
			break;
		}
		case 'a': // what is free now, and the least since the last one
			while (*p >= ' ' && nmeas < 1900)
				meas[nmeas++] = *p++;
			meas_num(AvailMem(MEMF_PUBLIC));
			meas_num(AvailMem(MEMF_PUBLIC | MEMF_LARGEST));
			meas_num(low_free);
			meas_num(low_big);
			meas[nmeas++] = '\n';
			low_free = low_big = ~0UL;
			break;
		case 'e': { // eat the memory, all but n bytes
			void *keep = AllocMem((ULONG)(n = keys_num(&p)), MEMF_CHIP);
			ULONG sz;
			for (sz = 262144; sz >= 32; sz >>= 1) {
				ULONG *b;
				while ((b = (ULONG *)AllocMem(sz, MEMF_PUBLIC)) != 0) {
					b[0] = (ULONG)keys_eaten;
					b[1] = sz;
					keys_eaten = b;
				}
			}
			if (keep)
				FreeMem(keep, (ULONG)n);
			break;
		}
		case 'r': // and give it back
			while (keys_eaten) {
				ULONG *b = keys_eaten;
				keys_eaten = (ULONG *)b[0];
				FreeMem(b, b[1]);
			}
			break;
		case 'i': { // idle for six tenths in a row
			extern volatile int fm_selftest_idle;
			int k = 0;
			keys_wait(4); // (the key before this one has to arrive)
			for (n = keys_num(&p); n > 0 && k < 6; n--) {
				keys_wait(1);
				k = fm_selftest_idle ? k + 1 : 0;
			}
			break;
		}
		case 'q': { // a requester sits in the corner of the screen
			extern struct IntuitionBase *IntuitionBase;
			for (n = keys_num(&p); n > 0; n--) {
				struct Window *w;
				Forbid();
				w = IntuitionBase->ActiveWindow;
				if (w && w->LeftEdge == 0 && w->TopEdge == 0
				    && w->IDCMPFlags && w->Height < 100)
					n = 0;
				Permit();
				keys_wait(n ? 1 : 5);
			}
			break;
		}
		case 'l':
			loops = keys_num(&p);
			while (*p && *p != '\n')
				p++;
			loop = p;
			break;
		case 'z':
			if (--loops > 0)
				p = loop;
			break;
		case 'w': keys_wait((ULONG)keys_num(&p)); break;
		case 's': keys_wait(25); break;
		case 'x': keys_uae(p); break;
		}
		while (*p && *p != '\n')
			p++;
		if (*p)
			p++;
	}
	CloseDevice((struct IORequest *)&keys_io);
	CloseDevice((struct IORequest *)&keys_tr);
	Forbid();
	keys_done = 1;
	RemTask(0);
}

void fm_selftest_keys_start(void) {
	BPTR fh;
	LONG n;
	Forbid();
	if (!FindPort((CONST_STRPTR)"fm keys")) {
		keys_mark.mp_Node.ln_Name = (char *)"fm keys";
		AddPort(&keys_mark);
		keys_mine = 1;
	}
	Permit();
	if (!keys_mine)
		return;
	fh = Open((CONST_STRPTR)"DF0:keys.txt", MODE_OLDFILE);
	n = fh ? Read(fh, keys_text, sizeof(keys_text) - 1) : 0;
	if (fh)
		Close(fh);
	keys_text[n > 0 ? n : 0] = 0;
	if (keys_text[0] == 'F') {
		static struct TextAttr ta = { (STRPTR)"topaz.font", 9, 0, 1 };
		extern struct GfxBase *GfxBase;
		struct GfxBase *keep = GfxBase;
		GfxBase = (struct GfxBase *)OpenLibrary(
			(CONST_STRPTR)"graphics.library", 0);
		GfxBase->DefaultFont = OpenFont(&ta);
		GfxBase = keep;
	}
	keys_task.tc_Node.ln_Type = NT_TASK;
	keys_task.tc_Node.ln_Pri = 1;
	keys_task.tc_Node.ln_Name = (char *)"fm keys";
	keys_task.tc_SPLower = keys_stack;
	keys_task.tc_SPUpper = keys_task.tc_SPReg = keys_stack + sizeof(keys_stack);
	keys_task.tc_MemEntry.lh_Head = (struct Node *)&keys_task.tc_MemEntry.lh_Tail;
	keys_task.tc_MemEntry.lh_TailPred = (struct Node *)&keys_task.tc_MemEntry.lh_Head;
	AddTask(&keys_task, (APTR)keys_run, 0);
}

void fm_selftest_keys_end(void) {
	BPTR fh;
	if (!keys_mine)
		return;
	while (!keys_done)
		Delay(5);
	RemPort(&keys_mark);
	fh = Open((CONST_STRPTR)"DF0:result.txt", MODE_NEWFILE);
	if (fh) {
		static char t[] = "END trap 0000 result 0\n";
		int i;
		for (i = 0; i < 4; i++)
			t[9 + i] = "0123456789ABCDEF"[keys_trap >> (12 - 4 * i) & 15];
		t[21] = (char)('0' + keys_uae_result % 10);
		Write(fh, (APTR)t, sizeof(t) - 1);
		memcpy(meas + nmeas, "stack", 5);
		nmeas += 5;
		meas_num(fm_sys_stack_peak());
		meas[nmeas++] = '\n';
		Write(fh, (APTR)meas, nmeas);
		Close(fh);
	}
}
#endif
