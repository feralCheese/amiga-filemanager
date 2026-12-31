// fm_diskcopy - Disk Copy (change disk-copy). See fm_diskcopy.h.
//
// The drives are opened as exec devices with hand-built reply ports
// (CreateMsgPort is 2.0+). Tracks are written with TD_FORMAT, which writes
// a whole track without reading it first, so an unformatted or non-DOS
// target works too. Kickstart 1.3's trackdisk.device wants its buffers in
// chip memory; from 2.0 on any memory does.
#include "support/gcc8_c_support.h"
#include "fm_diskcopy.h"
#include "fm_crc.h"
#include "fm_sys.h"

#include <exec/types.h>
#include <exec/ports.h>
#include <exec/io.h>
#include <exec/memory.h>
#include <exec/execbase.h>
#include <devices/trackdisk.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/dostags.h>
#include <inline/exec.h>
#include <proto/dos.h>

extern struct ExecBase *SysBase;
extern struct DosLibrary *DOSBase;

// Test builds (-Report): each step on the CLI, to see where a drive stops
// answering. Normal builds stay silent.
#ifdef FM_REPORT
// Also shown as the progress window's item line (phase 3), which stays
// visible when the machine stops answering.
const char *fm_dc_trace;
static const struct fm_dc_ui *ui;
#define TRACE(s) (fm_dc_trace = (s), ui && ui->step ? ui->step(ui->user, 3, 0, 0, 0) : 0, \
		  fm_sys_say("diskcopy: " s "\n"))
#else
#define TRACE(s) ((void)0)
#endif

#define MAX_TRACKS 160 // 80 cylinders x 2 heads (DD and HD alike)
// Memory left free while buffers are taken, each in one piece: chip RAM
// for windows and requesters (more from 2.0 on, where other programs run
// alongside), and some other memory for everything else. In small pieces it
// is no use: 1.3 then shows the questions as red alerts. They take twice
// as much on a screen of 4 colours, which a 512K Amiga does not have here.
#define RESERVE_CHIP_13 ((AvailMem(MEMF_FAST) ? 40UL : 24UL) * 1024)
#define RESERVE_CHIP_20 (64UL * 1024)
#define RESERVE_FAST_13 (32UL * 1024)
#define RESERVE_FAST_20 (64UL * 1024)

struct drv {
	const struct fm_drive_dev *d;
	struct MsgPort port;
	struct IOExtTD io;
	BYTE sig;
	UBYTE open, inhibited;
};

static struct drv sd, td;   // source and target (td unused with one drive)
static struct drv *src, *dst;
static APTR buf[MAX_TRACKS]; // read tracks waiting to be written
static ULONG nbuf, tsize, tracks;
static APTR vbuf;           // verify read-back, disk name check
// 1.3's trackdisk.device reads and writes only chip memory: tracks kept
// elsewhere (fast RAM, a trapdoor's slow RAM) pass through this chip
// buffer. NULL from 2.0 on, where the device takes any memory.
static APTR cbuf;
#ifndef FM_REPORT
static const struct fm_dc_ui *ui;
#endif
static int verify_on;

// ---- device plumbing ---------------------------------------------------------

static int drv_open(struct drv *v, const struct fm_drive_dev *d) {
	memset(v, 0, sizeof(*v));
	v->d = d;
	v->sig = (BYTE)AllocSignal(-1);
	if (v->sig < 0)
		return 0;
	v->port.mp_Node.ln_Type = NT_MSGPORT;
	v->port.mp_Flags = PA_SIGNAL;
	v->port.mp_SigBit = (UBYTE)v->sig;
	v->port.mp_SigTask = FindTask(0);
	v->port.mp_MsgList.lh_Head = (struct Node *)&v->port.mp_MsgList.lh_Tail;
	v->port.mp_MsgList.lh_Tail = 0;
	v->port.mp_MsgList.lh_TailPred = (struct Node *)&v->port.mp_MsgList.lh_Head;
	v->io.iotd_Req.io_Message.mn_Node.ln_Type = NT_MESSAGE;
	v->io.iotd_Req.io_Message.mn_ReplyPort = &v->port;
	v->io.iotd_Req.io_Message.mn_Length = sizeof(v->io);
	if (OpenDevice((CONST_STRPTR)d->device, d->unit,
		       (struct IORequest *)&v->io, d->flags) != 0)
		return 0;
	v->open = 1;
	return 1;
}

