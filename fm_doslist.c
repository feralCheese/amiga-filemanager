// fm_doslist - AmigaDOS volume enumeration from the DosList (task 2.1).
//
// Kickstart 1.3 (V34) has no LockDosList(); the documented 1.3-era way is
// DOSBase->dl_Root -> rn_Info (BPTR DosInfo) -> di_DevInfo (BPTR head),
// walked under Forbid(). All link/name fields are BPTR/BSTR (byte address
// >> 2, 0 = NULL); names are BCPL strings [len][chars].
//
// Do not assume DOS structures live in chip RAM: on an A500 with trapdoor
// "slow" RAM ($C00000) dos.library allocates them there. Never read words
// or longwords through an odd address (68000 address error).
#include "support/gcc8_c_support.h"
#include "fm_doslist.h"
#include "fm_str.h"
#include "fm_sys.h"

#include <exec/types.h>
#include <exec/execbase.h>
#include <string.h>
#include <proto/dos.h>
#include <dos/dosextens.h>
#include <dos/filehandler.h>
#include <inline/dos.h>
#include <inline/exec.h>
#include <dos/dos.h>

extern struct ExecBase *SysBase;

#define DOSLIST_MAX_NODES 64 // guard against a corrupt (cyclic) list

// Byte address of the first DosList node, as of the last fm_doslist_find().
// Never kept across walks: a volume is linked in at the head when a disk
// is mounted, and the old head may be freed when one is removed.
static ULONG head_addr = 0;

// BPTR/BSTR (byte address >> 2) to byte address; 0 stays 0.
static ULONG addr_of(BPTR bp) {
	return ((ULONG)bp) << 2;
}

int fm_doslist_find(void) {
	struct RootNode *root;
	struct DosInfo *info;

	head_addr = 0;
	if (!DOSBase)
		return 0;
	root = DOSBase->dl_Root;
	if (!root || ((ULONG)root & 1))
		return 0;
	info = (struct DosInfo *)addr_of(root->rn_Info);
	if (!info)
		return 0;
	head_addr = addr_of(info->di_DevInfo);
	return head_addr != 0;
}

LONG fm_doslist_head_offset(void) {
	return (LONG)head_addr;
}

// Copy a BSTR name into out (NUL-terminated), stripping a trailing ':'.
// Returns the length, 0 when absent/empty.
static int copy_bstr(BSTR name, char *out, int max) {
	const UBYTE *p = (const UBYTE *)addr_of(name);
	int len, i;

	if (!p)
		return 0;
	len = p[0];
	if (len > 0 && p[len] == ':')
		len--;
	if (len > max - 1)
		len = max - 1;
	for (i = 0; i < len; i++)
		out[i] = (char)p[1 + i];
	out[len] = 0;
	return len;
}

// Walk the list under Forbid(), filling kind[]/path[] with "NAME:" for
// device, assign and volume nodes. Duplicate names are merged.
int fm_doslist_enumerate(UBYTE kind[], char path[][FM_MAX_PATH], int max) {
	int count = 0;
	int guard = 0;
	BPTR p;

	if (!DOSBase)
		return FM_ERR_NOMEM;
	Forbid();
	if (!fm_doslist_find()) {
		Permit();
		return 0;
	}
	p = (BPTR)(head_addr >> 2);
	while (p != 0 && count < max && guard++ < DOSLIST_MAX_NODES) {
		struct DosList *node = (struct DosList *)addr_of(p);
		LONG t = node->dol_Type;

		if (t == FM_DOSL_DEVICE || t == FM_DOSL_ASSIGN
			|| t == FM_DOSL_VOLUME) {
			char nm[FM_MAX_PATH];
			int len = copy_bstr(node->dol_Name, nm, FM_MAX_PATH - 1);
			int j, dup = 0;

			if (len > 0) {
				nm[len++] = ':';
				nm[len] = 0;
				for (j = 0; j < count; j++)
					if (strncmp(path[j], nm,
						(unsigned long)len + 1) == 0)
						dup = 1;
				if (!dup) {
					for (j = 0; j <= len; j++)
						path[count][j] = nm[j];
					kind[count] = (UBYTE)t;
					count++;
				}
			}
		}
		p = node->dol_Next;
	}
	Permit();
	return count;
}

// ---- console report (task verification) -----------------------------------

static void con_str(BPTR out, const char *s) {
	Write(out, (STRPTR)s, (unsigned long)strlen(s));
}

