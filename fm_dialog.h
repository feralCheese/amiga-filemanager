// fm_dialog - small modal dialogs for commands (task 4.2), KS1.3 Intuition
// only: a name prompt (string gadget), a yes/no requester and a popup
// (context) menu.
#pragma once

#include <exec/types.h>
#include <intuition/intuition.h>
#include <intuition/sghooks.h>
#include <utility/hooks.h>

// Esc in a string gadget (change address-toolbar): on 2.0+ the gadget
// ends with GADGETUP Code FM_ESC_CODE; on 1.3 the character itself is
// typed into the buffer. fm_string_esc sets the 2.0+ hook up on g (the
// caller keeps sx, hook and work, FM-sized, as long as the gadget lives).
#define FM_ESC_CODE 0x1B
void fm_string_esc(struct Gadget *g, struct StringInfo *si,
		   struct StringExtend *sx, struct Hook *hook, UBYTE *work);

// The address field's selection on focus (change options-card), 2.0+:
// while armed, the field is drawn selected (ActivePens sel) when it
// becomes active; the first printable key replaces the text, Backspace or
// Del clears it, a cursor key, Home, End or a second click drops the
// selection and edits in place. On 1.3 (no edit hooks) nothing changes.
// fm_string_arm arms it again after the field was left; call it when the
// gadget is not active.
struct fm_field_sel {
	struct StringExtend *sx;
	UBYTE pens[2], sel[2];
	volatile UBYTE state; // 0 off, 1 selected (active), 2 armed
};
void fm_string_select(struct Gadget *g, struct StringInfo *si,
		      struct StringExtend *sx, struct Hook *hook, UBYTE *work,
		      struct fm_field_sel *fs, UBYTE sel_fg, UBYTE sel_bg);
void fm_string_arm(struct fm_field_sel *fs);

// The Options card (change options-card): Address toolbar ([x]; a click
// or A) and Default view (a click or V steps through views[0..nviews-1]),
// OK (Return) or Cancel (Esc). *toolbar and *view hold the starting
// values and receive the result. Returns 1 for OK.
int fm_ask_options(struct Window *parent, int *toolbar, int *view,
		   const char *const views[], int nviews);

// Ask for a name. buf holds the initial text and receives the result
// (max bytes including the NUL). Return in the text field or OK accepts,
// Cancel / Esc (outside the field) declines. Returns 1 on OK.
int fm_ask_string(struct Window *parent, const char *title,
		  const char *prompt, char *buf, int max);

// 1 if a dialog, card, question or menu could not open for lack of memory
// since the last call. Those functions then return as if cancelled.
int fm_dialog_no_memory(void);

// Yes/no requester (the system's own; on KS1.3 Left-Amiga+V / +B answer it from
// the keyboard). Returns 1 for yes. With yes NULL it is a notice with the
// one button no (returns 0).
int fm_confirm(struct Window *parent, const char *line1, const char *line2,
	       const char *yes, const char *no);

// Popup menu at screen position (x, y). enabled[i] == 0 shows item i
// ghosted and unselectable; items[i] == NULL is a separator line (pass
// enabled 0 for it). At most 32 rows. Hold-and-release with the right button, a left
// click, or Up/Down + Return pick an item; Esc or clicking elsewhere
// cancels. Returns the item index or -1.
int fm_popup(struct Window *parent, WORD x, WORD y,
	     const char *const items[], const UBYTE enabled[], int n);

// A name clash in a copy, move, paste or drop (change replace-existing):
// "<name> is already in <drawer>", the existing and the new file's size
// and date, Replace (R or Return), Skip (S) or Cancel (Esc), and "Do the
// same for the rest" (A). Returns FM_CLASH_REPLACE, _SKIP or _CANCEL, or
// _NOMEM when there is no memory for the question;
// *all receives the checkbox.
struct fm_entry;
int fm_ask_replace(struct Window *parent, const char *dst,
		   const struct fm_entry *src, const struct fm_entry *old,
		   int *all);

// The Format card (change format-disk): the drive, the new volume's Name
// (a field, typed into straight away; Return there is Format), File
// system (a click or F steps through types[0..ntypes-1]), and, when
// full_ok, Quick format (Q) and Verify (V); Make bootable (B) when
// boot_ok. Format or Cancel (Esc). name (max bytes) holds the default and
// receives the name. Returns 1 for Format, with the choices set.
int fm_ask_format(struct Window *parent, const char *drive, char *name,
		  int max, const char *const types[], int ntypes, int *type,
		  int *quick, int *verify, int *boot, int full_ok, int boot_ok);

