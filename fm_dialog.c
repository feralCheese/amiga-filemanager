// fm_dialog - modal dialogs for commands (task 4.2). See fm_dialog.h.
#include "support/gcc8_c_support.h"
#include "fm_str.h"
#define text_at fm_text
#define lower fm_lower
#define name_cmp fm_name_cmp
#include "fm_sys.h"
#include "fm_dialog.h"
#include "fm_provider.h"
#include "fm_ops.h"
#include "fm_arc.h"
#include "fm_name.h"
#include "fm_volume.h"

#include <intuition/intuition.h>
#include <intuition/intuitionbase.h>
#include <intuition/sghooks.h>
#include <devices/inputevent.h>
#include <utility/hooks.h>
#include <graphics/gfxbase.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <exec/memory.h>
#include <inline/exec.h>

extern struct ExecBase *SysBase;
extern struct GfxBase *GfxBase;
extern struct IntuitionBase *IntuitionBase;

#define PEN_BG 0
#define PEN_TEXT 1
#define RAW_RETURN 0x44
#define RAW_ESC 0x45
#define RAW_UP 0x4C
#define RAW_DOWN 0x4D
#define RAW_LEFT 0x4F
#define RAW_V2 0x34
#define RAW_B 0x35
#define RAW_RIGHT 0x4E
#define POPUP_MAX 32   // rows in a popup menu
#define POPUP_SEP_H 5  // height of a separator row

static WORD fw = 8, rh = 10;

static void font_metrics(void) {
	if (GfxBase && GfxBase->DefaultFont) {
		fw = (WORD)GfxBase->DefaultFont->tf_XSize;
		rh = (WORD)(GfxBase->DefaultFont->tf_YSize + 2);
	}
}


// A dialog, card or menu could not open (change memory-and-long-names). The
// caller sees "cancelled", and the event loop then says why.
static UBYTE no_memory;

int fm_dialog_no_memory(void) {
	int r = no_memory;
	no_memory = 0;
	return r;
}

static struct Window *open_window(struct NewWindow *nw) {
	struct Window *w;
	fm_arc_let_go();
	w = OpenWindow(nw);
	fm_sys_sample(); // task 7.3: chip with the dialog open
	if (!w)
		no_memory = 1;
	return w;
}

// Close a dialog and give the keyboard back to its parent. KS1.3 leaves
// NO window active when the active window closes, so keys would go
// nowhere until the user clicked. Only when the dialog was still active:
// if the user clicked into another window, that one keeps the focus.
static void close_dialog(struct Window *w, struct Window *parent) {
	int was_active = (IntuitionBase->ActiveWindow == w);
	CloseWindow(w);
	if (was_active && parent)
		ActivateWindow(parent);
}

static void drain(struct Window *w) {
	struct IntuiMessage *m;
	while ((m = (struct IntuiMessage *)GetMsg(w->UserPort)))
		ReplyMsg((struct Message *)m);
}

static void centre_on_screen(struct NewWindow *nw) {
	struct Screen wb;
	memset(&wb, 0, sizeof(wb));
	if (!GetScreenData((APTR)&wb, sizeof(wb), WBENCHSCREEN, 0)) {
		wb.Width = 640;
		wb.Height = 200;
	}
	nw->LeftEdge = (WORD)((wb.Width - nw->Width) / 2);
	nw->TopEdge = (WORD)((wb.Height - nw->Height) / 2);
}

// ---- boolean button with a box border ---------------------------------------

struct button {
	struct Gadget g;
	struct Border b;
	struct IntuiText t;
	WORD xy[10];
};

static void make_button(struct button *bt, WORD x, WORD y, WORD w, WORD h,
			const char *label, UWORD id) {
	memset(bt, 0, sizeof(*bt));
	bt->xy[2] = (WORD)(w - 1);
	bt->xy[4] = (WORD)(w - 1);
	bt->xy[5] = (WORD)(h - 1);
	bt->xy[7] = (WORD)(h - 1);
	bt->b.FrontPen = PEN_TEXT;
	bt->b.DrawMode = JAM1;
	bt->b.Count = 5;
	bt->b.XY = bt->xy;
	bt->t.FrontPen = PEN_TEXT;
	bt->t.DrawMode = JAM1;
	bt->t.LeftEdge = (WORD)((w - (WORD)strlen(label) * fw) / 2);
	bt->t.TopEdge = 2;
	bt->t.IText = (UBYTE *)label;
	bt->g.LeftEdge = x;
	bt->g.TopEdge = y;
	bt->g.Width = w;
	bt->g.Height = h;
	bt->g.Flags = GFLG_GADGHCOMP;
	bt->g.Activation = GACT_RELVERIFY;
	bt->g.GadgetType = GTYP_BOOLGADGET;
	bt->g.GadgetRender = (APTR)&bt->b;
	bt->g.GadgetText = &bt->t;
	bt->g.GadgetID = id;
}

// ---- name prompt ------------------------------------------------------------

#define ASK_COLS 32
#define ID_STR 1
#define ID_OK 2
#define ID_CANCEL 3
#define ESC_CODE 0x1B

// Esc in an active string gadget. From 2.0 on, Intuition hands every key
// to the active string gadget and none reach IDCMP_RAWKEY, so Esc could not
// cancel the prompt. An edit hook (V37+) ends the gadget on Esc with Code
// ESC_CODE, which the dialog loop reads as Cancel. KS1.3 has no hooks and
// types Esc into the buffer as character 0x1B instead: the loop looks for
// it on every INTUITICKS (~10/s while the dialog is active) and at the end.
// Intuition calls hooks with a0 = hook, a2 = SGWork, a1 = message; the
// stub below passes them to C on the stack.
// With h_Data set (fm_string_select, the address field), the field also
// starts with its text selected: see there.
static void unselect(struct fm_field_sel *fs, struct SGWork *sgw) {
	fs->state = 0;
	fs->sx->ActivePens[0] = fs->pens[0];
	fs->sx->ActivePens[1] = fs->pens[1];
	sgw->Actions |= SGA_REDISPLAY;
}

__attribute__((used)) ULONG fm_esc_hook_c(struct Hook *h, struct SGWork *sgw,
					  ULONG *msg) {
	struct fm_field_sel *fs = (struct fm_field_sel *)h->h_Data;
	if (*msg == SGH_CLICK) {
		// The click that activates the field keeps the selection; a
		// later click places the cursor.
		if (fs && fs->state == 2)
			fs->state = 1;
		else if (fs && fs->state)
			unselect(fs, sgw);
		return 1;
	}
	if (*msg != SGH_KEY)
		return 0;
	if (sgw->IEvent->ie_Code == RAW_ESC) { // key down only
		sgw->Actions = (sgw->Actions & ~(SGA_USE | SGA_BEEP)) | SGA_END;
		sgw->Code = ESC_CODE;
		return 1;
	}
	if (fs && fs->state) {
		switch (sgw->EditOp) {
		case EO_INSERTCHAR: // a typed character replaces the text
		case EO_REPLACECHAR:
			sgw->WorkBuffer[0] = (UBYTE)sgw->Code;
			sgw->WorkBuffer[1] = 0;
			sgw->NumChars = 1;
			sgw->BufferPos = 1;
			unselect(fs, sgw);
			break;
		case EO_DELBACKWARD: // Backspace or Del clears it
		case EO_DELFORWARD:
			sgw->WorkBuffer[0] = 0;
			sgw->NumChars = 0;
			sgw->BufferPos = 0;
			unselect(fs, sgw);
			break;
		case EO_NOOP:
			break; // a key that did nothing (Shift alone)
		default: // cursor keys, Home, End, Return: edit in place
			unselect(fs, sgw);
			break;
		}
	}
	return 1;
}
ULONG fm_esc_hook_entry(void);
__asm__(
	"	.text\n"
	"	.even\n"
	"	.globl fm_esc_hook_entry\n"
	"fm_esc_hook_entry:\n"
	"	move.l %a1,-(%sp)\n"
	"	move.l %a2,-(%sp)\n"
	"	move.l %a0,-(%sp)\n"
	"	jsr fm_esc_hook_c\n"
	"	lea 12(%sp),%sp\n"
	"	rts\n");

int fm_ask_string(struct Window *parent, const char *title,
		  const char *prompt, char *buf, int max) {
	static UBYTE sbuf[FM_MAX_NAME], undo[FM_MAX_NAME], work[FM_MAX_NAME];
	static struct StringInfo si;
	static struct StringExtend sx_ext;
	static struct Hook esc_hook;
	static struct Gadget sg;
	static struct Border sborder;
	static WORD sxy[10];
	static struct button ok, cancel;
	struct NewWindow nw;
	struct Window *w;
	WORD bw, bh, sx, sy, sw;
	int result = -1, i;

	font_metrics();
	if (max > (int)sizeof(sbuf))
		max = sizeof(sbuf);
	for (i = 0; i < max - 1 && buf[i]; i++)
		sbuf[i] = (UBYTE)buf[i];
	sbuf[i] = 0;

	sx = 14;
	sy = (WORD)(14 + rh + 6);
	sw = (WORD)(ASK_COLS * fw);
	bw = (WORD)(10 * fw);
	bh = (WORD)(rh + 4);

	memset(&si, 0, sizeof(si));
	si.Buffer = sbuf;
	si.UndoBuffer = undo;
	si.MaxChars = (WORD)max;
	si.BufferPos = (WORD)i;
	if (i > ASK_COLS - 1) // the end of a long name shows
		si.DispPos = (WORD)(i - (ASK_COLS - 1));
	// Container frame drawn as the gadget's border, just outside the text.
	sxy[0] = -3;            sxy[1] = -2;
	sxy[2] = (WORD)(sw + 2); sxy[3] = -2;
	sxy[4] = (WORD)(sw + 2); sxy[5] = (WORD)(rh);
	sxy[6] = -3;            sxy[7] = (WORD)(rh);
	sxy[8] = -3;            sxy[9] = -2;
	memset(&sborder, 0, sizeof(sborder));
	sborder.FrontPen = PEN_TEXT;
	sborder.DrawMode = JAM1;
	sborder.Count = 5;
	sborder.XY = sxy;
	memset(&sg, 0, sizeof(sg));
	sg.LeftEdge = sx;
	sg.TopEdge = sy;
	sg.Width = sw;
	sg.Height = (WORD)(rh - 1);
	sg.Flags = GFLG_GADGHCOMP;
	sg.Activation = GACT_RELVERIFY;
	sg.GadgetType = GTYP_STRGADGET;
	sg.GadgetRender = (APTR)&sborder;
	sg.SpecialInfo = (APTR)&si;
	sg.GadgetID = ID_STR;
	if (IntuitionBase->LibNode.lib_Version >= 37 && GfxBase
	    && GfxBase->DefaultFont) {
		// 1.3's StringInfo has a private LayerPtr where Extension is.
		memset(&sx_ext, 0, sizeof(sx_ext));
		memset(&esc_hook, 0, sizeof(esc_hook));
		esc_hook.h_Entry = (HOOKFUNC)fm_esc_hook_entry;
		sx_ext.Font = GfxBase->DefaultFont;
		sx_ext.Pens[0] = sx_ext.ActivePens[0] = PEN_TEXT;
		sx_ext.Pens[1] = sx_ext.ActivePens[1] = PEN_BG;
		sx_ext.EditHook = &esc_hook;
		sx_ext.WorkBuffer = work;
		si.Extension = &sx_ext;
		sg.Flags |= GFLG_STRINGEXTEND;
	}

	memset(&nw, 0, sizeof(nw));
	nw.Width = (WORD)(sw + 2 * sx);
	nw.Height = (WORD)(sy + rh + 10 + bh + 8);
	make_button(&ok, 14, (WORD)(nw.Height - bh - 6), bw, bh, "OK", ID_OK);
	make_button(&cancel, (WORD)(nw.Width - bw - 14),
		    (WORD)(nw.Height - bh - 6), bw, bh, "Cancel", ID_CANCEL);
	sg.NextGadget = &ok.g;
	ok.g.NextGadget = &cancel.g;
	centre_on_screen(&nw);
	nw.DetailPen = (UBYTE)-1;
	nw.BlockPen = (UBYTE)-1;
	nw.IDCMPFlags = IDCMP_GADGETUP | IDCMP_RAWKEY | IDCMP_INTUITICKS;
	nw.Flags = WFLG_DRAGBAR | WFLG_DEPTHGADGET | WFLG_ACTIVATE
		   | WFLG_SMART_REFRESH | WFLG_NOCAREREFRESH | WFLG_RMBTRAP;
	nw.FirstGadget = &sg;
	nw.Title = (UBYTE *)title;
	nw.Type = WBENCHSCREEN;
	w = open_window(&nw);
	if (!w)
		return 0;
	text_at(w->RPort, sx, 14, prompt, ASK_COLS, PEN_TEXT, PEN_BG);
	ActivateGadget(&sg, w, 0); // type straight away

	while (result < 0) {
		struct IntuiMessage *m;
		WaitPort(w->UserPort);
		while ((m = (struct IntuiMessage *)GetMsg(w->UserPort))) {
			ULONG cls = m->Class;
			UWORD code = m->Code;
			struct Gadget *g = (struct Gadget *)m->IAddress;
			ReplyMsg((struct Message *)m);
			if (cls == IDCMP_GADGETUP && result < 0)
				result = (g->GadgetID == ID_CANCEL
					  || (g->GadgetID == ID_STR
					      && code == ESC_CODE)) ? 0 : 1;
			else if (cls == IDCMP_RAWKEY && code == RAW_ESC)
				result = 0;
			else if (cls == IDCMP_RAWKEY && code == RAW_RETURN)
				result = 1;
			if (result != 0) // Esc typed into the field (KS1.3)
				for (i = 0; sbuf[i]; i++)
					if (sbuf[i] == ESC_CODE)
						result = 0;
		}
	}
	drain(w);
	close_dialog(w, parent);
	if (result && sbuf[0]) {
		for (i = 0; i < max - 1 && sbuf[i]; i++)
			buf[i] = (char)sbuf[i];
		buf[i] = 0;
		return 1;
	}
	return 0;
}