void fm_doslist_report_console(void) {
	// Static, not stack: 24 * FM_MAX_PATH would eat most of a 4K CLI stack.
	static UBYTE kind[24];
	static char path[24][FM_MAX_PATH];
	int n, i;
	BPTR out;

	if (!DOSBase || !(out = Output()))
		return;
	n = fm_doslist_enumerate(kind, path, 24);
	if (n < 0) {
		con_str(out, "task2.1: enumerate failed\n");
		return;
	}
	if (n == 0) {
		con_str(out, "task2.1: no volumes found\n");
		return;
	}
	{
		char hdr[16];
		int k = 0;
		con_str(out, "task2.1: ");
		if (n >= 10)
			hdr[k++] = (char)('0' + n / 10);
		hdr[k++] = (char)('0' + n % 10);
		hdr[k++] = ':';
		hdr[k] = 0;
		con_str(out, hdr);
	}
	for (i = 0; i < n; i++) {
		static const char tag[3] = { 'D', 'A', 'V' };
		char t[4] = { ' ', tag[kind[i] < 3 ? kind[i] : 0], '=', 0 };
		con_str(out, t);
		con_str(out, path[i]);
	}
	con_str(out, "\n");
}

// ---- mounted volumes (tree roots, task 3.2) ---------------------------------

static int same_ci(const char *a, const char *b); // (below)
static int readable(ULONG a);

// A volume node's id: its name (case ignored) and creation date.
static ULONG volume_id(const struct DosList *v) {
	const struct DateStamp *d = &v->dol_misc.dol_volume.dol_VolumeDate;
	char nm[FM_MAX_NAME];
	ULONG h = 5381;
	int i;
	copy_bstr(v->dol_Name, nm, FM_MAX_NAME);
	for (i = 0; nm[i]; i++)
		h = h * 33 + (UBYTE)fm_lower((UBYTE)nm[i]);
	h = h * 33 + (ULONG)d->ds_Days;
	h = h * 33 + (ULONG)d->ds_Minute;
	h = h * 33 + (ULONG)d->ds_Tick;
	return h ? h : 1;
}

// The device node served by task, its name into dev ("" if none). Forbid().
static void drive_of_task(struct MsgPort *task, char *dev) {
	BPTR q = (BPTR)(head_addr >> 2);
	int g = 0;
	dev[0] = 0;
	while (q != 0 && g++ < DOSLIST_MAX_NODES) {
		struct DosList *d = (struct DosList *)addr_of(q);
		if (d->dol_Type == FM_DOSL_DEVICE && d->dol_Task == task) {
			copy_bstr(d->dol_Name, dev, FM_DEV_NAME);
			return;
		}
		q = d->dol_Next;
	}
}

// 1 if volume v is no longer in the drive of the handler at port, though the
// DOS list says so. From 2.0 on a file system keeps a removed disk's node
// alive while a program watches a drawer on it (StartNotify), as this one
// does for the drawer it shows: AmigaDOS then takes the next disk in that
// drive for it. The handler answers from what it knows; no disk is read.
static int volume_gone(struct MsgPort *port, const struct DosList *v) {
	static struct InfoData inf __attribute__((aligned(4)));
	if (DOSBase->dl_lib.lib_Version < 36)
		return 0;
	memset(&inf, 0, sizeof(inf));
	if (!fm_doslist_packet(port, ACTION_DISK_INFO, (LONG)((ULONG)&inf >> 2), 0))
		return 0;
	return inf.id_DiskType == ID_NO_DISK_PRESENT
	       || (inf.id_VolumeNode
		   && (struct DosList *)addr_of(inf.id_VolumeNode) != v);
}