// A tooltip (change ui-polish): text in a small framed box centred on
// screen x, with its top at screen y, kept on the screen. It never takes
// the focus and has no input. fm_tip_close(NULL) does nothing.
struct Window *fm_tip_open(WORD x, WORD y, const char *text);
void fm_tip_close(struct Window *tip);

// fm_popup for the keyboard menus (change ui-polish). start >= 0 puts the
// cursor on the first enabled item from there (a popup opened by a key).
// lr is a set of FM_POPUP_KEY_* bits: Left, Right and Esc then return
// FM_POPUP_LEFT / _RIGHT / _ESC (a click elsewhere still returns -1), so
// the caller can move between menu levels; without its bit Left and Right
// do nothing and Esc returns -1. at (may be NULL) receives where the popup was and its
// cursor row: the next level opens beside it.
#define FM_POPUP_KEY_LEFT  1
#define FM_POPUP_KEY_RIGHT 2
#define FM_POPUP_KEY_ESC   4
#define FM_POPUP_LEFT  (-3)
#define FM_POPUP_RIGHT (-4)
#define FM_POPUP_ESC   (-5)
struct fm_popup_at {
	WORD x, y, w; // the popup window (screen)
	WORD cur_y;   // screen y of the cursor row
	int cur;      // the cursor row, or -1
};
int fm_popup_ex(struct Window *parent, WORD x, WORD y,
		const char *const items[], const UBYTE enabled[], int n,
		int start, int lr, struct fm_popup_at *at);

// Protection bits editor: one checkbox per flag in avail (h s p a r w e d,
// KS1.3 List order); a click or the flag's letter toggles it, Return = OK,
// Esc = Cancel. `what` is the header line (file name or item count).
// *prot is the starting state and receives the result. Returns 1 on OK.
int fm_edit_prot(struct Window *parent, const char *title, const char *what,
		 ULONG avail, ULONG *prot);

// Disk Copy's question (change disk-copy): From and To among names[0..n-1]
// (a click on either, or F / T, steps to the next), Verify ([x]; a click
// or V), Copy (Return) or Cancel (Esc). *from, *to, *verify hold the
// starting choice and receive the result. Returns 1 for Copy.
int fm_ask_diskcopy(struct Window *parent, const char *const names[], int n,
		    int *from, int *to, int *verify);

// Properties card: a window of "label: value" lines with an OK button,
// for information (and, with fm_card_edit, one text to change). Lines can be redrawn while it is open (live
// counts); fm_card_poll() lets the caller keep working until the user
// closes it with OK, the close gadget, Return or Esc. One card at a time.
#define FM_CARD_MAX_LINES 14 // with topaz 9, 14 lines fit a 200-line screen
int fm_card_open(struct Window *parent, const char *title, int lines);
void fm_card_line(int i, const char *label, const char *value);
// text across the whole width of line i (FM_CARD_COLS characters).
void fm_card_text(int i, const char *text);
#define FM_CARD_COLS 46
// Before fm_card_open(): that card gets a text field across line i, holding
// buf (max bytes with the NUL, at most FM_CARD_EDIT_MAX). It is not active
// at first, so the card's keys work as ever; a click or C starts typing.
// Return in it is OK, Esc closes the card (change edit-file-comments).
#define FM_CARD_EDIT_MAX 80
void fm_card_edit(int i, char *buf, int max);
// After the card was closed: 1 = with OK or Return, and buf holds the field's
// text; 0 = with Esc or the close gadget, buf is as it was.
int fm_card_ok(void);
// A bar over the value column of line i: part of whole filled.
void fm_card_bar(int i, ULONG part, ULONG whole);
int fm_card_poll(void);  // 1 = closed by the user (non-blocking)
void fm_card_wait(void); // until closed
void fm_card_close(void);

// Drawer picker for Copy To / Move To: lists the drawers (and archives) of
// a location, beside a column of the volumes (a click jumps there) and
// under a text field with the location (type a path or a volume name,
// Return goes there); a click selects, a double-click or Right opens,
// Parent / Left / Backspace go up, OK or Return confirms the selected
// drawer (or, with none selected, the location shown), Cancel / Esc / the
// close gadget back out. what is the header line ("Copy 3 items
// to:"), ok_label the OK button's text. path holds the starting location
// ("" = the volumes) and receives the choice (FM_MAX_PATH bytes).
// Returns 1 chosen, 0 cancelled, -1 could not open (memory).
int fm_pick_drawer(struct Window *parent, const char *title, const char *what,
		   const char *ok_label, char *path);

// Wait pointer on window w (on = 1) or the normal one back (0). 3.0+ uses
// Intuition's busy pointer (shown after a short delay), earlier Kickstarts
// a clock sprite. fm_busy_free() at exit.
void fm_busy_pointer(struct Window *w, int on);
void fm_busy_free(void);