// ---- yes/no -------------------------------------------------------------------

int fm_confirm(struct Window *parent, const char *line1, const char *line2,
	       const char *yes, const char *no) {
	struct IntuiText body2 = { 0, 1, JAM2, 6, 14, 0, (UBYTE *)line2, 0 };
	struct IntuiText body = { 0, 1, JAM2, 6, 4, 0, (UBYTE *)line1, 0 };
	struct IntuiText pos = { 0, 1, JAM2, 6, 3, 0, (UBYTE *)yes, 0 };
	struct IntuiText neg = { 0, 1, JAM2, 6, 3, 0, (UBYTE *)no, 0 };
	int len1 = (int)strlen(line1), len2 = line2 ? (int)strlen(line2) : 0;
	WORD width;
	struct Window *w;
	int answer = -1;

	fm_arc_let_go();
	font_metrics();
	body2.TopEdge = (WORD)(4 + rh);
	if (line2)
		body.NextText = &body2;
	width = (WORD)(((len1 > len2 ? len1 : len2) + 6) * fw);
	if (width < 30 * fw)
		width = (WORD)(30 * fw);
	// No yes text: one button, a notice (change disk-copy). What AutoRequest
	// does, but it cannot tell "no" from "no memory".
	w = BuildSysRequest(parent, &body, yes ? &pos : 0, &neg,
			    IDCMP_GADGETUP | IDCMP_RAWKEY, width,
			    (WORD)(rh * 5 + 20));
	fm_sys_sample();
	if ((ULONG)w <= 1) {
		// No memory for the window. 1.3 may show an alert in its place;
		// 1 is a "yes" to that. 0 is "no", or there was no alert either.
		if (!w)
			no_memory = 1;
		return (int)(ULONG)w;
	}
	while (answer < 0) {
		struct IntuiMessage *m;
		if (IntuitionBase->LibNode.lib_Version >= 36) {
			LONG r = SysReqHandler(w, 0, TRUE);
			if (r >= 0)
				answer = r != 0;
			continue;
		}
		WaitPort(w->UserPort);
		while ((m = (struct IntuiMessage *)GetMsg(w->UserPort)) != 0) {
			if (m->Class == IDCMP_GADGETUP)
				answer = ((struct Gadget *)m->IAddress)->GadgetID != 0;
			else if (m->Class == IDCMP_RAWKEY
				 && (m->Qualifier & IEQUALIFIER_LCOMMAND)) {
				// Left-Amiga+V and +B, as AutoRequest has them
				if (m->Code == RAW_V2 && yes)
					answer = 1;
				else if (m->Code == RAW_B)
					answer = 0;
			}
			ReplyMsg((struct Message *)m);
		}
	}
	FreeSysRequest(w);
	return answer;
}

// ---- popup menu -----------------------------------------------------------------

struct Window *fm_tip_open(WORD x, WORD y, const char *text) {
	struct NewWindow nw;
	struct Screen wb;
	struct Window *w;
	int len = (int)strlen(text), max, rows, i;

	font_metrics();
	memset(&wb, 0, sizeof(wb));
	if (!GetScreenData((APTR)&wb, sizeof(wb), WBENCHSCREEN, 0)) {
		wb.Width = 640;
		wb.Height = 200;
	}
	max = (wb.Width - 8) / fw;
	if (max > 99) // fm_text's limit
		max = 99;
	if (len <= 0 || max <= 0)
		return 0;
	rows = fm_divw(len + max - 1, (WORD)max); // a name wider than the screen
	if (len > max)
		len = max;
	memset(&nw, 0, sizeof(nw));
	nw.Width = (WORD)(len * fw + 6);
	nw.Height = (WORD)(rows * rh + 2);
	nw.LeftEdge = (WORD)(x - nw.Width / 2);
	nw.TopEdge = y;
	if (nw.LeftEdge + nw.Width > wb.Width)
		nw.LeftEdge = (WORD)(wb.Width - nw.Width);
	if (nw.LeftEdge < 0)
		nw.LeftEdge = 0;
	if (nw.TopEdge + nw.Height > wb.Height)
		nw.TopEdge = (WORD)(wb.Height - nw.Height);
	nw.DetailPen = (UBYTE)-1;
	nw.BlockPen = (UBYTE)-1;
	// No ACTIVATE and no IDCMP: the window under the pointer keeps the
	// keyboard and its input (1.3 has no WA_Activate: the flag is all).
	nw.Flags = WFLG_BORDERLESS | WFLG_SMART_REFRESH | WFLG_NOCAREREFRESH
		   | WFLG_RMBTRAP;
	nw.Type = WBENCHSCREEN;
	w = OpenWindow(&nw);
	if (!w)
		return 0;
	SetAPen(w->RPort, PEN_TEXT);
	Move(w->RPort, 0, 0);
	Draw(w->RPort, (WORD)(nw.Width - 1), 0);
	Draw(w->RPort, (WORD)(nw.Width - 1), (WORD)(nw.Height - 1));
	Draw(w->RPort, 0, (WORD)(nw.Height - 1));
	Draw(w->RPort, 0, 0);
	SetAPen(w->RPort, PEN_BG);
	RectFill(w->RPort, 1, 1, (WORD)(nw.Width - 2), (WORD)(nw.Height - 2));
	for (i = 0; i < rows; i++)
		text_at(w->RPort, 3, (WORD)(1 + i * rh), text + i * max, len,
			PEN_TEXT, PEN_BG);
	fm_sys_sample(); // task 7.3: chip with the tooltip open
	return w;
}

void fm_tip_close(struct Window *tip) {
	if (tip)
		CloseWindow(tip);
}

int fm_popup(struct Window *parent, WORD x, WORD y,
	     const char *const items[], const UBYTE enabled[], int n) {
	return fm_popup_ex(parent, x, y, items, enabled, n, -1, 0, 0);
}

// One copy: -Ofast (the accelerated builds) otherwise clones it for each
// set of constant arguments, about 4K each.
__attribute__((noinline, noclone)) int
fm_popup_ex(struct Window *parent, WORD x, WORD y, const char *const items[],
	    const UBYTE enabled[], int n, int start, int lr,
	    struct fm_popup_at *at) {
	struct NewWindow nw;
	struct Screen wb;
	struct Window *w;
	int i, cols = 0, cur = -1, result = -2;
	WORD iw, ytop[POPUP_MAX + 1];
	ULONG t0s, t0m;

	font_metrics();
	if (n > POPUP_MAX)
		n = POPUP_MAX;
	// Rows: items are a text line high, separators (NULL) a thin gap.
	ytop[0] = 2;
	for (i = 0; i < n; i++) {
		ytop[i + 1] = (WORD)(ytop[i] + (items[i] ? rh : POPUP_SEP_H));
		if (items[i] && (int)strlen(items[i]) > cols)
			cols = (int)strlen(items[i]);
	}
	iw = (WORD)((cols + 2) * fw);
	memset(&wb, 0, sizeof(wb));
	if (!GetScreenData((APTR)&wb, sizeof(wb), WBENCHSCREEN, 0)) {
		wb.Width = 640;
		wb.Height = 200;
	}
	memset(&nw, 0, sizeof(nw));
	nw.Width = (WORD)(iw + 4);
	nw.Height = (WORD)(ytop[n] + 2);
	// Open just right of and below the pointer, so releasing the button
	// where it was pressed picks nothing (Workbench-like hold-and-drag).
	nw.LeftEdge = (WORD)(x + 6);
	nw.TopEdge = (WORD)(y + 4);
	if (nw.LeftEdge + nw.Width > wb.Width)
		nw.LeftEdge = (WORD)(wb.Width - nw.Width);
	if (nw.TopEdge + nw.Height > wb.Height)
		nw.TopEdge = (WORD)(wb.Height - nw.Height);
	nw.DetailPen = (UBYTE)-1;
	nw.BlockPen = (UBYTE)-1;
	nw.IDCMPFlags = IDCMP_MOUSEBUTTONS | IDCMP_MOUSEMOVE | IDCMP_RAWKEY
			| IDCMP_INACTIVEWINDOW;
	nw.Flags = WFLG_BORDERLESS | WFLG_ACTIVATE | WFLG_RMBTRAP
		   | WFLG_REPORTMOUSE | WFLG_SMART_REFRESH | WFLG_NOCAREREFRESH;
	nw.Type = WBENCHSCREEN;
	w = open_window(&nw);
	if (!w)
		return -1;
	CurrentTime(&t0s, &t0m); // parent input after this cancels the popup
	// Frame, then the items (ghosted ones in the background colour's
	// complement are not available on 2 colours, so mark them with dots).
	SetAPen(w->RPort, PEN_TEXT);
	RectFill(w->RPort, 0, 0, (WORD)(nw.Width - 1), (WORD)(nw.Height - 1));

#define DRAW_ITEM(k, hi)                                                     \
	do {                                                                 \
		char lab[40];                                                \
		int q = 0;                                                   \
		const char *s = items[k];                                    \
		if (!s) { /* separator: a line across the gap */             \
			SetAPen(w->RPort, PEN_BG);                           \
			Move(w->RPort, 4, (WORD)(ytop[k] + POPUP_SEP_H / 2)); \
			Draw(w->RPort, (WORD)(nw.Width - 5),                 \
			     (WORD)(ytop[k] + POPUP_SEP_H / 2));              \
			break;                                               \
		}                                                            \
		lab[q++] = ' ';                                              \
		while (*s && q < 38)                                         \
			lab[q++] = enabled[k] ? *s++ : (s++, '.');           \
		lab[q] = 0;                                                  \
		text_at(w->RPort, 2, ytop[k], lab, cols + 2,                 \
			(hi) ? PEN_TEXT : PEN_BG, (hi) ? PEN_BG : PEN_TEXT);  \
	} while (0)

	for (i = 0; i < n; i++)
		DRAW_ITEM(i, 0);
	if (start >= 0) // opened by a key: the cursor on the first item
		for (i = 0; i < n; i++) {
			int k = (start + i) % n;
			if (enabled[k]) {
				cur = k;
				DRAW_ITEM(cur, 1);
				break;
			}
		}

	while (result == -2) {
		struct IntuiMessage *m;
		ULONG psig = parent ? 1UL << parent->UserPort->mp_SigBit : 0;
		Wait((1UL << w->UserPort->mp_SigBit) | psig);
		// If a key or click reaches the parent instead, this popup never
		// got the focus: cancel rather than leave the program waiting.
		// (The message stays queued for the parent's own loop.)
		if (parent) {
			struct IntuiMessage *pm = (struct IntuiMessage *)
				parent->UserPort->mp_MsgList.lh_Head;
			struct IntuiMessage *next;
			for (; (next = (struct IntuiMessage *)
				    pm->ExecMessage.mn_Node.ln_Succ) != 0;
			     pm = next) {
				// A MENUVERIFY that slipped in before the parent
				// turned it off: Intuition waits for this reply,
				// system wide - answer it now.
				if (pm->Class == IDCMP_MENUVERIFY) {
					Forbid();
					Remove(&pm->ExecMessage.mn_Node);
					Permit();
					ReplyMsg((struct Message *)pm);
					continue;
				}
				// Only fresh key presses / left clicks: the right
				// button that opened us may also arrive there.
				int fresh = pm->Seconds > t0s
					    || (pm->Seconds == t0s
						&& pm->Micros > t0m);
				if (fresh && ((pm->Class == IDCMP_RAWKEY
					       && pm->Code < 0x80)
					      || (pm->Class == IDCMP_MOUSEBUTTONS
						  && pm->Code == SELECTDOWN)))
					result = -1;
			}
		}
		while ((m = (struct IntuiMessage *)GetMsg(w->UserPort))) {
			ULONG cls = m->Class;
			UWORD code = m->Code;
			WORD mx = m->MouseX, my = m->MouseY;
			int at = -1;
			ReplyMsg((struct Message *)m);
			if (mx >= 0 && mx < nw.Width && my >= 2
				&& my < ytop[n])
				for (at = 0; my >= ytop[at + 1]; at++)
					;
			if (at >= 0 && !enabled[at])
				at = -1;
			switch (cls) {
			case IDCMP_MOUSEMOVE:
				if (at != cur) {
					if (cur >= 0)
						DRAW_ITEM(cur, 0);
					if (at >= 0)
						DRAW_ITEM(at, 1);
					cur = at;
				}
				break;
			case IDCMP_MOUSEBUTTONS:
				if (code == SELECTUP || code == MENUUP) {
					if (at >= 0)
						result = at;
					// release outside: stay open
				} else if (code == SELECTDOWN && at < 0
					   && (mx < 0 || my < 0
					       || mx >= nw.Width
					       || my >= nw.Height)) {
					result = -1; // click elsewhere
				}
				break;
			case IDCMP_RAWKEY:
				if ((lr & FM_POPUP_KEY_LEFT) && code == RAW_LEFT)
					result = FM_POPUP_LEFT;
				else if ((lr & FM_POPUP_KEY_RIGHT)
					 && code == RAW_RIGHT)
					result = FM_POPUP_RIGHT;
				else if (code == RAW_ESC)
					result = lr & FM_POPUP_KEY_ESC ? FM_POPUP_ESC
								       : -1;
				else if (code == RAW_RETURN && cur >= 0)
					result = cur;
				else if (code == RAW_UP || code == RAW_DOWN) {
					int nx = cur, step = code == RAW_UP
							     ? -1 : 1, k;
					for (k = 0; k < n; k++) {
						nx += step;
						if (nx < 0)
							nx = n - 1;
						if (nx >= n)
							nx = 0;
						if (enabled[nx])
							break;
					}
					if (cur >= 0)
						DRAW_ITEM(cur, 0);
					cur = nx;
					DRAW_ITEM(cur, 1);
				}
				break;
			case IDCMP_INACTIVEWINDOW:
				result = -1; // clicked into another window
				break;
			}
		}
	}
#undef DRAW_ITEM
	if (at) {
		at->x = w->LeftEdge;
		at->y = w->TopEdge;
		at->w = w->Width;
		at->cur = cur;
		at->cur_y = (WORD)(w->TopEdge + (cur >= 0 ? ytop[cur] : 0));
	}
	drain(w);
	close_dialog(w, parent);
	return result;
}