static LONG cmd(struct drv *v, UWORD c, APTR data, ULONG len, ULONG off) {
	struct IOStdReq *r = &v->io.iotd_Req;
	r->io_Command = c;
	r->io_Data = data;
	r->io_Length = len;
	r->io_Offset = off;
	r->io_Flags = 0;
	DoIO((struct IORequest *)r);
	return r->io_Error;
}

static ULONG actual(struct drv *v) {
	return v->io.iotd_Req.io_Actual;
}

static void motor_off(struct drv *v) {
	if (v && v->open)
		cmd(v, TD_MOTOR, 0, 0, 0);
}

static int has_disk(struct drv *v) {
	cmd(v, TD_CHANGESTATE, 0, 0, 0);
	return actual(v) == 0;
}

static int write_protected(struct drv *v) {
	cmd(v, TD_PROTSTATUS, 0, 0, 0);
	return actual(v) != 0;
}

static ULONG changes(struct drv *v) {
	cmd(v, TD_CHANGENUM, 0, 0, 0);
	return actual(v);
}

static ULONG offset(struct drv *v, ULONG t) {
	return (v->d->low_cyl * v->d->heads + t) * tsize;
}

static LONG rd(struct drv *v, ULONG t, APTR b) {
	return cmd(v, CMD_READ, b, tsize, offset(v, t));
}

static int left_alone; // a drive was not taken from DOS (see below)

static void inhibit(struct drv *v, int on) {
	if (!v->d->handler || v->inhibited == (UBYTE)on)
		return;
	// A DOS disk its file system has not mounted (1.3: a twin of a mounted
	// disk, same name and date): that file system never answers
	// ACTION_INHIBIT, and the machine stops. It is not using the disk, so
	// it is left alone; it sees the new contents at the next disk change.
	if (on && fm_doslist_handler_disk(v->d->handler) == FM_DISK_BUSY) {
		left_alone = 1;
		return;
	}
	fm_doslist_packet(v->d->handler, ACTION_INHIBIT, on ? DOSTRUE : DOSFALSE,
			  0);
	v->inhibited = (UBYTE)on;
}

static void drv_close(struct drv *v) {
	if (v->open) {
		motor_off(v);
		CloseDevice((struct IORequest *)&v->io);
		v->open = 0;
	}
	if (v->inhibited)
		inhibit(v, 0);
	if (v->sig >= 0)
		FreeSignal(v->sig);
	v->sig = -1;
}

// ---- questions ---------------------------------------------------------------

static int ask(int what, struct drv *v, const char *name, ULONG n) {
	TRACE("ask");
	motor_off(src); // nothing spins while the user reads
	motor_off(dst);
	return ui->ask(ui->user, what, v->d->name, name ? name : "", n);
}

// Wait until v holds a disk. prompt: ask for it first (a swap is due);
// chk: it must be another disk than the one counted old (TD_CHANGENUM).
static int get_disk(struct drv *v, int what, int prompt, int chk, ULONG old) {
	for (;;) {
		if (prompt && !ask(what, v, 0, 0))
			return 0;
		prompt = 1;
		if (!has_disk(v))
			continue;
		if (chk && changes(v) == old) {
			if (!ask(FM_DC_SAME, v, 0, 0))
				return 0;
			prompt = 0;
			continue;
		}
		// The device may still hold a track of the disk before this one.
		cmd(v, CMD_CLEAR, 0, 0, 0);
		return 1;
	}
}