int fm_doslist_volumes(char name[][FM_MAX_NAME], char dev[][FM_DEV_NAME],
		       ULONG id[], int max) {
	struct { struct MsgPort *task; struct DosList *node; } vol[16];
	int count = 0, guard = 0, i, j, k;
	BPTR p;

	if (!DOSBase)
		return FM_ERR_NOMEM;
	if (max > 16)
		max = 16;
	Forbid();
	if (!fm_doslist_find()) {
		Permit();
		return 0;
	}
	p = (BPTR)(head_addr >> 2);
	while (p != 0 && count < max && guard++ < DOSLIST_MAX_NODES) {
		struct DosList *v = (struct DosList *)addr_of(p);

		// A volume is mounted while its handler task is set; a volume
		// whose disk was removed stays listed with dol_Task == NULL.
		if (v->dol_Type == FM_DOSL_VOLUME && v->dol_Task
			&& copy_bstr(v->dol_Name, name[count], FM_MAX_NAME) > 0) {
			drive_of_task(v->dol_Task, dev[count]);
			id[count] = volume_id(v);
			vol[count].task = v->dol_Task;
			vol[count].node = v;
			count++;
		}
		p = v->dol_Next;
	}
	Permit();
	for (i = 0; i < count; i++) // disks that have left their floppy drive
		if (dev[i][0] && fm_doslist_drive_kind(dev[i]) == FM_DRIVE_FLOPPY
		    && volume_gone(vol[i].task, vol[i].node)) {
			count--;
			for (k = i--; k < count; k++) {
				memcpy(name[k], name[k + 1], FM_MAX_NAME);
				memcpy(dev[k], dev[k + 1], FM_DEV_NAME);
				id[k] = id[k + 1];
				vol[k] = vol[k + 1];
			}
		}
	// Volumes that share a name are reached through their drives.
	{
		UBYTE twin[16];
		for (i = 0; i < count; i++)
			for (twin[i] = 0, j = 0; j < count; j++)
				if (i != j && same_ci(name[i], name[j]))
					twin[i] = 1;
		for (i = 0; i < count; i++)
			if (twin[i] && dev[i][0]) {
				memset(name[i], 0, FM_MAX_NAME);
				memcpy(name[i], dev[i], FM_DEV_NAME);
			}
	}
	return count;
}

int fm_doslist_volume_in(const char *dev, char *out) {
	char d[FM_DEV_NAME];
	int guard = 0, found = 0;
	BPTR p;
	if (!DOSBase || !dev[0])
		return 0;
	Forbid();
	if (fm_doslist_find())
		for (p = (BPTR)(head_addr >> 2); p && !found
		     && guard++ < DOSLIST_MAX_NODES;) {
			struct DosList *v = (struct DosList *)addr_of(p);
			if (v->dol_Type == FM_DOSL_VOLUME && v->dol_Task) {
				drive_of_task(v->dol_Task, d);
				if (same_ci(d, dev))
					found = copy_bstr(v->dol_Name, out, FM_MAX_NAME) > 0;
			}
			p = v->dol_Next;
		}
	Permit();
	return found;
}

ULONG fm_doslist_lock_id(LONG lock, char *dev) {
	struct FileLock *fl = (struct FileLock *)addr_of(lock);
	struct DosList *v;
	ULONG id = 0;
	dev[0] = 0;
	if (!DOSBase || !lock || !readable((ULONG)fl) || !fl->fl_Volume)
		return 0;
	Forbid();
	v = (struct DosList *)addr_of(fl->fl_Volume);
	if (fm_doslist_find() && readable((ULONG)v)
	    && v->dol_Type == FM_DOSL_VOLUME && v->dol_Task) {
		id = volume_id(v);
		drive_of_task(v->dol_Task, dev);
	}
	Permit();
	return id;
}

int fm_doslist_is_drive(const char *name) {
	return fm_doslist_leads_somewhere(name, 2);
}

// drives: 1 = volumes and drives, 2 = only drives.
int fm_doslist_leads_somewhere(const char *name, int drives) {
	char nm[FM_MAX_NAME];
	int guard = 0, found = 0;
	BPTR p;
	if (!DOSBase)
		return 0;
	Forbid();
	if (fm_doslist_find())
		for (p = (BPTR)(head_addr >> 2); p && !found
		     && guard++ < DOSLIST_MAX_NODES;) {
			struct DosList *v = (struct DosList *)addr_of(p);
			if ((drives < 2 && v->dol_Type == FM_DOSL_VOLUME && v->dol_Task)
			    || (drives && v->dol_Type == FM_DOSL_DEVICE))
				found = copy_bstr(v->dol_Name, nm, FM_MAX_NAME) > 0
					&& same_ci(nm, name);
			p = v->dol_Next;
		}
	Permit();
	return found;
}

// ---- drive kinds (change drive-icons) ----------------------------------------
// A device node's dn_Startup is usually a FileSysStartupMsg (device driver,
// unit, DosEnvec with the DosType), but some handlers keep a number or a
// string there: every pointer is checked before it is followed (RAM that
// exec knows, or ROM, where built-in names may live) and the message must
// look sane. Names are matched without case; the tables are the place to
// add a newly seen driver or file system.