// ---- protection bits editor (task 4.3) ---------------------------------------

// The eight flags in KS1.3 List order, with their raw key codes so a
// letter key toggles the flag (h s p a r w e d).
static const struct {
	ULONG bit;
	UBYTE rawkey;
	char letter;
	const char *name;
} prot_flags[8] = {
	{ 1UL << 7, 0x25, 'h', "hidden" },
	{ 1UL << 6, 0x21, 's', "script" },
	{ 1UL << 5, 0x19, 'p', "pure" },
	{ 1UL << 4, 0x20, 'a', "archived" },
	{ 1UL << 3, 0x13, 'r', "readable" },
	{ 1UL << 2, 0x11, 'w', "writable" },
	{ 1UL << 1, 0x12, 'e', "executable" },
	{ 1UL << 0, 0x22, 'd', "deletable" },
};

#define ID_FLAG0 10

int fm_edit_prot(struct Window *parent, const char *title, const char *what,
		 ULONG avail, ULONG *prot) {
	static struct Gadget flag[8];
	static struct button ok, cancel;
	struct NewWindow nw;
	struct Window *w;
	ULONG bits = *prot;
	WORD col_w, row0, bw, bh, x0 = 14;
	int i, nshown = 0, result = -1;
	int slot[8]; // dialog position of each shown flag, -1 = not offered

	font_metrics();
	col_w = (WORD)(17 * fw);
	row0 = (WORD)(14 + rh + 8);
	bw = (WORD)(10 * fw);
	bh = (WORD)(rh + 4);

	// One borderless hit box per offered flag (the "[x] r readable" text
	// is drawn by us so its state can be repainted in place).
	for (i = 0; i < 8; i++) {
		slot[i] = -1;
		if (!(avail & prot_flags[i].bit))
			continue;
		slot[i] = nshown;
		memset(&flag[nshown], 0, sizeof(flag[nshown]));
		flag[nshown].LeftEdge = (WORD)(x0 + (nshown & 1) * col_w);
		flag[nshown].TopEdge = (WORD)(row0 + (nshown >> 1) * (rh + 2));
		flag[nshown].Width = (WORD)(col_w - fw);
		flag[nshown].Height = rh;
		flag[nshown].Flags = GFLG_GADGHNONE;
		flag[nshown].Activation = GACT_RELVERIFY;
		flag[nshown].GadgetType = GTYP_BOOLGADGET;
		flag[nshown].GadgetID = (UWORD)(ID_FLAG0 + i);
		if (nshown)
			flag[nshown - 1].NextGadget = &flag[nshown];
		nshown++;
	}

	memset(&nw, 0, sizeof(nw));
	nw.Width = (WORD)(2 * col_w + 2 * x0);
	nw.Height = (WORD)(row0 + ((nshown + 1) >> 1) * (rh + 2) + 8 + bh + 8);
	make_button(&ok, x0, (WORD)(nw.Height - bh - 6), bw, bh, "OK", ID_OK);
	make_button(&cancel, (WORD)(nw.Width - bw - x0),
		    (WORD)(nw.Height - bh - 6), bw, bh, "Cancel", ID_CANCEL);
	if (nshown)
		flag[nshown - 1].NextGadget = &ok.g;
	ok.g.NextGadget = &cancel.g;
	centre_on_screen(&nw);
	nw.DetailPen = (UBYTE)-1;
	nw.BlockPen = (UBYTE)-1;
	nw.IDCMPFlags = IDCMP_GADGETUP | IDCMP_RAWKEY;
	nw.Flags = WFLG_DRAGBAR | WFLG_DEPTHGADGET | WFLG_ACTIVATE
		   | WFLG_SMART_REFRESH | WFLG_NOCAREREFRESH | WFLG_RMBTRAP;
	nw.FirstGadget = nshown ? &flag[0] : &ok.g;
	nw.Title = (UBYTE *)title;
	nw.Type = WBENCHSCREEN;
	w = open_window(&nw);
	if (!w)
		return 0;
	text_at(w->RPort, x0, 14, what, 30, PEN_TEXT, PEN_BG);

#define DRAW_FLAG(k)                                                         \
	do {                                                                 \
		char lab[20];                                                \
		int q = 0;                                                   \
		const char *s = prot_flags[k].name;                          \
		lab[q++] = '[';                                              \
		lab[q++] = (bits & prot_flags[k].bit) ? 'x' : ' ';           \
		lab[q++] = ']';                                              \
		lab[q++] = ' ';                                              \
		lab[q++] = prot_flags[k].letter;                             \
		lab[q++] = ' ';                                              \
		while (*s && q < 19)                                         \
			lab[q++] = *s++;                                     \
		lab[q] = 0;                                                  \
		text_at(w->RPort, flag[slot[k]].LeftEdge,                    \
			flag[slot[k]].TopEdge, lab, 16, PEN_TEXT, PEN_BG);   \
	} while (0)

	for (i = 0; i < 8; i++)
		if (slot[i] >= 0)
			DRAW_FLAG(i);

	while (result < 0) {
		struct IntuiMessage *m;
		WaitPort(w->UserPort);
		while ((m = (struct IntuiMessage *)GetMsg(w->UserPort))) {
			ULONG cls = m->Class;
			UWORD code = m->Code;
			struct Gadget *g = (struct Gadget *)m->IAddress;
			int toggle = -1;
			ReplyMsg((struct Message *)m);
			if (cls == IDCMP_GADGETUP) {
				if (g->GadgetID == ID_OK)
					result = 1;
				else if (g->GadgetID == ID_CANCEL)
					result = 0;
				else
					toggle = g->GadgetID - ID_FLAG0;
			} else if (cls == IDCMP_RAWKEY) {
				if (code == RAW_RETURN)
					result = 1;
				else if (code == RAW_ESC)
					result = 0;
				else
					for (i = 0; i < 8; i++)
						if (code == prot_flags[i].rawkey
							&& slot[i] >= 0)
							toggle = i;
			}
			if (toggle >= 0 && result < 0) {
				bits ^= prot_flags[toggle].bit;
				DRAW_FLAG(toggle);
			}
		}
	}
#undef DRAW_FLAG
	drain(w);
	close_dialog(w, parent);
	if (result)
		*prot = bits;
	return result;
}

// ---- Disk Copy (change disk-copy) -----------------------------------------------------

#define ID_FROM 20
#define ID_TO 21
#define ID_VERIFY 22
#define DC_COLS 26 // value boxes, in characters
#define RAW_F 0x23
#define RAW_T 0x14
#define RAW_V 0x34

int fm_ask_diskcopy(struct Window *parent, const char *const names[], int n,
		    int *from, int *to, int *verify) {
	static struct button bfrom, bto, ok, cancel;
	static struct Gadget gver;
	struct NewWindow nw;
	struct Window *w;
	WORD x0 = 14, xv, y1, y2, y3, bw, bh;
	int f = *from, t = *to, v = *verify, result = -1;

	if (n <= 0)
		return 0;
	font_metrics();
	xv = (WORD)(x0 + 6 * fw);
	bh = (WORD)(rh + 4);
	bw = (WORD)(10 * fw);
	y1 = (WORD)(14 + rh + 10);
	y2 = (WORD)(y1 + bh + 4);
	y3 = (WORD)(y2 + bh + 8);
	memset(&nw, 0, sizeof(nw));
	nw.Width = (WORD)(xv + DC_COLS * fw + x0);
	if (nw.Width < 37 * fw + 2 * x0) // the line of text above
		nw.Width = (WORD)(37 * fw + 2 * x0);
	nw.Height = (WORD)(y3 + rh + 10 + bh + 8);
	make_button(&bfrom, xv, y1, (WORD)(DC_COLS * fw), bh, "", ID_FROM);
	make_button(&bto, xv, y2, (WORD)(DC_COLS * fw), bh, "", ID_TO);
	memset(&gver, 0, sizeof(gver));
	gver.LeftEdge = x0;
	gver.TopEdge = y3;
	gver.Width = (WORD)(26 * fw);
	gver.Height = rh;
	gver.Flags = GFLG_GADGHNONE;
	gver.Activation = GACT_RELVERIFY;
	gver.GadgetType = GTYP_BOOLGADGET;
	gver.GadgetID = ID_VERIFY;
	make_button(&ok, x0, (WORD)(nw.Height - bh - 6), bw, bh, "Copy", ID_OK);
	make_button(&cancel, (WORD)(nw.Width - bw - x0),
		    (WORD)(nw.Height - bh - 6), bw, bh, "Cancel", ID_CANCEL);
	bfrom.g.NextGadget = &bto.g;
	bto.g.NextGadget = &gver;
	gver.NextGadget = &ok.g;
	ok.g.NextGadget = &cancel.g;
	centre_on_screen(&nw);
	nw.DetailPen = (UBYTE)-1;
	nw.BlockPen = (UBYTE)-1;
	nw.IDCMPFlags = IDCMP_GADGETUP | IDCMP_RAWKEY;
	nw.Flags = WFLG_DRAGBAR | WFLG_DEPTHGADGET | WFLG_ACTIVATE
		   | WFLG_SMART_REFRESH | WFLG_NOCAREREFRESH | WFLG_RMBTRAP;
	nw.FirstGadget = &bfrom.g;
	nw.Title = (UBYTE *)"Disk Copy";
	nw.Type = WBENCHSCREEN;
	w = open_window(&nw);
	if (!w)
		return 0;
	text_at(w->RPort, x0, 14, "Copy a floppy disk, track by track.", 36,
		PEN_TEXT, PEN_BG);
	text_at(w->RPort, x0, (WORD)(y1 + 2), "From:", 5, PEN_TEXT, PEN_BG);
	text_at(w->RPort, x0, (WORD)(y2 + 2), "To:", 5, PEN_TEXT, PEN_BG);

#define DC_DRAW()                                                            	do {                                                                 		text_at(w->RPort, (WORD)(xv + fw), (WORD)(y1 + 2), names[f],  			DC_COLS - 2, PEN_TEXT, PEN_BG);                      		text_at(w->RPort, (WORD)(xv + fw), (WORD)(y2 + 2), names[t],  			DC_COLS - 2, PEN_TEXT, PEN_BG);                      		text_at(w->RPort, x0, y3, v ? "[x] Verify after writing"     					    : "[ ] Verify after writing",    			26, PEN_TEXT, PEN_BG);                               	} while (0)

	DC_DRAW();
	while (result < 0) {
		struct IntuiMessage *m;
		WaitPort(w->UserPort);
		while ((m = (struct IntuiMessage *)GetMsg(w->UserPort))) {
			ULONG cls = m->Class;
			UWORD code = m->Code;
			struct Gadget *g = (struct Gadget *)m->IAddress;
			int id = -1;
			ReplyMsg((struct Message *)m);
			if (cls == IDCMP_GADGETUP)
				id = g->GadgetID;
			else if (cls == IDCMP_RAWKEY)
				id = code == RAW_RETURN ? ID_OK
				     : code == RAW_ESC ? ID_CANCEL
				     : code == RAW_F   ? ID_FROM
				     : code == RAW_T   ? ID_TO
				     : code == RAW_V   ? ID_VERIFY : -1;
			if (id == ID_OK)
				result = 1;
			else if (id == ID_CANCEL)
				result = 0;
			else if (id == ID_FROM)
				f = f + 1 < n ? f + 1 : 0;
			else if (id == ID_TO)
				t = t + 1 < n ? t + 1 : 0;
			else if (id == ID_VERIFY)
				v = !v;
			if (id >= ID_FROM && result < 0)
				DC_DRAW();
		}
	}
#undef DC_DRAW
	drain(w);
	close_dialog(w, parent);
	if (result) {
		*from = f;
		*to = t;
		*verify = v;
	}
	return result;
}