// The target's volume name if it holds an AmigaDOS disk: "DOS" in the
// bootblock and a root block (in the middle of the disk) that says so.
static int dos_name(struct drv *v, char *name) {
	const UBYTE *b = (const UBYTE *)vbuf;
	const ULONG *l;
	ULONG blocks = v->d->cyls * v->d->heads * v->d->secs;
	ULONG root = blocks / 2, at;
	int i, n;

	TRACE("target bootblock");
	if (rd(v, 0, vbuf) || b[0] != 'D' || b[1] != 'O' || b[2] != 'S')
		return 0;
	TRACE("target root block");
	if (rd(v, root / v->d->secs, vbuf))
		return 0;
	at = (root % v->d->secs) * v->d->block;
	l = (const ULONG *)(b + at);
	if (l[0] != 2 || l[v->d->block / 4 - 1] != 1) // T_HEADER, ST_ROOT
		return 0;
	n = b[at + v->d->block - 80];
	if (n < 1 || n > 30)
		return 0;
	for (i = 0; i < n; i++)
		name[i] = (char)b[at + v->d->block - 79 + i];
	name[n] = 0;
	return 1;
}

// A target disk is in: not write-protected, and (the first time) the user
// agrees to overwrite an AmigaDOS disk.
static int target_ok(int first) {
	static char nm[32];
	while (write_protected(dst)) {
		if (!ask(FM_DC_PROTECTED, dst, 0, 0))
			return 0;
		if (!has_disk(dst) && !get_disk(dst, FM_DC_TARGET, 1, 0, 0))
			return 0;
	}
	if (first && dos_name(dst, nm) && !ask(FM_DC_OVERWRITE, dst, nm, 0))
		return 0;
	return 1;
}

// ---- tracks ------------------------------------------------------------------

// The buffer the device can use for b: b itself, or the chip bounce buffer.
static APTR io_buf(APTR b) {
	return cbuf && !(TypeOfMem(b) & MEMF_CHIP) ? cbuf : b;
}

static int read_track(ULONG t, APTR b) {
	APTR io = io_buf(b);
	for (;;) {
		if (rd(src, t, io) == 0) {
			if (io != b)
				CopyMem(io, b, tsize);
			return 1;
		}
		if (ask(FM_DC_READERR, src, 0, t))
			continue;
		if (!ask(FM_DC_SKIP, src, 0, t))
			return 0;
		memset(b, 0, tsize); // the track is written empty
		return 1;
	}
}

static int same(const ULONG *a, const ULONG *b, ULONG n) {
	for (n /= 4; n; n--)
		if (*a++ != *b++)
			return 0;
	return 1;
}

static int write_track(ULONG t, APTR b, ULONG done) {
	APTR io = io_buf(b);
	LONG e;
	if (io != b)
		CopyMem(b, io, tsize);
	for (;;) {
		e = cmd(dst, TD_FORMAT, io, tsize, offset(dst, t));
		if (e == TDERR_WriteProt) {
			if (!ask(FM_DC_PROTECTED, dst, 0, 0))
				return 0;
			continue;
		}
		if (e) {
			if (ask(FM_DC_WRITEERR, dst, 0, t))
				continue;
			return 0;
		}
		if (!verify_on)
			return 1;
		if (ui->step(ui->user, 2, t, done, tracks))
			return 0;
		cmd(dst, CMD_UPDATE, 0, 0, 0);
		cmd(dst, CMD_CLEAR, 0, 0, 0); // read the disk, not the cache
		if (rd(dst, t, vbuf) == 0 && same((const ULONG *)b,
						  (const ULONG *)vbuf, tsize))
			return 1;
		if (!ask(FM_DC_VERIFYERR, dst, 0, t))
			return 0;
	}
}

// ---- the copy ------------------------------------------------------------------

static void free_bufs(void) {
	while (nbuf)
		FreeMem(buf[--nbuf], tsize);
	if (vbuf)
		FreeMem(vbuf, tsize);
	if (cbuf)
		FreeMem(cbuf, tsize);
	vbuf = cbuf = 0;
}

