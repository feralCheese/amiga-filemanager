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
#include <inline/exec.h>

extern struct ExecBase *SysBase;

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
// Memory left free while buffers are taken: chip RAM for the screen,
// windows and requesters (more from 2.0 on, where other programs run
// alongside), and some other memory for everything else.
#define RESERVE_CHIP_13 (24UL * 1024)
#define RESERVE_CHIP_20 (64UL * 1024)
#define RESERVE_FAST    (64UL * 1024)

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
static ULONG nlent; // buf[0..nlent) lie in the borrowed archive pool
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
	while (nbuf > nlent)
		FreeMem(buf[--nbuf], tsize);
	nbuf = nlent = 0;
	if (vbuf)
		FreeMem(vbuf, tsize);
	if (cbuf)
		FreeMem(cbuf, tsize);
	vbuf = cbuf = 0;
}

// Take track buffers of one memory type while it stays above its reserve.
static void take_type(ULONG type, ULONG reserve, ULONG want) {
	while (nbuf < want && AvailMem(type) >= tsize + reserve) {
		buf[nbuf] = AllocMem(tsize, type);
		if (!buf[nbuf])
			break;
		nbuf++;
	}
}

// One track buffer for two drives; for one, as many as fit - the whole
// disk when memory allows, so it is read in one pass and written after a
// single swap. Every kind of memory is used: the archive codecs' idle
// pool, then fast RAM (on 1.3 also a trapdoor's slow RAM), then chip RAM,
// each kept above its reserve.
static int take_bufs(int one) {
	int v36 = SysBase->LibNode.lib_Version >= 36;
	ULONG want = one ? tracks : 1;

	nbuf = nlent = 0;
	vbuf = AllocMem(tsize, v36 ? MEMF_PUBLIC : MEMF_CHIP);
	if (!vbuf)
		return 0;
	if (!v36 && !(cbuf = AllocMem(tsize, MEMF_CHIP)))
		return 0;
	if (one) { // the archive codecs' pool is idle now: tracks there too
		ULONG size;
		UBYTE *p = (UBYTE *)fm_pool_lend(FM_POOL_ARCHIVE, &size);
		if (p)
			for (; size >= tsize && nbuf < want; size -= tsize, p += tsize)
				buf[nbuf++] = p;
		nlent = nbuf;
	}
	take_type(MEMF_FAST, RESERVE_FAST, want);
	take_type(MEMF_CHIP, v36 ? RESERVE_CHIP_20 : RESERVE_CHIP_13, want);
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
			mark = changes(dst);
			for (;;) {
				if (!get_disk(src, FM_DC_SOURCE, 1, 1, mark))
					return FM_ERR_CANCEL;
				if (!last_crc || (rd(src, tracks - 1, vbuf) == 0
				    && fm_crc32(0, (const UBYTE *)vbuf, tsize)
					   == last_crc))
					break;
				if (!ask(FM_DC_WRONG, src, 0, 0))
					return FM_ERR_CANCEL;
				mark = changes(src);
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