// ---- properties card ---------------------------------------------------------------

#define CARD_COLS FM_CARD_COLS // window width in characters
#define CARD_LABEL 14  // label column
static struct Window *card, *card_parent;
static struct button card_ok;
static WORD card_x, card_y;
static int card_closed; // 1 = with Esc or the close gadget, 2 = with OK
// The text field, if the card has one (fm_card_edit).
static char *edit_buf;
static int edit_line, edit_max;
static UBYTE edit_text[FM_CARD_EDIT_MAX];
static struct Gadget edit_g;
static struct StringInfo edit_si;
static UBYTE edit_wait; // C was pressed: ticks until late keys no longer count
static UBYTE edit_at;   // where a late key goes: the text's end when the field
                        // was activated (what it got since came later)

void fm_card_edit(int i, char *buf, int max) {
	edit_line = i;
	edit_buf = buf;
	edit_max = max < FM_CARD_EDIT_MAX ? max : FM_CARD_EDIT_MAX;
}

// The field's gadget, for the card about to open.
static void make_edit(void) {
	static UBYTE undo[FM_CARD_EDIT_MAX], work[FM_CARD_EDIT_MAX];
	static struct StringExtend sx;
	static struct Hook hook;
	static struct Border border;
	static WORD xy[10];
	WORD w = (WORD)(CARD_COLS * fw);
	int i;

	for (i = 0; i < edit_max - 1 && edit_buf[i]; i++)
		edit_text[i] = (UBYTE)edit_buf[i];
	edit_text[i] = 0;
	memset(&edit_si, 0, sizeof(edit_si));
	edit_si.Buffer = edit_text;
	edit_si.UndoBuffer = undo;
	edit_si.MaxChars = (WORD)edit_max;
	edit_si.BufferPos = (WORD)i; // C starts at the end
	edit_wait = 0;
	xy[0] = xy[6] = xy[8] = -3;
	xy[1] = xy[3] = xy[9] = -2;
	xy[2] = xy[4] = (WORD)(w + 2);
	xy[5] = xy[7] = rh;
	memset(&border, 0, sizeof(border));
	border.FrontPen = PEN_TEXT;
	border.DrawMode = JAM1;
	border.Count = 5;
	border.XY = xy;
	memset(&edit_g, 0, sizeof(edit_g));
	edit_g.LeftEdge = card_x;
	edit_g.TopEdge = (WORD)(card_y + edit_line * rh);
	edit_g.Width = w;
	edit_g.Height = (WORD)(rh - 1);
	edit_g.Flags = GFLG_GADGHCOMP;
	edit_g.Activation = GACT_RELVERIFY;
	edit_g.GadgetType = GTYP_STRGADGET;
	edit_g.GadgetRender = (APTR)&border;
	edit_g.SpecialInfo = (APTR)&edit_si;
	edit_g.GadgetID = ID_STR;
	fm_string_esc(&edit_g, &edit_si, &sx, &hook, work);
}

// A key for the card itself, i.e. while the field is not active: C starts
// the field. It becomes active only when the card reads its messages - late,
// while a drawer is being counted from a floppy - so what was typed right
// after C arrives here too, and is put into the field first. Returns 1 when
// the field is to be activated.
static int edit_key(UWORD c) {
	int n = (int)strlen((const char *)edit_text);
	if (!edit_wait) {
		if (c != 'c' && c != 'C')
			return 0;
		edit_at = (UBYTE)n;
	} else {
		int i, d = 0;
		// The field may be active by now. Intuition works on it from
		// the input task, which Forbid() keeps out: change the text
		// and its counters in one go.
		Forbid();
		n = (int)strlen((const char *)edit_text);
		if (edit_at > n)
			edit_at = (UBYTE)n;
		if (c == 8 && edit_at) {
			for (i = --edit_at; i < n; i++)
				edit_text[i] = edit_text[i + 1];
			d = -1;
		} else if ((c & 0x7F) >= ' ' && c != 0x7F && n < edit_max - 1) {
			for (i = n + 1; i > edit_at; i--)
				edit_text[i] = edit_text[i - 1];
			edit_text[edit_at++] = (UBYTE)c;
			d = 1;
		}
		edit_si.NumChars = (WORD)(n + d);
		edit_si.BufferPos = (WORD)(edit_si.BufferPos + d);
		if (edit_si.BufferPos > n + d || edit_si.BufferPos < 0)
			edit_si.BufferPos = (WORD)(n + d);
		Permit();
	}
	edit_wait = 4;
	return 1;
}

int fm_card_open(struct Window *parent, const char *title, int lines) {
	struct NewWindow nw;
	WORD bw, bh;

	font_metrics();
	if (lines > FM_CARD_MAX_LINES)
		lines = FM_CARD_MAX_LINES;
	card_x = 14;
	card_y = 14;
	bw = (WORD)(10 * fw);
	bh = (WORD)(rh + 4);
	memset(&nw, 0, sizeof(nw));
	nw.Width = (WORD)(CARD_COLS * fw + 2 * card_x);
	nw.Height = (WORD)(card_y + lines * rh + 8 + bh + 8);
	make_button(&card_ok, (WORD)((nw.Width - bw) / 2),
		    (WORD)(nw.Height - bh - 6), bw, bh, "OK", ID_OK);
	centre_on_screen(&nw);
	nw.DetailPen = (UBYTE)-1;
	nw.BlockPen = (UBYTE)-1;
	nw.IDCMPFlags = IDCMP_GADGETUP | IDCMP_RAWKEY | IDCMP_CLOSEWINDOW;
	nw.Flags = WFLG_DRAGBAR | WFLG_DEPTHGADGET | WFLG_CLOSEGADGET
		   | WFLG_ACTIVATE | WFLG_SMART_REFRESH | WFLG_NOCAREREFRESH
		   | WFLG_RMBTRAP;
	nw.FirstGadget = &card_ok.g;
	if (edit_buf) {
		make_edit();
		card_ok.g.NextGadget = &edit_g;
		// 1.3 types Esc into the field: fm_card_poll looks for it.
		// Characters instead of raw keys: see edit_key.
		nw.IDCMPFlags = (nw.IDCMPFlags & ~IDCMP_RAWKEY)
				| IDCMP_INTUITICKS | IDCMP_VANILLAKEY;
	}
	nw.Title = (UBYTE *)title;
	nw.Type = WBENCHSCREEN;
	card = open_window(&nw);
	card_parent = parent;
	card_closed = 0;
	if (!card)
		edit_buf = 0;
	return card != 0;
}

void fm_card_line(int i, const char *label, const char *value) {
	if (!card)
		return;
	text_at(card->RPort, card_x, (WORD)(card_y + i * rh), label,
		CARD_LABEL, PEN_TEXT, PEN_BG);
	text_at(card->RPort, (WORD)(card_x + CARD_LABEL * fw),
		(WORD)(card_y + i * rh), value, CARD_COLS - CARD_LABEL,
		PEN_TEXT, PEN_BG);
}

void fm_card_text(int i, const char *text) {
	if (card)
		text_at(card->RPort, card_x, (WORD)(card_y + i * rh), text,
			CARD_COLS, PEN_TEXT, PEN_BG);
}

void fm_card_bar(int i, ULONG part, ULONG whole) {
	struct RastPort *rp;
	WORD x0, y0, w, h, fill;
	if (!card)
		return;
	rp = card->RPort;
	x0 = (WORD)(card_x + CARD_LABEL * fw);
	y0 = (WORD)(card_y + i * rh + 1);
	w = (WORD)((CARD_COLS - CARD_LABEL) * fw - 4);
	h = (WORD)(rh - 3);
	// Scale in 1/1024ths so large volumes do not overflow 32 bits.
	fill = whole ? (WORD)(((part >> 10) * (ULONG)(w - 2))
			      / ((whole >> 10) ? (whole >> 10) : 1)) : 0;
	if (fill > w - 2)
		fill = (WORD)(w - 2);
	SetAPen(rp, PEN_BG);
	RectFill(rp, x0, y0, (WORD)(x0 + w), (WORD)(y0 + h));
	SetAPen(rp, PEN_TEXT);
	Move(rp, x0, y0);
	Draw(rp, (WORD)(x0 + w), y0);
	Draw(rp, (WORD)(x0 + w), (WORD)(y0 + h));
	Draw(rp, x0, (WORD)(y0 + h));
	Draw(rp, x0, y0);
	if (fill > 0) {
		SetAPen(rp, (UBYTE)(rp->BitMap->Depth >= 2 ? 3 : PEN_TEXT));
		RectFill(rp, (WORD)(x0 + 1), (WORD)(y0 + 1),
			 (WORD)(x0 + fill), (WORD)(y0 + h - 1));
	}
}

int fm_card_poll(void) {
	struct IntuiMessage *m;
	int start = 0;
	if (!card)
		return 1;
	while ((m = (struct IntuiMessage *)GetMsg(card->UserPort))) {
		ULONG cls = m->Class;
		UWORD code = m->Code;
		struct Gadget *g = (struct Gadget *)m->IAddress;
		int how = 0, i;
		ReplyMsg((struct Message *)m);
		if (cls == IDCMP_GADGETUP)
			how = g->GadgetID == ID_STR && code == ESC_CODE ? 1 : 2;
		else if (cls == IDCMP_CLOSEWINDOW
			 || (cls == IDCMP_RAWKEY && code == RAW_ESC))
			how = 1;
		else if (cls == IDCMP_RAWKEY && code == RAW_RETURN)
			how = 2;
		else if (cls == IDCMP_VANILLAKEY && code == 13)
			how = 2;
		else if (cls == IDCMP_VANILLAKEY && code == ESC_CODE)
			how = 1;
		else if (cls == IDCMP_VANILLAKEY)
			start |= edit_key(code);
		else if (cls == IDCMP_INTUITICKS && edit_wait)
			edit_wait--;
		for (i = 0; edit_buf && edit_text[i]; i++)
			if (edit_text[i] == ESC_CODE)
				how = 1; // Esc typed into the field (KS1.3)
		if (how && !card_closed)
			card_closed = how;
	}
	if (start && !card_closed) {
		RefreshGList(&edit_g, card, 0, 1);
		if (!(edit_g.Flags & GFLG_SELECTED)) { // not active yet
			edit_at = (UBYTE)strlen((const char *)edit_text);
			ActivateGadget(&edit_g, card, 0);
		}
	}
	return card_closed != 0;
}

void fm_card_wait(void) {
	while (card && !fm_card_poll())
		WaitPort(card->UserPort);
}