struct drive_info {
	char name[FM_DEV_NAME]; // the drive, "DF0"
	char dev[32];           // device driver, "trackdisk.device", or ""
	ULONG unit;
	ULONG dostype;          // 0 when not known
	char handler[32];       // handler file, "L:CDFileSystem", or ""
};

static int lc(int c) {
	return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
}

static int same_ci(const char *a, const char *b) {
	while (*a && lc(*a) == lc(*b)) {
		a++;
		b++;
	}
	return !*a && !*b;
}

static int has_ci(const char *hay, const char *needle) {
	for (; *hay; hay++) {
		int i = 0;
		while (needle[i] && lc(hay[i]) == lc(needle[i]))
			i++;
		if (!needle[i])
			return 1;
	}
	return 0;
}

static int readable(ULONG a) {
	if (!a || (a & 1))
		return 0;
	if (a >= 0xE00000UL && a < 0x1000000UL) // ROM (and extended ROM)
		return 1;
	return TypeOfMem((APTR)a) != 0;
}

// A BSTR into out if it is readable, 1..max-1 printable characters.
static int bstr_ok(BPTR b, char *out, int max) {
	const UBYTE *p = (const UBYTE *)addr_of(b);
	int len, i;
	out[0] = 0;
	if (!readable((ULONG)p))
		return 0;
	len = p[0];
	if (len > 1 && p[len] == 0) // C-built BSTRs often count their NUL
		len--;
	if (len < 1 || len > max - 1)
		return 0;
	for (i = 0; i < len; i++) {
		if (p[1 + i] < 32 || p[1 + i] > 126)
			return 0;
		out[i] = (char)p[1 + i];
	}
	out[len] = 0;
	return 1;
}

// Called under Forbid with a device node.
static void drive_info_of(struct DosList *d, struct drive_info *di) {
	struct DeviceNode *dn = (struct DeviceNode *)d;
	ULONG st = (ULONG)dn->dn_Startup;

	di->dev[0] = di->handler[0] = 0;
	di->unit = di->dostype = 0;
	copy_bstr(d->dol_Name, di->name, FM_DEV_NAME);
	bstr_ok(dn->dn_Handler, di->handler, (int)sizeof(di->handler));
	if (st > 0x400 && readable(st << 2)) { // not a small number
		struct FileSysStartupMsg *fs =
			(struct FileSysStartupMsg *)addr_of((BPTR)st);
		if (bstr_ok(fs->fssm_Device, di->dev, (int)sizeof(di->dev))) {
			ULONG *env = (ULONG *)addr_of(fs->fssm_Environ);
			di->unit = fs->fssm_Unit;
			if (readable((ULONG)env) && env[DE_TABLESIZE] >= DE_DOSTYPE
			    && env[DE_TABLESIZE] < 64)
				di->dostype = env[DE_DOSTYPE];
		} else
			di->dev[0] = 0; // a string or a number, not a message
	}
}

static const char *const floppy_devs[] = {
	"trackdisk.device", "mfm.device", "diskspare.device", 0
};
static const char *const cd_devs[] = { "cd.device", "cdtv.device", 0 };
// Network file systems, and emulators' host folders: WinUAE, FS-UAE and
// Amiberry mount them with the "uaefs" handler (hardfiles have none).
static const char *const net_handlers[] = {
	"uaefs", "smbfs", "smb-handler", "nfs", "ftp", "netfs", "samba", 0
};

static int in_list(const char *s, const char *const *list, int sub) {
	int i;
	for (i = 0; list[i]; i++)
		if (sub ? has_ci(s, list[i]) : same_ci(s, list[i]))
			return 1;
	return 0;
}

static int classify(const struct drive_info *di) {
	ULONG t3 = di->dostype >> 8;
	if (same_ci(di->name, "RAM") || same_ci(di->dev, "ramdrive.device"))
		return FM_DRIVE_RAM;
	if (in_list(di->dev, floppy_devs, 0))
		return FM_DRIVE_FLOPPY;
	if (!di->dev[0] && (di->name[0] == 'D' || di->name[0] == 'd')
	    && (di->name[1] == 'F' || di->name[1] == 'f')
	    && di->name[2] >= '0' && di->name[2] <= '3' && !di->name[3])
		return FM_DRIVE_FLOPPY;
	if (t3 == 0x434430UL /* CD0x */ || t3 == 0x434446UL /* CDFx */
	    || t3 == 0x554446UL /* UDFx */ || has_ci(di->handler, "cd")
	    || in_list(di->dev, cd_devs, 0))
		return FM_DRIVE_CD;
	if (in_list(di->handler, net_handlers, 1))
		return FM_DRIVE_NET;
	return FM_DRIVE_HD;
}