// Take track buffers of one memory type, but not its reserve.
static void take_type(ULONG type, ULONG reserve, ULONG want) {
	APTR keep = AllocMem(reserve, type);
	if (!keep)
		return;
	while (nbuf < want && (buf[nbuf] = AllocMem(tsize, type)) != 0)
		nbuf++;
	FreeMem(keep, reserve);
}

// One track buffer for two drives; for one, as many as fit - the whole
// disk when memory allows, so it is read in one pass and written after a
// single swap. Every kind of memory is used: fast RAM (on 1.3 also a
// trapdoor's slow RAM), then chip RAM, each kept above its reserve.
static int take_bufs(int one) {
	int v36 = SysBase->LibNode.lib_Version >= 36;
	ULONG want = one ? tracks : 1;

	nbuf = 0;
	vbuf = AllocMem(tsize, v36 ? MEMF_PUBLIC : MEMF_CHIP);
	if (!vbuf)
		return 0;
	if (!v36 && AvailMem(MEMF_FAST) // no such memory, no such tracks
	    && !(cbuf = AllocMem(tsize, MEMF_CHIP)))
		return 0;
	take_type(MEMF_CHIP, v36 ? RESERVE_CHIP_20 : RESERVE_CHIP_13, want);
	take_type(MEMF_FAST, v36 ? RESERVE_FAST_20 : RESERVE_FAST_13, want);
	if (!nbuf && (buf[0] = AllocMem(tsize, MEMF_PUBLIC)) != 0)
		nbuf = 1; // at least one track, reserve or not
	return nbuf > 0;
}

static int copy(int one, ULONG *written) {
	ULONG t = 0, i, n, last_crc = 0, mark;
	int first = 1;

	*written = 0;
	TRACE("source disk");
	if (!get_disk(src, FM_DC_SOURCE, 0, 0, 0))
		return FM_ERR_CANCEL;
	if (one) {
		// The swaps are stated before anything is read.
		if (!ask(FM_DC_PLAN, src, 0, (tracks + nbuf - 1) / nbuf))
			return FM_ERR_CANCEL;
		// The source's last track, to know it again after a swap (its
		// copy is written last, so the target never has it before).
		if (nbuf < tracks && rd(src, tracks - 1, vbuf) == 0)
			last_crc = fm_crc32(0, (const UBYTE *)vbuf, tsize);
	} else {
		TRACE("target disk");
		if (!get_disk(dst, FM_DC_TARGET, 0, 0, 0) || !target_ok(1))
			return FM_ERR_CANCEL;
		first = 0;
	}
	TRACE("copying");
	while (t < tracks) {
		n = tracks - t < nbuf ? tracks - t : nbuf;
		for (i = 0; i < n; i++) {
			if (ui->step(ui->user, 0, t + i, *written, tracks))
				return FM_ERR_CANCEL;
			if (!read_track(t + i, buf[i]))
				return FM_ERR_CANCEL;
		}
		if (one) { // the target in, instead of the source
			mark = changes(src);
			if (!get_disk(dst, FM_DC_TARGET, 1, 1, mark)
			    || !target_ok(first))
				return FM_ERR_CANCEL;
			first = 0;
		}
		for (i = 0; i < n; i++) {
			if (ui->step(ui->user, 1, t + i, *written, tracks))
				return FM_ERR_CANCEL;
			if (!write_track(t + i, buf[i], *written))
				return FM_ERR_CANCEL;
			(*written)++;
		}
		cmd(dst, CMD_UPDATE, 0, 0, 0);
		t += n;
		if (one && t < tracks) { // and the source back
			int again = 0; // the wrong disk was in: asked already
			mark = changes(dst);
			for (;; again = 1) {
				if (!get_disk(src, FM_DC_SOURCE, !again, !again, mark))
					return FM_ERR_CANCEL;
				if (!last_crc || (rd(src, tracks - 1, vbuf) == 0
				    && fm_crc32(0, (const UBYTE *)vbuf, tsize)
					   == last_crc))
					break;
				if (!ask(FM_DC_WRONG, src, 0, 0))
					return FM_ERR_CANCEL;
			}
		}
	}
	cmd(dst, CMD_UPDATE, 0, 0, 0);
	return 0;
}