void fm_card_close(void) {
	if (!card)
		return;
	drain(card);
	close_dialog(card, card_parent);
	card = 0;
	if (edit_buf && card_closed == 2) {
		int i;
		for (i = 0; i < edit_max - 1 && edit_text[i]; i++)
			edit_buf[i] = (char)edit_text[i];
		edit_buf[i] = 0;
	}
	edit_buf = 0; // the next card has none unless it asks
}

int fm_card_ok(void) {
	return card_closed == 2;
}

// ---- drawer picker (Copy To / Move To) ------------------------------------------
// Layout, top to bottom: the header line ("Copy X to:"); "Drawer:" and a
// text field with the location shown (type a path, Return goes there); a
// column of volumes (one click jumps there) beside the list of drawers of
// the location (with a scroller); the destination line; Parent / OK /
// Cancel.

#define PICK_MAX 160    // entries one location shows
#define PICK_COLS 38    // drawer list width in characters
#define VOL_COLS 14     // volume column width in characters
#define PICK_ROOTS 16   // volumes
#define PATH_LABEL 8    // "Drawer: "
#define ID_PARENT 20
#define ID_PROP 21
#define ID_PATH 22
#define RAW_BS 0x41
#define PK_ARCHIVE 1    // kind: a file some provider browses
#define PK_VOLUME 2     // kind: a volume at the top level

struct pick_list { // AllocMem'd while the picker is open (512K budget)
	struct fm_kname name[PICK_MAX]; // read with PNM()
	UBYTE kind[PICK_MAX];
	UWORD order[PICK_MAX]; // sorted by name
	char vol[PICK_ROOTS][FM_VOL_NAME];
	char vdev[PICK_ROOTS][FM_MAX_DEV];
};
static struct pick_list *pl;
static struct fm_names pick_names;
#define PNM(k) fm_name_of(&pl->name[k])
static UWORD pick_count, pick_top, pick_rows, nvol;
static int pick_sel, pick_more; // selected row (-1 none); list cut short
static char pick_cur[FM_MAX_PATH]; // location shown; "" = the volumes
static struct Window *pick_w;
static WORD lx, ly, lw, lh, vx, vw, dest_y; // drawer list, volume column
static struct Gadget prop_g, path_g;
static struct PropInfo prop_i;
static struct Image prop_knob;
static struct StringInfo path_si;
static UBYTE path_buf[FM_MAX_PATH], path_undo[FM_MAX_PATH],
	path_work[FM_MAX_PATH];


// 1 if s starts with the n characters of pre, case ignored (AmigaDOS).
static int prefix_ci(const char *s, const char *pre, int n) {
	while (n-- > 0)
		if (lower(*s++) != lower(*pre++))
			return 0;
	return 1;
}

static void with_colon(char *out, const char *name) {
	int l = (int)strlen(name);
	if (l > FM_VOL_NAME - 1)
		l = FM_VOL_NAME - 1;
	memcpy(out, name, (unsigned long)l);
	out[l++] = ':';
	out[l] = 0;
}

// pick_cur's entry i as a location: "Vol:", "Dir/Sub", "Dir/X.zip/".
static int pick_entry_path(int i, char *out) {
	int k = pl->order[i], l;
	if (pl->kind[k] == PK_VOLUME) {
		with_colon(out, PNM(k));
		return 0;
	}
	if (fm_path_join(out, pick_cur, PNM(k)))
		return 1;
	if (pl->kind[k] == PK_ARCHIVE) { // the location inside the file
		l = (int)strlen(out);
		if (l >= FM_MAX_PATH - 1)
			return 1;
		out[l++] = '/';
		out[l] = 0;
	}
	return 0;
}

static void pick_add(const char *name, UBYTE kind) {
	int j;
	if (pick_count >= PICK_MAX) {
		pick_more = 1;
		return;
	}
	fm_name_keep(&pick_names, &pl->name[pick_count], name);
	pl->kind[pick_count] = kind;
	// insertion into the sorted order
	for (j = pick_count; j > 0 && name_cmp(PNM(pl->order[j - 1]), name) > 0; j--)
		pl->order[j] = pl->order[j - 1];
	pl->order[j] = pick_count++;
}

static void pick_text(WORD x, WORD y, const char *s, int cols, int inv) {
	text_at(pick_w->RPort, x, y, s, cols, inv ? PEN_BG : PEN_TEXT,
		inv ? PEN_TEXT : PEN_BG);
}

// Destination: the selected entry, or the location itself.
static int pick_dest(char *out) {
	if (pick_sel >= 0)
		return pick_entry_path(pick_sel, out) == 0;
	if (!pick_cur[0])
		return 0;
	memcpy(out, pick_cur, FM_MAX_PATH);
	return 1;
}

static void pick_draw_dest(void) {
	static char d[FM_MAX_PATH], line[FM_MAX_PATH + 8];
	int n = 0, l;
	const char *s = pick_dest(d) ? d : "(choose a drawer)";
	memcpy(line, "To: ", 4);
	n = 4;
	l = (int)strlen(s);
	if (l > VOL_COLS + PICK_COLS - 2) // the end of a long path matters most
		s += l - (VOL_COLS + PICK_COLS - 2);
	while (*s)
		line[n++] = *s++;
	line[n] = 0;
	pick_text(vx, dest_y, line, VOL_COLS + PICK_COLS + 2, 0);
}

// The volume column: the volume pick_cur is on is shown inverse.
static void pick_draw_volumes(void) {
	static char vn[FM_VOL_NAME + 8];
	int r, cl;
	for (r = 0; r < pick_rows; r++) {
		if (r < nvol) {
			with_colon(vn, pl->vol[r]);
			cl = pick_cur[0] && prefix_ci(pick_cur, vn, (int)strlen(vn));
			fm_volume_label(pl->vol[r], vn, sizeof(vn)); // "DF1: (Twin)"
			pick_text(vx, (WORD)(ly + r * rh), vn, VOL_COLS - 1, cl);
		} else {
			pick_text(vx, (WORD)(ly + r * rh), "", VOL_COLS - 1, 0);
		}
	}
}

static void pick_draw_list(void) {
	int r, i;
	for (r = 0; r < pick_rows; r++) {
		i = pick_top + r;
		if (i < pick_count) {
			static char vn[FM_VOL_NAME + 8];
			const char *nm = PNM(pl->order[i]);
			if (pl->kind[pl->order[i]] == PK_VOLUME) { // "Work:"
				fm_volume_label(nm, vn, sizeof(vn));
				nm = vn;
			}
			pick_text(lx, (WORD)(ly + r * rh), nm, PICK_COLS - 2,
				  i == pick_sel);
		} else if (i == pick_count && pick_more)
			pick_text(lx, (WORD)(ly + r * rh), "(more not shown)",
				  PICK_COLS - 2, 0);
		else if (r == 0 && !pick_count)
			pick_text(lx, (WORD)(ly + r * rh),
				  pick_cur[0] ? "(no drawers here)" : "(no volumes)",
				  PICK_COLS - 2, 0);
		else
			pick_text(lx, (WORD)(ly + r * rh), "", PICK_COLS - 2, 0);
	}
	pick_draw_dest();
}

static UWORD pick_lines(void) { return (UWORD)(pick_count + (pick_more ? 1 : 0)); }

static void pick_sync_prop(void) {
	UWORD total = pick_lines(), body, pot = 0;
	if (total <= pick_rows) {
		body = MAXBODY;
	} else {
		body = (UWORD)(((ULONG)pick_rows * MAXBODY) / total);
		pot = (UWORD)(((ULONG)pick_top * MAXPOT) / (total - pick_rows));
	}
	NewModifyProp(&prop_g, pick_w, 0, AUTOKNOB | FREEVERT, 0, pot, 0, body, 1);
}

static void pick_from_prop(void) {
	UWORD total = pick_lines(), top;
	if (total <= pick_rows)
		return;
	top = (UWORD)(((ULONG)prop_i.VertPot * (total - pick_rows) + 0x7FFF)
		      >> 16);
	if (top != pick_top) {
		pick_top = top;
		pick_draw_list();
	}
}

// The text field shows the location (its end, when long).
static void pick_show_path(void) {
	int l = (int)strlen(pick_cur), vis = PICK_COLS + VOL_COLS - PATH_LABEL;
	memcpy(path_buf, pick_cur, FM_MAX_PATH);
	path_si.BufferPos = (WORD)l;
	path_si.DispPos = (WORD)(l > vis ? l - vis : 0);
	RefreshGList(&path_g, pick_w, 0, 1);
}

// Read the drawers (and archives) of pick_cur, or the volumes.
static void pick_load(void) {
	static char cpath[FM_MAX_PATH];
	const struct fm_provider_ops *p;
	struct fm_file *d;
	struct fm_entry e;
	int i;

	pick_count = 0;
	fm_names_free(&pick_names);
	pick_top = 0;
	pick_sel = -1;
	pick_more = 0;
	pick_show_path();
	pick_draw_volumes();
	pick_text(lx, ly, "Reading...", PICK_COLS - 2, 0);
	fm_busy_pointer(pick_w, 1);
	if (!pick_cur[0]) {
		for (i = 0; i < nvol; i++)
			pick_add(pl->vol[i], PK_VOLUME);
	} else if ((p = fm_provider_for_path(pick_cur))
		   && (d = p->opendir(pick_cur))) {
		while (p->readdir(d, &e) > 0) {
			if (e.is_dir)
				pick_add((const char *)e.name, 0);
			else if (!fm_path_join(cpath, pick_cur, (const char *)e.name)
				 && fm_provider_browsable(cpath))
				pick_add((const char *)e.name, PK_ARCHIVE);
		}
		p->closedir(d);
	}
	fm_busy_pointer(pick_w, 0);
	pick_draw_list();
	pick_sync_prop();
}

static void pick_enter(int i) {
	static char np[FM_MAX_PATH];
	if (i < 0 || i >= pick_count || pick_entry_path(i, np))
		return;
	memcpy(pick_cur, np, FM_MAX_PATH);
	pick_load();
}

static void pick_select(int i) {
	if (i < -1 || i >= pick_count)
		return;
	pick_sel = i;
	if (i >= 0 && i < pick_top)
		pick_top = (UWORD)i;
	else if (i >= pick_top + pick_rows)
		pick_top = (UWORD)(i - pick_rows + 1);
	pick_draw_list();
	pick_sync_prop();
}

// Up one level: "Vol:" -> the volumes; "Vol:A/B" -> "Vol:A"; an archive's
// inside "Vol:A/X.zip/" -> "Vol:A"; "Vol:A/X.zip/D" -> "Vol:A/X.zip/".
static void pick_parent(void) {
	static char was[FM_MAX_PATH], ep[FM_MAX_PATH];
	int l = (int)strlen(pick_cur), cut, i;
	if (!l)
		return;
	memcpy(was, pick_cur, FM_MAX_PATH);
	if (pick_cur[l - 1] == ':') {
		pick_cur[0] = 0;
	} else {
		if (pick_cur[l - 1] == '/')
			l--; // an archive root: up to the archive's drawer
		cut = l;
		while (cut > 0 && pick_cur[cut - 1] != '/' && pick_cur[cut - 1] != ':')
			cut--;
		if (cut > 0 && pick_cur[cut - 1] == '/') {
			// "X.zip/" is a location of its own provider: keep the '/'
			const struct fm_provider_ops *a, *b;
			pick_cur[cut] = 0;
			pick_cur[cut - 1] = 0;
			a = fm_provider_for_path(pick_cur);
			pick_cur[cut - 1] = '/';
			b = fm_provider_for_path(pick_cur);
			if (a == b)
				pick_cur[cut - 1] = 0;
		} else {
			pick_cur[cut] = 0;
		}
	}
	pick_load();
	// Select where we came from, so Parent then OK is easy to undo.
	for (i = 0; i < pick_count; i++)
		if (!pick_entry_path(i, ep) && fm_path_same(ep, was)) {
			pick_select(i);
			break;
		}
}

// The text field was entered: go to the location typed, if it can be
// listed. "Work" (no ':') is taken as a volume name, "" as the volumes.
// Returns 0 (and beeps, the field back as it was) when it cannot.
static int pick_goto_typed(void) {
	static char np[FM_MAX_PATH];
	const struct fm_provider_ops *p, *q;
	struct fm_file *d;
	int l = 0, colon = 0, i;

	for (i = 0; path_buf[i] && l < FM_MAX_PATH - 2; i++) {
		if (path_buf[i] < ' ')
			continue; // (an Esc typed on KS1.3)
		if (path_buf[i] == ':')
			colon = 1;
		np[l++] = (char)path_buf[i];
	}
	np[l] = 0;
	if (l && !colon)
		np[l++] = ':', np[l] = 0;
	if (l > 1 && np[l - 1] == '/') { // "Dir/" -> "Dir", but keep "X.zip/"
		np[l - 1] = 0;
		p = fm_provider_for_path(np);
		np[l - 1] = '/';
		q = fm_provider_for_path(np);
		if (p == q)
			np[--l] = 0;
	}
	if (l) {
		p = fm_provider_for_path(np);
		if (!p || !(d = p->opendir(np))) {
			DisplayBeep(pick_w->WScreen);
			pick_show_path();
			return 0;
		}
		p->closedir(d);
	}
	memcpy(pick_cur, np, FM_MAX_PATH);
	pick_load();
	return 1;
}