int fm_doslist_drive_kind(const char *dev) {
	struct drive_info di;
	BPTR p;
	int guard = 0, kind = -1;

	if (!DOSBase || !dev || !dev[0])
		return FM_DRIVE_HD;
	Forbid();
	if (fm_doslist_find()) {
		p = (BPTR)(head_addr >> 2);
		while (p && guard++ < DOSLIST_MAX_NODES && kind < 0) {
			struct DosList *d = (struct DosList *)addr_of(p);
			char nm[FM_DEV_NAME];
			if (d->dol_Type == FM_DOSL_DEVICE
			    && copy_bstr(d->dol_Name, nm, FM_DEV_NAME) > 0
			    && same_ci(nm, dev)) {
				drive_info_of(d, &di);
				kind = classify(&di);
			}
			p = d->dol_Next;
		}
	}
	Permit();
	return kind < 0 ? FM_DRIVE_HD : kind;
}

// ---- drives without a usable disk (change tree-improvements) ------------------

// A device node that is a disk drive: its startup is a FileSysStartupMsg
// naming an exec device, with a readable environment. (Handlers such as
// CON:, SER: or PRT: keep a number or a string there instead.)
static int is_disk_drive(struct DosList *d) {
	struct DeviceNode *dn = (struct DeviceNode *)d;
	ULONG st = (ULONG)dn->dn_Startup;
	struct FileSysStartupMsg *fs;
	char dev[32];
	int l;

	if (st <= 0x400 || !readable(st << 2))
		return 0;
	fs = (struct FileSysStartupMsg *)addr_of((BPTR)st);
	if (!bstr_ok(fs->fssm_Device, dev, (int)sizeof(dev))
	    || !readable(addr_of(fs->fssm_Environ)))
		return 0;
	l = (int)strlen(dev);
	return l > 7 && has_ci(dev + l - 7, ".device");
}

// A packet sent the way DoPkt does (which 1.3 lacks), replying to this
// process's own port.
LONG fm_doslist_packet(struct MsgPort *port, LONG type, LONG arg1,
		       LONG *res2) {
	return fm_doslist_packet2(port, type, arg1, 0, res2);
}

LONG fm_doslist_packet2(struct MsgPort *port, LONG type, LONG arg1,
			LONG arg2, LONG *res2) {
	return fm_doslist_packet4(port, type, arg1, arg2, 0, 0, res2);
}

LONG fm_doslist_packet4(struct MsgPort *port, LONG type, LONG arg1,
			LONG arg2, LONG arg3, LONG arg4, LONG *res2) {
	static struct StandardPacket sp __attribute__((aligned(4)));
	struct Process *me = (struct Process *)FindTask(0);
	struct MsgPort *reply = &me->pr_MsgPort;
	APTR old;

	if (!port)
		return 0;
	// A file system that looks at its disk because of this packet puts
	// up its requesters ("Not a DOS disk in unit 0") on the sender's
	// window: none for these (change disk-copy).
	old = fm_sys_quiet();
	memset(&sp, 0, sizeof(sp));
	sp.sp_Msg.mn_Node.ln_Name = (char *)&sp.sp_Pkt;
	sp.sp_Msg.mn_ReplyPort = reply;
	sp.sp_Pkt.dp_Link = &sp.sp_Msg;
	sp.sp_Pkt.dp_Port = reply;
	sp.sp_Pkt.dp_Type = type;
	sp.sp_Pkt.dp_Arg1 = arg1;
	sp.sp_Pkt.dp_Arg2 = arg2;
	sp.sp_Pkt.dp_Arg3 = arg3;
	sp.sp_Pkt.dp_Arg4 = arg4;
	PutMsg(port, &sp.sp_Msg);
	WaitPort(reply);
	GetMsg(reply);
	fm_sys_loud(old);
	if (res2)
		*res2 = sp.sp_Pkt.dp_Res2;
	return sp.sp_Pkt.dp_Res1;
}