int fm_diskcopy(const struct fm_drive_dev *s, const struct fm_drive_dev *d,
		int verify, const struct fm_dc_ui *u, ULONG *written) {
	int one, err;

	*written = 0;
	left_alone = 0;
	if (s->secs != d->secs || s->heads != d->heads || s->cyls != d->cyls
	    || s->block != d->block)
		return FM_ERR_NOTSUP;
	one = s == d || (s->unit == d->unit && !strncmp(s->device, d->device, 32)
			 && !strncmp(s->name, d->name, FM_DEV_NAME));
	ui = u;
	verify_on = verify;
	tsize = s->secs * s->block;
	tracks = s->cyls * s->heads;
	if (tracks > MAX_TRACKS)
		return FM_ERR_NOTSUP;
	sd.sig = td.sig = -1;
	src = &sd;
	dst = one ? &sd : &td;
	if (!take_bufs(one)) {
		free_bufs();
		return FM_ERR_NOMEM;
	}
	TRACE("open");
	if (!drv_open(&sd, s) || (!one && !drv_open(&td, d))) {
		err = FM_ERR_IO;
	} else {
		TRACE("inhibit source");
		inhibit(&sd, 1); // DOS lets go of both drives
		TRACE("inhibit target");
		if (!one)
			inhibit(&td, 1);
		TRACE("inhibited");
		err = copy(one, written);
		// A target left half-copied has the source's bootblock but not
		// its root block: AmigaDOS would try to mount it and put up "Not
		// a DOS disk". Clear its first track so it reads as not DOS.
		if (err && *written && dst->open) {
			memset(vbuf, 0, tsize);
			cmd(dst, TD_FORMAT, vbuf, tsize, offset(dst, 0));
			cmd(dst, CMD_UPDATE, 0, 0, 0);
		}
	}
	drv_close(&sd); // motors off, drives back to DOS
	if (!one)
		drv_close(&td);
	free_bufs();
	return err;
}

int fm_diskcopy_left_alone(void) {
	return left_alone;
}

// ---- Format (change format-disk) ----------------------------------------------

static ULONG bad_track;

ULONG fm_format_bad_track(void) {
	return bad_track;
}

// The boot code (our own, the usual sequence): find dos.library's
// resident and return its init routine in a0 with d0 = 0, which strap
// then starts; d0 = -1 if there is none.
static const UBYTE boot_code[38] = {
	0x43, 0xfa, 0x00, 0x18,       // lea dosname(pc),a1
	0x4e, 0xae, 0xff, 0xa0,       // jsr FindResident(a6)
	0x4a, 0x80, 0x67, 0x0a,       // tst.l d0 / beq.s fail
	0x20, 0x40,                   // move.l d0,a0
	0x20, 0x68, 0x00, 0x16,       // move.l rt_Init(a0),a0
	0x70, 0x00, 0x4e, 0x75,       // moveq #0,d0 / rts
	0x70, 0xff, 0x4e, 0x75,       // fail: moveq #-1,d0 / rts
	'd', 'o', 's', '.', 'l', 'i', 'b', 'r', 'a', 'r', 'y', 0
};

// Byte offset of block blk of the drive's partition.
static ULONG blk_off(const struct fm_drive_dev *d, ULONG blk) {
	return (d->low_cyl * d->heads * d->secs + blk) * d->block;
}

static ULONG sum_neg(const ULONG *b, int n, int skip) {
	ULONG s = 0;
	int i;
	for (i = 0; i < n; i++)
		if (i != skip)
			s += b[i];
	return (ULONG)-(LONG)s;
}

static void bcpl_name(UBYTE *at, const char *name) {
	int n = (int)strlen(name);
	if (n > 30)
		n = 30;
	at[0] = (UBYTE)n;
	memcpy(at + 1, name, (unsigned long)n);
}