void fm_string_esc(struct Gadget *g, struct StringInfo *si,
		   struct StringExtend *sx, struct Hook *hook, UBYTE *work) {
	if (IntuitionBase->LibNode.lib_Version < 37 || !GfxBase
	    || !GfxBase->DefaultFont)
		return; // 1.3: Esc arrives in the buffer as ESC_CODE
	memset(sx, 0, sizeof(*sx));
	memset(hook, 0, sizeof(*hook));
	hook->h_Entry = (HOOKFUNC)fm_esc_hook_entry;
	sx->Font = GfxBase->DefaultFont;
	sx->Pens[0] = sx->ActivePens[0] = PEN_TEXT;
	sx->Pens[1] = sx->ActivePens[1] = PEN_BG;
	sx->EditHook = hook;
	sx->WorkBuffer = work;
	si->Extension = sx;
	g->Flags |= GFLG_STRINGEXTEND;
}

void fm_string_select(struct Gadget *g, struct StringInfo *si,
		      struct StringExtend *sx, struct Hook *hook, UBYTE *work,
		      struct fm_field_sel *fs, UBYTE sel_fg, UBYTE sel_bg) {
	fm_string_esc(g, si, sx, hook, work);
	if (!(g->Flags & GFLG_STRINGEXTEND))
		return; // 1.3: no hooks, the field works as before
	memset(fs, 0, sizeof(*fs));
	fs->sx = sx;
	fs->pens[0] = sx->ActivePens[0];
	fs->pens[1] = sx->ActivePens[1];
	fs->sel[0] = sel_fg;
	fs->sel[1] = sel_bg;
	hook->h_Data = fs;
	fm_string_arm(fs);
}

void fm_string_arm(struct fm_field_sel *fs) {
	if (!fs->sx)
		return;
	fs->sx->ActivePens[0] = fs->sel[0]; // drawn selected when it activates
	fs->sx->ActivePens[1] = fs->sel[1];
	fs->state = 2;
}

// ---- Format (change format-disk) -------------------------------------------------

#define ID_FMT_TYPE 40
#define ID_FMT_QUICK 41
#define ID_FMT_VERIFY 42
#define ID_FMT_BOOT 43
#define ID_FMT_GO 44
#define RAW_F 0x23
#define RAW_Q 0x10
#define FMT_COLS 44

static void fmt_hit(struct Gadget *g, WORD x, WORD y, WORD w, WORD h, UWORD id) {
	memset(g, 0, sizeof(*g));
	g->LeftEdge = x;
	g->TopEdge = y;
	g->Width = w;
	g->Height = h;
	g->Flags = GFLG_GADGHNONE;
	g->Activation = GACT_RELVERIFY;
	g->GadgetType = GTYP_BOOLGADGET;
	g->GadgetID = id;
}

int fm_ask_format(struct Window *parent, const char *drive, char *name,
		  int max, const char *const types[], int ntypes, int *type,
		  int *quick, int *verify, int *boot, int full_ok, int boot_ok) {
	static UBYTE sbuf[32], undo[32], work[32];
	static struct StringInfo si;
	static struct StringExtend sx_ext;
	static struct Hook esc_hook;
	static struct Gadget sg, gq, gv, gb;
	static struct Border sborder;
	static WORD sxy[10];
	static struct button btype, go, cancel;
	struct NewWindow nw;
	struct Window *w;
	WORD x0 = 14, xv, y[6], bw, bh, sw;
	int result = -1, i, t = *type, q = *quick, v = *verify, b = *boot;

	font_metrics();
	if (ntypes <= 0)
		return 0;
	if (t < 0 || t >= ntypes)
		t = 0;
	if (max > (int)sizeof(sbuf))
		max = sizeof(sbuf);
	for (i = 0; i < max - 1 && name[i]; i++)
		sbuf[i] = (UBYTE)name[i];
	sbuf[i] = 0;
	bh = (WORD)(rh + 4);
	bw = (WORD)(10 * fw);
	xv = (WORD)(x0 + 13 * fw);
	sw = (WORD)(30 * fw);
	for (y[0] = 14 + 4, i = 1; i < 6; i++) // the rows
		y[i] = (WORD)(y[i - 1] + rh + (i <= 2 ? 6 : 2));
	memset(&si, 0, sizeof(si));
	si.Buffer = sbuf;
	si.UndoBuffer = undo;
	si.MaxChars = (WORD)max;
	si.BufferPos = (WORD)strlen((const char *)sbuf);
	sxy[0] = -3;             sxy[1] = -2;
	sxy[2] = (WORD)(sw + 2); sxy[3] = -2;
	sxy[4] = (WORD)(sw + 2); sxy[5] = (WORD)(rh);
	sxy[6] = -3;             sxy[7] = (WORD)(rh);
	sxy[8] = -3;             sxy[9] = -2;
	memset(&sborder, 0, sizeof(sborder));
	sborder.FrontPen = PEN_TEXT;
	sborder.DrawMode = JAM1;
	sborder.Count = 5;
	sborder.XY = sxy;
	memset(&sg, 0, sizeof(sg));
	sg.LeftEdge = xv;
	sg.TopEdge = y[1];
	sg.Width = sw;
	sg.Height = (WORD)(rh - 1);
	sg.Flags = GFLG_GADGHCOMP;
	sg.Activation = GACT_RELVERIFY;
	sg.GadgetType = GTYP_STRGADGET;
	sg.GadgetRender = (APTR)&sborder;
	sg.SpecialInfo = (APTR)&si;
	sg.GadgetID = ID_STR;
	if (IntuitionBase->LibNode.lib_Version >= 37 && GfxBase
	    && GfxBase->DefaultFont) { // Esc in the field cancels (2.0+)
		memset(&sx_ext, 0, sizeof(sx_ext));
		memset(&esc_hook, 0, sizeof(esc_hook));
		esc_hook.h_Entry = (HOOKFUNC)fm_esc_hook_entry;
		sx_ext.Font = GfxBase->DefaultFont;
		sx_ext.Pens[0] = sx_ext.ActivePens[0] = PEN_TEXT;
		sx_ext.Pens[1] = sx_ext.ActivePens[1] = PEN_BG;
		sx_ext.EditHook = &esc_hook;
		sx_ext.WorkBuffer = work;
		si.Extension = &sx_ext;
		sg.Flags |= GFLG_STRINGEXTEND;
	}
	memset(&nw, 0, sizeof(nw));
	nw.Width = (WORD)(FMT_COLS * fw + 2 * x0);
	nw.Height = (WORD)(y[5] + rh + 10 + bh + 8);
	make_button(&btype, xv, (WORD)(y[2] - 2), (WORD)(20 * fw), bh, "",
		    ID_FMT_TYPE);
	fmt_hit(&gq, x0, y[3], (WORD)(24 * fw), rh, ID_FMT_QUICK);
	fmt_hit(&gv, x0, y[4], (WORD)(24 * fw), rh, ID_FMT_VERIFY);
	fmt_hit(&gb, x0, y[5], (WORD)(24 * fw), rh, ID_FMT_BOOT);
	make_button(&go, x0, (WORD)(nw.Height - bh - 6), bw, bh, "Format",
		    ID_FMT_GO);
	make_button(&cancel, (WORD)(nw.Width - bw - x0),
		    (WORD)(nw.Height - bh - 6), bw, bh, "Cancel", ID_CANCEL);
	sg.NextGadget = &btype.g;
	btype.g.NextGadget = full_ok ? &gq : (boot_ok ? &gb : &go.g);
	gq.NextGadget = &gv;
	gv.NextGadget = boot_ok ? &gb : &go.g;
	gb.NextGadget = &go.g;
	go.g.NextGadget = &cancel.g;
	centre_on_screen(&nw);
	nw.DetailPen = (UBYTE)-1;
	nw.BlockPen = (UBYTE)-1;
	nw.IDCMPFlags = IDCMP_GADGETUP | IDCMP_RAWKEY;
	nw.Flags = WFLG_DRAGBAR | WFLG_DEPTHGADGET | WFLG_ACTIVATE
		   | WFLG_SMART_REFRESH | WFLG_NOCAREREFRESH | WFLG_RMBTRAP;
	nw.FirstGadget = &sg;
	nw.Title = (UBYTE *)"Format";
	nw.Type = WBENCHSCREEN;
	w = open_window(&nw);
	if (!w)
		return 0;
	text_at(w->RPort, x0, y[0], "Drive:", 13, PEN_TEXT, PEN_BG);
	text_at(w->RPort, xv, y[0], drive, 30, PEN_TEXT, PEN_BG);
	text_at(w->RPort, x0, y[1], "Name:", 13, PEN_TEXT, PEN_BG);
	text_at(w->RPort, x0, y[2], "File system:", 13, PEN_TEXT, PEN_BG);
	if (!full_ok)
		text_at(w->RPort, x0, y[3], "Quick format (this drive)", 26,
			PEN_TEXT, PEN_BG);
#define FMT_DRAW()                                                           \
	do {                                                                 \
		text_at(w->RPort, (WORD)(xv + fw), y[2], types[t], 18,       \
			PEN_TEXT, PEN_BG);                                   \
		if (full_ok) {                                               \
			text_at(w->RPort, x0, y[3], q ? "[x] Quick format"     \
						      : "[ ] Quick format",    \
				24, PEN_TEXT, PEN_BG);                       \
			text_at(w->RPort, x0, y[4],                          \
				q ? "    (Verify: full format)"                \
				: v ? "[x] Verify" : "[ ] Verify",           \
				26, PEN_TEXT, PEN_BG);                       \
		}                                                            \
		if (boot_ok)                                                 \
			text_at(w->RPort, x0, y[5], b ? "[x] Make bootable"    \
						      : "[ ] Make bootable",   \
				24, PEN_TEXT, PEN_BG);                       \
	} while (0)
	FMT_DRAW();
	ActivateGadget(&sg, w, 0); // type the name straight away
	while (result < 0) {
		struct IntuiMessage *m;
		WaitPort(w->UserPort);
		while ((m = (struct IntuiMessage *)GetMsg(w->UserPort))) {
			ULONG cls = m->Class;
			UWORD code = m->Code;
			struct Gadget *g = (struct Gadget *)m->IAddress;
			int id = -1;
			ReplyMsg((struct Message *)m);
			if (cls == IDCMP_GADGETUP)
				id = g->GadgetID == ID_STR
					     ? (code == ESC_CODE ? ID_CANCEL : ID_FMT_GO)
					     : g->GadgetID;
			else if (cls == IDCMP_RAWKEY)
				id = code == RAW_RETURN ? ID_FMT_GO
				     : code == RAW_ESC ? ID_CANCEL
				     : code == RAW_F   ? ID_FMT_TYPE
				     : code == RAW_Q && full_ok ? ID_FMT_QUICK
				     : code == RAW_V2 && full_ok ? ID_FMT_VERIFY
				     : code == RAW_B && boot_ok ? ID_FMT_BOOT : -1;
			if (id == ID_FMT_GO)
				result = 1;
			else if (id == ID_CANCEL)
				result = 0;
			else if (id == ID_FMT_TYPE)
				t = t + 1 < ntypes ? t + 1 : 0;
			else if (id == ID_FMT_QUICK)
				q = !q;
			else if (id == ID_FMT_VERIFY && !q)
				v = !v;
			else if (id == ID_FMT_BOOT)
				b = !b;
			if (id >= ID_FMT_TYPE && id <= ID_FMT_BOOT && result < 0)
				FMT_DRAW();
		}
		if (result == 1) // Esc typed into the field (KS1.3), or no name
			for (i = 0; sbuf[i] || !i; i++)
				if (!sbuf[0] || sbuf[i] == ESC_CODE
				    || sbuf[i] == ':' || sbuf[i] == '/') {
					result = sbuf[0] && sbuf[i] == ESC_CODE ? 0 : -1;
					if (result < 0) // no name, or ':' or '/'
						DisplayBeep(w->WScreen);
					break;
				}
	}
#undef FMT_DRAW
	drain(w);
	close_dialog(w, parent);
	if (result) {
		for (i = 0; i < max - 1 && sbuf[i]; i++)
			name[i] = (char)sbuf[i];
		name[i] = 0;
		*type = t;
		*quick = full_ok ? q : 1;
		*verify = v && !*quick;
		*boot = boot_ok && b;
	}
	return result;
}