// What the handler at port says about its disk: id_DiskType from
// ACTION_DISK_INFO. -2 when the packet failed.
static LONG disk_type(struct MsgPort *port) {
	static struct InfoData id __attribute__((aligned(4)));
	memset(&id, 0, sizeof(id));
	return fm_doslist_packet(port, ACTION_DISK_INFO,
				 (LONG)((ULONG)&id >> 2), 0)
		       ? id.id_DiskType : -2;
}

// ---- floppy drives as devices (change disk-copy) -------------------------------

// Called under Forbid with a device node: 1 and *out for a floppy drive.
static int floppy_of(struct DosList *d, struct fm_drive_dev *out) {
	struct DeviceNode *dn = (struct DeviceNode *)d;
	struct FileSysStartupMsg *fs;
	struct drive_info di;
	ULONG *env;

	if (d->dol_Type != FM_DOSL_DEVICE || !is_disk_drive(d))
		return 0;
	drive_info_of(d, &di); // a floppy by its driver, not just its shape
	if (classify(&di) != FM_DRIVE_FLOPPY)
		return 0;
	fs = (struct FileSysStartupMsg *)addr_of(dn->dn_Startup);
	env = (ULONG *)addr_of(fs->fssm_Environ);
	if (env[DE_TABLESIZE] < DE_UPPERCYL || env[DE_TABLESIZE] >= 64)
		return 0;
	if (env[DE_NUMHEADS] != 2 || env[DE_SIZEBLOCK] != 128
	    || (env[DE_BLKSPERTRACK] != 11 && env[DE_BLKSPERTRACK] != 22)
	    || env[DE_UPPERCYL] < env[DE_LOWCYL]
	    || env[DE_UPPERCYL] - env[DE_LOWCYL] + 1 != 80)
		return 0;
	copy_bstr(d->dol_Name, out->name, FM_DEV_NAME);
	bstr_ok(fs->fssm_Device, out->device, (int)sizeof(out->device));
	out->unit = fs->fssm_Unit;
	out->flags = fs->fssm_Flags;
	out->low_cyl = env[DE_LOWCYL];
	out->cyls = env[DE_UPPERCYL] - env[DE_LOWCYL] + 1;
	out->heads = env[DE_NUMHEADS];
	out->secs = env[DE_BLKSPERTRACK];
	out->block = env[DE_SIZEBLOCK] * 4;
	out->handler = d->dol_Task;
	out->dostype = env[DE_TABLESIZE] >= DE_DOSTYPE ? env[DE_DOSTYPE]
						       : 0x444F5300UL;
	out->floppy = 1;
	return 1;
}

// Format (change format-disk): a floppy, or a disk drive Format() or
// ACTION_FORMAT can prepare - a partition, RAD: (ramdrive.device; the
// RAM: handler itself has no device).
static int format_of(struct DosList *d, struct fm_drive_dev *out) {
	struct DeviceNode *dn = (struct DeviceNode *)d;
	struct FileSysStartupMsg *fs;
	struct drive_info di;
	ULONG *env;
	int kind;

	if (floppy_of(d, out))
		return 1;
	if (d->dol_Type != FM_DOSL_DEVICE || !is_disk_drive(d))
		return 0;
	drive_info_of(d, &di);
	kind = classify(&di);
	if (kind == FM_DRIVE_RAM ? !same_ci(di.dev, "ramdrive.device")
				 : kind != FM_DRIVE_HD)
		return 0;
	fs = (struct FileSysStartupMsg *)addr_of(dn->dn_Startup);
	env = (ULONG *)addr_of(fs->fssm_Environ);
	if (env[DE_TABLESIZE] < DE_UPPERCYL || env[DE_TABLESIZE] >= 64
	    || env[DE_UPPERCYL] < env[DE_LOWCYL] || !env[DE_NUMHEADS]
	    || !env[DE_BLKSPERTRACK] || !env[DE_SIZEBLOCK])
		return 0;
	copy_bstr(d->dol_Name, out->name, FM_DEV_NAME);
	bstr_ok(fs->fssm_Device, out->device, (int)sizeof(out->device));
	out->unit = fs->fssm_Unit;
	out->flags = fs->fssm_Flags;
	out->low_cyl = env[DE_LOWCYL];
	out->cyls = env[DE_UPPERCYL] - env[DE_LOWCYL] + 1;
	out->heads = env[DE_NUMHEADS];
	out->secs = env[DE_BLKSPERTRACK];
	out->block = env[DE_SIZEBLOCK] * 4;
	out->handler = d->dol_Task;
	out->dostype = di.dostype ? di.dostype : 0x444F5300UL;
	out->floppy = 0;
	return 1;
}