// An OFS volume written block by block (1.3's ROM file system has no
// ACTION_FORMAT): boot block "DOS\0", the root block in the middle of
// the disk and its bitmap after it, every other block free.
static int write_ofs(struct drv *v, const struct fm_drive_dev *d,
		     const char *name) {
	ULONG *b = (ULONG *)vbuf, *m = b + 128;
	ULONG blocks = d->cyls * d->heads * d->secs, root = blocks / 2, n;
	struct DateStamp ds;

	if (d->block != 512 || tsize < 1024 || blocks - 2 > 127 * 32)
		return FM_ERR_NOTSUP;
	DateStamp(&ds);
	memset(b, 0, 1024);
	b[0] = 0x444F5300UL; // "DOS\0", not bootable
	b[2] = root;
	if (cmd(v, CMD_WRITE, b, 1024, blk_off(d, 0)))
		return FM_ERR_IO;
	memset(b, 0, 1024);
	b[0] = 2;                     // T_HEADER
	b[3] = 72;                    // hash table size
	b[78] = 0xFFFFFFFFUL;         // bitmap valid
	b[79] = root + 1;             // the bitmap block
	b[105] = (ULONG)ds.ds_Days;   // root changed
	b[106] = (ULONG)ds.ds_Minute;
	b[107] = (ULONG)ds.ds_Tick;
	bcpl_name((UBYTE *)b + 432, name);
	b[118] = (ULONG)ds.ds_Days;   // volume changed
	b[119] = (ULONG)ds.ds_Minute;
	b[120] = (ULONG)ds.ds_Tick;
	b[121] = (ULONG)ds.ds_Days;   // created
	b[122] = (ULONG)ds.ds_Minute;
	b[123] = (ULONG)ds.ds_Tick;
	b[127] = 1;                   // ST_ROOT
	b[5] = sum_neg(b, 128, 5);
	for (n = 2; n < blocks; n++) // bit set = free, block 2 is bit 0
		if (n != root && n != root + 1)
			m[1 + (n - 2) / 32] |= 1UL << ((n - 2) & 31);
	m[0] = sum_neg(m, 128, 0);
	if (cmd(v, CMD_WRITE, b, 1024, blk_off(d, root)))
		return FM_ERR_IO;
	cmd(v, CMD_UPDATE, 0, 0, 0);
	return 0;
}

// The file system writes its new, empty volume (the drive is inhibited).
static int init_fs(struct drv *v, const struct fm_drive_dev *d,
		   const char *name, ULONG dostype) {
	if (DOSBase->dl_lib.lib_Version >= 36) {
		static char dn[FM_DEV_NAME + 2];
		APTR old;
		BOOL ok;
		LONG e;
		int l = (int)strlen(d->name);
		memcpy(dn, d->name, (unsigned long)l);
		dn[l] = ':';
		dn[l + 1] = 0;
		old = fm_sys_quiet();
		ok = Format((CONST_STRPTR)dn, (CONST_STRPTR)name, dostype);
		e = ok ? 0 : IoErr();
		fm_sys_loud(old);
		if (ok)
			return 0;
		bad_track = (ULONG)-1;
		return e == ERROR_DISK_WRITE_PROTECTED ? FM_ERR_PROT : FM_ERR_IO;
	}
	{
		static UBYTE bn[32] __attribute__((aligned(4)));
		LONG r2 = 0;
		bcpl_name(bn, name);
		if (fm_doslist_packet2(d->handler, ACTION_FORMAT,
				       (LONG)((ULONG)bn >> 2), (LONG)dostype, &r2))
			return 0;
		if (d->floppy && v->open && dostype == 0x444F5300UL)
			return write_ofs(v, d, name);
		bad_track = (ULONG)-1;
		return r2 == ERROR_DISK_WRITE_PROTECTED ? FM_ERR_PROT : FM_ERR_IO;
	}
}