// ---- Replace? (change replace-existing) -----------------------------------------

#define ID_REPL_YES 32
#define ID_REPL_SKIP 33
#define ID_REPL_ALL 34
#define RAW_R 0x13
#define RAW_S 0x21
#define RAW_ALL 0x20 // A
#define REPL_COLS 40

// "12345 bytes, 29-Dec-26 14:05" into the fm_str builder.
static void repl_line(const char *what, const struct fm_entry *e) {
	static const char mon[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
	char m[4];
	fm_bs(what);
	fm_bn((LONG)e->size);
	fm_bs(" bytes");
	if (e->month >= 1 && e->month <= 12) {
		m[0] = mon[(e->month - 1) * 3];
		m[1] = mon[(e->month - 1) * 3 + 1];
		m[2] = mon[(e->month - 1) * 3 + 2];
		m[3] = 0;
		fm_bs(", ");
		if (e->day < 10)
			fm_bs("0");
		fm_bn(e->day);
		fm_bs("-");
		fm_bs(m);
		fm_bs("-");
		if (e->year % 100 < 10)
			fm_bs("0");
		fm_bn(e->year % 100);
		fm_bs(e->hour < 10 ? " 0" : " ");
		fm_bn(e->hour);
		fm_bs(e->minute < 10 ? ":0" : ":");
		fm_bn(e->minute);
	}
}

int fm_ask_replace(struct Window *parent, const char *dst,
		   const struct fm_entry *src, const struct fm_entry *old,
		   int *all) {
	static struct button yes, skipb, cancel;
	static struct Gadget gall;
	static char line[2][REPL_COLS + 1], dir[FM_MAX_PATH], name[REPL_COLS + 1];
	struct NewWindow nw;
	struct Window *w;
	WORD x0 = 14, y0 = 14 + 4, bw, bh, yall;
	int result = -1, a = 0, l = (int)strlen(dst), cut;

	for (cut = l; cut > 0 && dst[cut - 1] != '/' && dst[cut - 1] != ':'; cut--)
		;
	memcpy(dir, dst, (unsigned long)cut);
	dir[cut > 0 && dst[cut - 1] == '/' ? cut - 1 : cut] = 0;
	(fm_bat(name, sizeof(name)), fm_bs("\""),
	 fm_bname(dst + cut, REPL_COLS - 16), fm_bs("\" is already in"));
	(fm_bat(line[0], sizeof(line[0])), repl_line("Existing: ", old));
	(fm_bat(line[1], sizeof(line[1])), repl_line("New:      ", src));
	font_metrics();
	bh = (WORD)(rh + 4);
	bw = (WORD)(10 * fw);
	yall = (WORD)(y0 + 5 * rh + 6);
	memset(&nw, 0, sizeof(nw));
	nw.Width = (WORD)(REPL_COLS * fw + 2 * x0);
	nw.Height = (WORD)(yall + rh + 10 + bh + 8);
	memset(&gall, 0, sizeof(gall));
	gall.LeftEdge = x0;
	gall.TopEdge = yall;
	gall.Width = (WORD)(32 * fw);
	gall.Height = rh;
	gall.Flags = GFLG_GADGHNONE;
	gall.Activation = GACT_RELVERIFY;
	gall.GadgetType = GTYP_BOOLGADGET;
	gall.GadgetID = ID_REPL_ALL;
	make_button(&yes, x0, (WORD)(nw.Height - bh - 6), bw, bh, "Replace",
		    ID_REPL_YES);
	make_button(&skipb, (WORD)((nw.Width - bw) / 2), (WORD)(nw.Height - bh - 6),
		    bw, bh, "Skip", ID_REPL_SKIP);
	make_button(&cancel, (WORD)(nw.Width - bw - x0), (WORD)(nw.Height - bh - 6),
		    bw, bh, "Cancel", ID_CANCEL);
	gall.NextGadget = &yes.g;
	yes.g.NextGadget = &skipb.g;
	skipb.g.NextGadget = &cancel.g;
	centre_on_screen(&nw);
	nw.DetailPen = (UBYTE)-1;
	nw.BlockPen = (UBYTE)-1;
	nw.IDCMPFlags = IDCMP_GADGETUP | IDCMP_RAWKEY;
	nw.Flags = WFLG_DRAGBAR | WFLG_DEPTHGADGET | WFLG_ACTIVATE
		   | WFLG_SMART_REFRESH | WFLG_NOCAREREFRESH | WFLG_RMBTRAP;
	nw.FirstGadget = &gall;
	nw.Title = (UBYTE *)"Replace?";
	nw.Type = WBENCHSCREEN;
	w = open_window(&nw);
	if (!w)
		return FM_CLASH_NOMEM;
	text_at(w->RPort, x0, y0, name, REPL_COLS, PEN_TEXT, PEN_BG);
	text_at(w->RPort, x0, (WORD)(y0 + rh), dir, REPL_COLS, PEN_TEXT, PEN_BG);
	text_at(w->RPort, x0, (WORD)(y0 + 3 * rh), line[0], REPL_COLS, PEN_TEXT,
		PEN_BG);
	text_at(w->RPort, x0, (WORD)(y0 + 4 * rh), line[1], REPL_COLS, PEN_TEXT,
		PEN_BG);
#define REPL_DRAW()                                                          \
	text_at(w->RPort, x0, yall, a ? "[x] Do the same for the rest"       \
				      : "[ ] Do the same for the rest",      \
		30, PEN_TEXT, PEN_BG)
	REPL_DRAW();
	while (result < 0) {
		struct IntuiMessage *m;
		WaitPort(w->UserPort);
		while ((m = (struct IntuiMessage *)GetMsg(w->UserPort))) {
			ULONG cls = m->Class;
			UWORD code = m->Code;
			struct Gadget *g = (struct Gadget *)m->IAddress;
			int id = -1;
			ReplyMsg((struct Message *)m);
			if (cls == IDCMP_GADGETUP)
				id = g->GadgetID;
			else if (cls == IDCMP_RAWKEY)
				id = code == RAW_RETURN || code == RAW_R ? ID_REPL_YES
				     : code == RAW_S   ? ID_REPL_SKIP
				     : code == RAW_ESC ? ID_CANCEL
				     : code == RAW_ALL ? ID_REPL_ALL : -1;
			if (id == ID_REPL_YES)
				result = FM_CLASH_REPLACE;
			else if (id == ID_REPL_SKIP)
				result = FM_CLASH_SKIP;
			else if (id == ID_CANCEL)
				result = FM_CLASH_CANCEL;
			else if (id == ID_REPL_ALL) {
				a = !a;
				REPL_DRAW();
			}
		}
	}
#undef REPL_DRAW
	drain(w);
	close_dialog(w, parent);
	*all = a;
	return result;
}

// ---- Options card (change options-card) -----------------------------------------

#define ID_OPT_TB 30
#define ID_OPT_VIEW 31
#define RAW_A 0x20

int fm_ask_options(struct Window *parent, int *toolbar, int *view,
		   const char *const views[], int nviews) {
	static struct button bview, ok, cancel;
	static struct Gadget gtb;
	struct NewWindow nw;
	struct Window *w;
	WORD x0 = 14, y1, y2, xv, bw, bh;
	int tb = *toolbar, v = *view, result = -1;

	if (nviews <= 0)
		return 0;
	if (v < 0 || v >= nviews)
		v = 0;
	font_metrics();
	bh = (WORD)(rh + 4);
	bw = (WORD)(10 * fw);
	y1 = (WORD)(14 + 4);
	y2 = (WORD)(y1 + rh + 10);
	xv = (WORD)(x0 + 14 * fw);
	memset(&nw, 0, sizeof(nw));
	nw.Width = (WORD)(xv + 14 * fw + x0);
	nw.Height = (WORD)(y2 + bh + 12 + bh + 8);
	memset(&gtb, 0, sizeof(gtb));
	gtb.LeftEdge = x0;
	gtb.TopEdge = y1;
	gtb.Width = (WORD)(24 * fw);
	gtb.Height = rh;
	gtb.Flags = GFLG_GADGHNONE;
	gtb.Activation = GACT_RELVERIFY;
	gtb.GadgetType = GTYP_BOOLGADGET;
	gtb.GadgetID = ID_OPT_TB;
	make_button(&bview, xv, y2, (WORD)(14 * fw), bh, "", ID_OPT_VIEW);
	make_button(&ok, x0, (WORD)(nw.Height - bh - 6), bw, bh, "OK", ID_OK);
	make_button(&cancel, (WORD)(nw.Width - bw - x0),
		    (WORD)(nw.Height - bh - 6), bw, bh, "Cancel", ID_CANCEL);
	gtb.NextGadget = &bview.g;
	bview.g.NextGadget = &ok.g;
	ok.g.NextGadget = &cancel.g;
	centre_on_screen(&nw);
	nw.DetailPen = (UBYTE)-1;
	nw.BlockPen = (UBYTE)-1;
	nw.IDCMPFlags = IDCMP_GADGETUP | IDCMP_RAWKEY;
	nw.Flags = WFLG_DRAGBAR | WFLG_DEPTHGADGET | WFLG_ACTIVATE
		   | WFLG_SMART_REFRESH | WFLG_NOCAREREFRESH | WFLG_RMBTRAP;
	nw.FirstGadget = &gtb;
	nw.Title = (UBYTE *)"Options";
	nw.Type = WBENCHSCREEN;
	w = open_window(&nw);
	if (!w)
		return 0;
	text_at(w->RPort, x0, (WORD)(y2 + 2), "Default view:", 13, PEN_TEXT,
		PEN_BG);

#define OPT_DRAW()                                                           \
	do {                                                                 \
		text_at(w->RPort, x0, y1, tb ? "[x] Address toolbar"        \
					     : "[ ] Address toolbar",        \
			22, PEN_TEXT, PEN_BG);                               \
		text_at(w->RPort, (WORD)(xv + fw), (WORD)(y2 + 2), views[v],  \
			12, PEN_TEXT, PEN_BG);                               \
	} while (0)

	OPT_DRAW();
	while (result < 0) {
		struct IntuiMessage *m;
		WaitPort(w->UserPort);
		while ((m = (struct IntuiMessage *)GetMsg(w->UserPort))) {
			ULONG cls = m->Class;
			UWORD code = m->Code;
			struct Gadget *g = (struct Gadget *)m->IAddress;
			int id = -1;
			ReplyMsg((struct Message *)m);
			if (cls == IDCMP_GADGETUP)
				id = g->GadgetID;
			else if (cls == IDCMP_RAWKEY)
				id = code == RAW_RETURN ? ID_OK
				     : code == RAW_ESC ? ID_CANCEL
				     : code == RAW_A   ? ID_OPT_TB
				     : code == RAW_V   ? ID_OPT_VIEW : -1;
			if (id == ID_OK)
				result = 1;
			else if (id == ID_CANCEL)
				result = 0;
			else if (id == ID_OPT_TB)
				tb = !tb;
			else if (id == ID_OPT_VIEW)
				v = v + 1 < nviews ? v + 1 : 0;
			if ((id == ID_OPT_TB || id == ID_OPT_VIEW) && result < 0)
				OPT_DRAW();
		}
	}
#undef OPT_DRAW
	drain(w);
	close_dialog(w, parent);
	if (result) {
		*toolbar = tb;
		*view = v;
	}
	return result;
}

int fm_pick_drawer(struct Window *parent, const char *title, const char *what,
		   const char *ok_label, char *path) {
	static struct button parent_b, ok, cancel;
	static WORD frame_xy[10], vframe_xy[10], pframe_xy[10];
	static struct Border frame, vframe, pframe;
	static struct StringExtend sx_ext;
	static struct Hook esc_hook;
	static char d[FM_MAX_PATH];
	struct NewWindow nw;
	struct Screen wb;
	WORD bw, bh, pw = 16, path_y, path_x, path_w;
	ULONG last_s = 0, last_m = 0;
	int last_row = -2, result = -1, i;

	pl = (struct pick_list *)AllocMem(sizeof(*pl), MEMF_PUBLIC | MEMF_CLEAR);
	if (!pl) {
		no_memory = 1;
		return -1;
	}
	font_metrics();
	memset(&wb, 0, sizeof(wb));
	if (!GetScreenData((APTR)&wb, sizeof(wb), WBENCHSCREEN, 0))
		wb.Height = 200;
	pick_rows = wb.Height >= 240 ? 10 : 6;
	bw = (WORD)(11 * fw);
	bh = (WORD)(rh + 4);
	vx = 14;
	vw = (WORD)((VOL_COLS - 1) * fw);
	path_y = (WORD)(14 + rh + 6);
	path_x = (WORD)(vx + PATH_LABEL * fw);
	path_w = (WORD)((VOL_COLS + PICK_COLS - PATH_LABEL) * fw);
	lx = (WORD)(vx + VOL_COLS * fw + 4);
	ly = (WORD)(path_y + rh + 10);
	lw = (WORD)((PICK_COLS - 2) * fw);
	lh = (WORD)(pick_rows * rh);
	dest_y = (WORD)(ly + lh + 6);

	memset(&nw, 0, sizeof(nw));
	nw.Width = (WORD)(lx + lw + 4 + pw + 14);
	nw.Height = (WORD)(dest_y + rh + 6 + bh + 6);

	// Frames, drawn with DrawBorder relative to (0, 0).
#define BOX(xy, x0, y0, x1, y1) do {                                       \
		xy[0] = (x0); xy[1] = (y0); xy[2] = (x1); xy[3] = (y0);     \
		xy[4] = (x1); xy[5] = (y1); xy[6] = (x0); xy[7] = (y1);     \
		xy[8] = (x0); xy[9] = (y0); } while (0)
	BOX(frame_xy, (WORD)(lx - 3), (WORD)(ly - 3), (WORD)(lx + lw + 4 + pw + 1),
	    (WORD)(ly + lh + 2));
	BOX(vframe_xy, (WORD)(vx - 3), (WORD)(ly - 3), (WORD)(vx + vw + 2),
	    (WORD)(ly + lh + 2));
	BOX(pframe_xy, (WORD)(path_x - 3), (WORD)(path_y - 2),
	    (WORD)(path_x + path_w + 2), (WORD)(path_y + rh));
#undef BOX
	memset(&frame, 0, sizeof(frame));
	frame.FrontPen = PEN_TEXT;
	frame.DrawMode = JAM1;
	frame.Count = 5;
	frame.XY = frame_xy;
	vframe = frame;
	vframe.XY = vframe_xy;
	pframe = frame;
	pframe.XY = pframe_xy;
	frame.NextBorder = &vframe;
	vframe.NextBorder = &pframe;

	memset(&prop_i, 0, sizeof(prop_i));
	prop_i.Flags = AUTOKNOB | FREEVERT;
	prop_i.VertBody = MAXBODY;
	memset(&prop_g, 0, sizeof(prop_g));
	prop_g.LeftEdge = (WORD)(lx + lw + 4);
	prop_g.TopEdge = ly;
	prop_g.Width = pw;
	prop_g.Height = lh;
	prop_g.Flags = GFLG_GADGHNONE;
	prop_g.Activation = GACT_RELVERIFY | GACT_IMMEDIATE | GACT_FOLLOWMOUSE;
	prop_g.GadgetType = GTYP_PROPGADGET;
	prop_g.GadgetRender = (APTR)&prop_knob;
	prop_g.SpecialInfo = (APTR)&prop_i;
	prop_g.GadgetID = ID_PROP;

	memset(&path_si, 0, sizeof(path_si));
	memset(path_buf, 0, sizeof(path_buf));
	path_si.Buffer = path_buf;
	path_si.UndoBuffer = path_undo;
	path_si.MaxChars = FM_MAX_PATH;
	memset(&path_g, 0, sizeof(path_g));
	path_g.LeftEdge = path_x;
	path_g.TopEdge = path_y;
	path_g.Width = path_w;
	path_g.Height = (WORD)(rh - 1);
	path_g.Flags = GFLG_GADGHCOMP;
	path_g.Activation = GACT_RELVERIFY;
	path_g.GadgetType = GTYP_STRGADGET;
	path_g.SpecialInfo = (APTR)&path_si;
	path_g.GadgetID = ID_PATH;
	if (IntuitionBase->LibNode.lib_Version >= 37 && GfxBase
	    && GfxBase->DefaultFont) { // Esc in the field cancels (see above)
		memset(&sx_ext, 0, sizeof(sx_ext));
		memset(&esc_hook, 0, sizeof(esc_hook));
		esc_hook.h_Entry = (HOOKFUNC)fm_esc_hook_entry;
		sx_ext.Font = GfxBase->DefaultFont;
		sx_ext.Pens[0] = sx_ext.ActivePens[0] = PEN_TEXT;
		sx_ext.Pens[1] = sx_ext.ActivePens[1] = PEN_BG;
		sx_ext.EditHook = &esc_hook;
		sx_ext.WorkBuffer = path_work;
		path_si.Extension = &sx_ext;
		path_g.Flags |= GFLG_STRINGEXTEND;
	}

	make_button(&parent_b, vx, (WORD)(nw.Height - bh - 6), bw, bh, "Parent",
		    ID_PARENT);
	make_button(&ok, (WORD)((nw.Width - bw) / 2), (WORD)(nw.Height - bh - 6),
		    bw, bh, ok_label, ID_OK);
	make_button(&cancel, (WORD)(nw.Width - bw - vx), (WORD)(nw.Height - bh - 6),
		    bw, bh, "Cancel", ID_CANCEL);
	path_g.NextGadget = &prop_g;
	prop_g.NextGadget = &parent_b.g;
	parent_b.g.NextGadget = &ok.g;
	ok.g.NextGadget = &cancel.g;
	centre_on_screen(&nw);
	nw.DetailPen = (UBYTE)-1;
	nw.BlockPen = (UBYTE)-1;
	nw.IDCMPFlags = IDCMP_GADGETUP | IDCMP_GADGETDOWN | IDCMP_MOUSEMOVE
			| IDCMP_MOUSEBUTTONS | IDCMP_RAWKEY | IDCMP_CLOSEWINDOW;
	nw.Flags = WFLG_DRAGBAR | WFLG_DEPTHGADGET | WFLG_CLOSEGADGET
		   | WFLG_ACTIVATE | WFLG_SMART_REFRESH | WFLG_NOCAREREFRESH
		   | WFLG_RMBTRAP;
	nw.FirstGadget = &path_g;
	nw.Title = (UBYTE *)title;
	nw.Type = WBENCHSCREEN;
	pick_w = open_window(&nw);
	if (!pick_w) {
		FreeMem(pl, sizeof(*pl));
		pl = 0;
		return -1;
	}
	DrawBorder(pick_w->RPort, &frame, 0, 0);
	pick_text(vx, 14, what, VOL_COLS + PICK_COLS, 0);
	pick_text(vx, path_y, "Drawer:", PATH_LABEL - 1, 0);
	{
		ULONG id[PICK_ROOTS];
		nvol = (UWORD)fm_provider_roots(pl->vol, pl->vdev, id, PICK_ROOTS);
	}
	if ((WORD)nvol < 0)
		nvol = 0;
	for (i = 1; i < nvol; i++) { // by name, as the tree shows them
		int j;
		static char t[FM_VOL_NAME];
		memcpy(t, pl->vol[i], FM_VOL_NAME);
		for (j = i; j > 0 && name_cmp(pl->vol[j - 1], t) > 0; j--)
			memcpy(pl->vol[j], pl->vol[j - 1], FM_VOL_NAME);
		memcpy(pl->vol[j], t, FM_VOL_NAME);
	}
	memcpy(pick_cur, path, FM_MAX_PATH);
	pick_load();

	while (result < 0) {
		struct IntuiMessage *m;
		WaitPort(pick_w->UserPort);
		while (result < 0
		       && (m = (struct IntuiMessage *)GetMsg(pick_w->UserPort))) {
			ULONG cls = m->Class, s = m->Seconds, us = m->Micros;
			UWORD code = m->Code;
			WORD mx = m->MouseX, my = m->MouseY;
			struct Gadget *g = (struct Gadget *)m->IAddress;
			ReplyMsg((struct Message *)m);
			switch (cls) {
			case IDCMP_CLOSEWINDOW:
				result = 0;
				break;
			case IDCMP_GADGETUP:
				if (g->GadgetID == ID_OK)
					result = 1;
				else if (g->GadgetID == ID_CANCEL)
					result = 0;
				else if (g->GadgetID == ID_PARENT)
					pick_parent();
				else if (g->GadgetID == ID_PROP)
					pick_from_prop();
				else if (g->GadgetID == ID_PATH) {
					int esc = code == ESC_CODE;
					for (i = 0; path_buf[i]; i++)
						if (path_buf[i] == ESC_CODE)
							esc = 1; // KS1.3: Esc typed in
					if (esc)
						result = 0;
					else
						pick_goto_typed();
				}
				break;
			case IDCMP_GADGETDOWN:
			case IDCMP_MOUSEMOVE:
				pick_from_prop();
				break;
			case IDCMP_MOUSEBUTTONS:
				if (code != SELECTDOWN || my < ly || my >= ly + lh)
					break;
				if (mx >= vx && mx < vx + vw) { // a volume: go there
					int r = fm_divw(my - ly, rh);
					if (r < nvol) {
						with_colon(pick_cur, pl->vol[r]);
						pick_load();
					}
					last_row = -2;
				} else if (mx >= lx && mx < lx + lw) {
					int row = pick_top + fm_divw(my - ly, rh);
					if (row >= pick_count) {
						pick_select(-1);
						last_row = -2;
					} else if (row == last_row
						   && DoubleClick(last_s, last_m, s, us)) {
						last_row = -2;
						pick_enter(row); // double-click: open it
					} else {
						pick_select(row);
						last_row = row;
						last_s = s;
						last_m = us;
					}
				}
				break;
			case IDCMP_RAWKEY:
				if (code == RAW_ESC)
					result = 0;
				else if (code == RAW_RETURN)
					result = 1;
				else if (code == RAW_UP && pick_count)
					pick_select(pick_sel > 0 ? pick_sel - 1 : 0);
				else if (code == RAW_DOWN && pick_count)
					pick_select(pick_sel + 1 < pick_count
						    ? pick_sel + 1 : pick_count - 1);
				else if (code == RAW_RIGHT)
					pick_enter(pick_sel);
				else if (code == RAW_LEFT || code == RAW_BS)
					pick_parent();
				break;
			}
			if (result == 1 && !pick_dest(d)) {
				DisplayBeep(pick_w->WScreen); // no drawer chosen yet
				result = -1;
			}
		}
	}
	if (result == 1)
		memcpy(path, d, FM_MAX_PATH);
	drain(pick_w);
	close_dialog(pick_w, parent);
	pick_w = 0;
	fm_names_free(&pick_names);
	FreeMem(pl, sizeof(*pl));
	pl = 0;
	return result;
}