int fm_doslist_format_dev(const char *dev, struct fm_drive_dev *out) {
	BPTR p;
	int guard = 0, found = 0;
	char nm[FM_DEV_NAME];

	if (!DOSBase || !dev || !dev[0])
		return 0;
	Forbid();
	if (fm_doslist_find()) {
		p = (BPTR)(head_addr >> 2);
		while (p && guard++ < DOSLIST_MAX_NODES && !found) {
			struct DosList *d = (struct DosList *)addr_of(p);
			if (d->dol_Type == FM_DOSL_DEVICE
			    && copy_bstr(d->dol_Name, nm, FM_DEV_NAME) > 0
			    && same_ci(nm, dev))
				found = format_of(d, out);
			p = d->dol_Next;
		}
	}
	Permit();
	return found;
}

// The SYS: assign's own lock names its volume (fl_Volume): no new Lock, so
// no "insert volume" requester when that disk is out.
int fm_doslist_boot_disk(struct MsgPort *handler, char *name) {
	BPTR p;
	int guard = 0, boot = 0, seen = 0;
	char nm[FM_DEV_NAME];

	if (!DOSBase || !handler)
		return 0;
	Forbid();
	if (fm_doslist_find()) {
		p = (BPTR)(head_addr >> 2);
		while (p && guard++ < DOSLIST_MAX_NODES && !seen) {
			struct DosList *d = (struct DosList *)addr_of(p);
			if (d->dol_Type == FM_DOSL_ASSIGN && d->dol_Lock
			    && copy_bstr(d->dol_Name, nm, FM_DEV_NAME) > 0
			    && same_ci(nm, "SYS")) {
				struct FileLock *fl =
					(struct FileLock *)addr_of(d->dol_Lock);
				struct DosList *v = 0;
				seen = 1;
				if (readable((ULONG)fl) && fl->fl_Volume)
					v = (struct DosList *)addr_of(fl->fl_Volume);
				if (v && readable((ULONG)v) && v->dol_Task == handler) {
					boot = 1;
					if (name)
						copy_bstr(v->dol_Name, name, FM_MAX_NAME);
				}
			}
			p = d->dol_Next;
		}
	}
	Permit();
	return boot;
}

int fm_doslist_drive_dev(const char *dev, struct fm_drive_dev *out) {
	BPTR p;
	int guard = 0, found = 0;
	char nm[FM_DEV_NAME];

	if (!DOSBase || !dev || !dev[0])
		return 0;
	Forbid();
	if (fm_doslist_find()) {
		p = (BPTR)(head_addr >> 2);
		while (p && guard++ < DOSLIST_MAX_NODES && !found) {
			struct DosList *d = (struct DosList *)addr_of(p);
			if (d->dol_Type == FM_DOSL_DEVICE
			    && copy_bstr(d->dol_Name, nm, FM_DEV_NAME) > 0
			    && same_ci(nm, dev))
				found = floppy_of(d, out);
			p = d->dol_Next;
		}
	}
	Permit();
	return found;
}

int fm_doslist_floppies(char name[][FM_DEV_NAME], int max) {
	struct fm_drive_dev dd;
	BPTR p;
	int guard = 0, n = 0;

	if (!DOSBase)
		return 0;
	Forbid();
	if (fm_doslist_find()) {
		p = (BPTR)(head_addr >> 2);
		while (p && guard++ < DOSLIST_MAX_NODES && n < max) {
			struct DosList *d = (struct DosList *)addr_of(p);
			if (floppy_of(d, &dd))
				memcpy(name[n++], dd.name, FM_DEV_NAME);
			p = d->dol_Next;
		}
	}
	Permit();
	return n;
}

// id_DiskType to FM_DISK_* for a drive with no volume.
static UBYTE state_of(LONG t) {
	return t == ID_NO_DISK_PRESENT || t == -2 ? FM_DISK_NONE
	       : t == ID_UNREADABLE_DISK	  ? FM_DISK_BAD
	       : t == ID_NOT_REALLY_DOS || t == ID_KICKSTART_DISK
		   ? FM_DISK_NOTDOS
	       // An AmigaDOS type but no volume: the disk is being read (or
	       // validated), or it is a twin of a mounted disk.
	       : (t >> 8) == 0x444F53L /* DOS\x */ ? FM_DISK_BUSY
						    : FM_DISK_NOTDOS;
}