// Make the floppy start the Amiga: our boot code in its first two blocks.
static int write_boot(struct drv *v, const struct fm_drive_dev *d,
		      ULONG dostype) {
	ULONG *b = (ULONG *)vbuf, s = 0, i;
	memset(b, 0, 1024);
	b[0] = dostype;
	b[2] = d->cyls * d->heads * d->secs / 2; // the root block
	memcpy((UBYTE *)b + 12, boot_code, sizeof(boot_code));
	for (i = 0; i < 256; i++) { // the boot block sum, carries wrapped
		ULONG x = s + b[i];
		s = x < s ? x + 1 : x;
	}
	b[1] = ~s;
	if (cmd(v, CMD_WRITE, b, 1024, blk_off(d, 0)))
		return FM_ERR_IO;
	cmd(v, CMD_UPDATE, 0, 0, 0);
	return 0;
}

static int all_zero(const ULONG *b, ULONG n) {
	for (n /= 4; n; n--)
		if (*b++)
			return 0;
	return 1;
}

int fm_format(const struct fm_drive_dev *d, const char *name, ULONG dostype,
	      int flags, const struct fm_fmt_ui *u) {
	int v36 = SysBase->LibNode.lib_Version >= 36, err = 0;
	ULONG mem = (v36 ? MEMF_PUBLIC : MEMF_CHIP) | MEMF_CLEAR, t, mark;
	struct drv *v = &sd;

	bad_track = 0;
	left_alone = 0;
	memset(&sd, 0, sizeof(sd));
	sd.sig = -1;
	sd.d = d;
	tsize = d->secs * d->block;
	tracks = d->cyls * d->heads;
	vbuf = cbuf = 0;
	nbuf = 0;
	if (d->floppy) {
		if (tracks > MAX_TRACKS)
			return FM_ERR_NOTSUP;
		vbuf = AllocMem(tsize, mem); // the empty track, block scratch
		if (vbuf && (flags & FM_FMT_VERIFY))
			cbuf = AllocMem(tsize, mem); // the read-back
		if (!vbuf || ((flags & FM_FMT_VERIFY) && !cbuf)) {
			free_bufs();
			return FM_ERR_NOMEM;
		}
		if (!drv_open(v, d))
			err = FM_ERR_IO;
		else if (!has_disk(v))
			err = FM_ERR_NOTFOUND;
		else if (write_protected(v))
			err = FM_ERR_PROT;
	} else if (!(flags & FM_FMT_QUICK))
		err = FM_ERR_NOTSUP;
	if (!err) {
		inhibit(v, 1); // DOS lets go of the drive
		if (left_alone)
			err = FM_ERR_INUSE; // (1.3 twin: it would not answer)
	}
	if (!err && d->floppy && !(flags & FM_FMT_QUICK)) {
		mark = changes(v);
		for (t = 0; t < tracks && !err; t++) {
			LONG e;
			if (u->step(u->user, t, tracks, 0)) {
				err = FM_ERR_CANCEL;
				break;
			}
			if (changes(v) != mark) {
				err = FM_ERR_NOTFOUND; // the disk was changed
				break;
			}
			memset(vbuf, 0, tsize);
			e = cmd(v, TD_FORMAT, vbuf, tsize, offset(v, t));
			if (e == TDERR_WriteProt)
				err = FM_ERR_PROT;
			else if (e) {
				err = FM_ERR_IO;
				bad_track = t;
			} else if (flags & FM_FMT_VERIFY) {
				if (u->step(u->user, t, tracks, 1)) {
					err = FM_ERR_CANCEL;
					break;
				}
				cmd(v, CMD_UPDATE, 0, 0, 0);
				cmd(v, CMD_CLEAR, 0, 0, 0); // the disk, not the cache
				if (rd(v, t, cbuf) || !all_zero((const ULONG *)cbuf, tsize)) {
					err = FM_ERR_IO;
					bad_track = t;
				}
			}
		}
		cmd(v, CMD_UPDATE, 0, 0, 0);
	}
	if (!err)
		err = init_fs(v, d, name, dostype);
	if (!err && (flags & FM_FMT_BOOT) && d->floppy && v->open)
		err = write_boot(v, d, dostype);
	drv_close(v); // motor off, the drive back to DOS: it reads the disk
	free_bufs();
	return err;
}