// ---- wait pointer ------------------------------------------------------------
// 3.0+: Intuition's own busy pointer, shown after a short delay (quick
// actions do not flicker). Earlier Kickstarts: a 16x16 clock sprite, which
// SetPointer needs in chip memory (copied there on first use).

static const UWORD wait_sprite[] = {
	0x0000, 0x0000, // position/control words
	0x0400, 0x07C0, 0x0000, 0x07C0, 0x0100, 0x0380, 0x0000, 0x07E0,
	0x07C0, 0x1FF8, 0x1FF0, 0x3FEC, 0x3FF8, 0x7FDE, 0x3FF8, 0x7FBE,
	0x7FFC, 0xFF7F, 0x7EFC, 0xFFFF, 0x7FFC, 0xFFFF, 0x3FF8, 0x7FFE,
	0x3FF8, 0x7FFE, 0x1FF0, 0x3FFC, 0x07C0, 0x1FF8, 0x0000, 0x07E0,
	0x0000, 0x0000, // end
};
static UWORD *wait_chip;

void fm_busy_pointer(struct Window *w, int on) {
	if (!w)
		return;
	if (IntuitionBase->LibNode.lib_Version >= 39) {
		struct TagItem t[3];
		t[0].ti_Tag = WA_BusyPointer;
		t[0].ti_Data = (ULONG)(on != 0);
		t[1].ti_Tag = WA_PointerDelay;
		t[1].ti_Data = (ULONG)(on != 0);
		t[2].ti_Tag = TAG_DONE;
		SetWindowPointerA(w, t);
		return;
	}
	if (!on) {
		ClearPointer(w);
		return;
	}
	if (!wait_chip) {
		wait_chip = (UWORD *)AllocMem(sizeof(wait_sprite), MEMF_CHIP);
		if (!wait_chip)
			return;
		memcpy(wait_chip, wait_sprite, sizeof(wait_sprite));
	}
	SetPointer(w, wait_chip, 16, 16, -6, 0);
}

void fm_busy_free(void) {
	if (wait_chip)
		FreeMem(wait_chip, sizeof(wait_sprite));
	wait_chip = 0;
}