int fm_doslist_handler_disk(struct MsgPort *handler) {
	BPTR p;
	int guard = 0, used = 0;

	if (!DOSBase || !handler)
		return FM_DISK_NONE;
	Forbid();
	if (fm_doslist_find()) {
		p = (BPTR)(head_addr >> 2);
		while (p && guard++ < DOSLIST_MAX_NODES && !used) {
			struct DosList *v = (struct DosList *)addr_of(p);
			used = v->dol_Type == FM_DOSL_VOLUME && v->dol_Task == handler;
			p = v->dol_Next;
		}
	}
	Permit();
	return used ? FM_DISK_OK : state_of(disk_type(handler));
}

int fm_doslist_empty_drives(char dev[][FM_DEV_NAME], UBYTE state[], int max) {
	static struct MsgPort *port[16];
	struct DosList *holds[16]; // the volume listed for the drive
	UBYTE many[16];            // more than one is
	BPTR p;
	int n = 0, guard = 0, i, k;

	if (!DOSBase || max <= 0)
		return 0;
	if (max > 16)
		max = 16;
	// Collect under Forbid (names and handler ports); ask outside it.
	Forbid();
	if (fm_doslist_find()) {
		p = (BPTR)(head_addr >> 2);
		while (p && n < max && guard++ < DOSLIST_MAX_NODES) {
			struct DosList *d = (struct DosList *)addr_of(p);
			if (d->dol_Type == FM_DOSL_DEVICE && d->dol_Task
			    && is_disk_drive(d)
			    && copy_bstr(d->dol_Name, dev[n], FM_DEV_NAME) > 0) {
				// Not when a mounted volume is served by it.
				BPTR q = (BPTR)(head_addr >> 2);
				int g = 0, used = 0;
				holds[n] = 0;
				while (q && g++ < DOSLIST_MAX_NODES) {
					struct DosList *v = (struct DosList *)addr_of(q);
					if (v->dol_Type == FM_DOSL_VOLUME
					    && v->dol_Task == d->dol_Task) {
						used++;
						holds[n] = v;
					}
					q = v->dol_Next;
				}
				many[n] = used > 1;
				port[n++] = d->dol_Task;
			}
			p = d->dol_Next;
		}
	}
	Permit();
	for (i = k = 0; i < n; i++) {
		if (many[i] && disk_type(port[i]) != ID_NO_DISK_PRESENT)
			continue; // one of them is in it
		if (holds[i] && (fm_doslist_drive_kind(dev[i]) != FM_DRIVE_FLOPPY
				 || !volume_gone(port[i], holds[i])))
			continue; // its volume is really there
		if (k != i)
			memcpy(dev[k], dev[i], FM_DEV_NAME);
		state[k++] = state_of(disk_type(port[i]));
	}
	return k;
}

#ifdef FM_REPORT
static void con_hex(BPTR out, ULONG v) {
	char h[9];
	int i;
	for (i = 7; i >= 0; i--, v >>= 4)
		h[i] = "0123456789ABCDEF"[v & 15];
	h[8] = 0;
	con_str(out, h);
}

void fm_doslist_report_drives(void) {
	static struct drive_info di[24];
	static const char *const kn[] = { "hd", "floppy", "ram", "cd", "net" };
	BPTR p, out;
	int n = 0, i, guard = 0;

	if (!DOSBase || !(out = Output()))
		return;
	Forbid(); // collect first: no Write() under Forbid
	if (fm_doslist_find()) {
		p = (BPTR)(head_addr >> 2);
		while (p && guard++ < DOSLIST_MAX_NODES && n < 24) {
			struct DosList *d = (struct DosList *)addr_of(p);
			if (d->dol_Type == FM_DOSL_DEVICE)
				drive_info_of(d, &di[n++]);
			p = d->dol_Next;
		}
	}
	Permit();
	for (i = 0; i < n; i++) {
		con_str(out, "drive ");
		con_str(out, di[i].name);
		con_str(out, ": ");
		con_str(out, kn[classify(&di[i])]);
		con_str(out, " dev=");
		con_str(out, di[i].dev[0] ? di[i].dev : "-");
		con_str(out, " type=");
		con_hex(out, di[i].dostype);
		con_str(out, " hnd=");
		con_str(out, di[i].handler[0] ? di[i].handler : "-");
		con_str(out, "\n");
	}
}
#else
void fm_doslist_report_drives(void) {
}
#endif
