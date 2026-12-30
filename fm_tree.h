// fm_tree - the directory treeview (task 3.2): computer root -> mounted
// volumes -> directories, expanded lazily through the provider interface.
// Nodes live in a fixed array carved from FM_POOL_TREE (design D5); removed
// branches go back to a free list.
#pragma once

#include <exec/types.h>
#include <graphics/rastport.h>
#include <intuition/intuition.h>
#include "fm_provider.h"

// Build the root and its volumes. Call once after fm_pool_init() and
// provider registration. Returns 1 on success.
int fm_tree_init(void);

// Where and how to draw: pane rectangle inside the window, font metrics.
// row_h is the height of a row; text_h (font height + 2) the line of text
// and icon centred in it - rows are taller on laced / high-resolution
// screens.
// The bottom of the rectangle holds a horizontal scroller (gadget added
// to win) for rows wider than the tree.
void fm_tree_layout(struct Window *win, WORD x, WORD y, WORD w, WORD h,
		    WORD font_w, WORD row_h, WORD text_h);

// IDCMP_GADGETDOWN/UP/MOUSEMOVE: 1 if it was the tree's scroller.
int fm_tree_gadget(ULONG idcmp_class, APTR address);
// Remove the scroller before the window closes.
void fm_tree_detach(void);
void fm_tree_draw(void);

// Input. Each returns 0 for nothing to do, FM_TREE_NAV when the selection
// changed (the caller redraws and navigates the pane to
// fm_tree_selected_path()), or FM_TREE_REDRAW when only the tree changed:
// expanding or collapsing does not list the pane again (change
// tree-improvements). Coordinates are window-relative; keys are Amiga raw
// key codes.
#define FM_TREE_NAV    1
#define FM_TREE_REDRAW 2
int fm_tree_click(WORD x, WORD y);
int fm_tree_key(UWORD rawkey);

// Re-read the volume list and every expanded directory, keeping the
// expansion state of entries that still exist. Returns 1 when the
// selection had to move (its directory disappeared).
int fm_tree_refresh(void);
// Re-read only the selected node's children, if they have been read
// (change auto-refresh): new or removed sub-drawers of the drawer shown.
// Returns 0 or FM_ERR_*.
int fm_tree_refresh_selected(void);
// Select the selected node's parent (a volume's is the computer root).
// Returns 0 at the computer root (change address-toolbar).
int fm_tree_select_parent(void);

// Re-read only the volume list (no disk is read: mounted volumes come from
// the DOS list), for disks inserted and removed (change volume-events).
// Returns bit 0 = the volumes changed, bit 1 = the selection had to move
// (it was on or below a volume that went away; it is now the computer
// root). added/removed (FM_MAX_NAME, may be 0) get the name of a volume
// that appeared / went away, or "".
int fm_tree_refresh_volumes(char *added, char *removed);
// ... | 4: a disk is now reached another way ("Twin:" is "DF1:"): paths of
// nodes changed (change same-name-disks).
// Select the volume called name in drive dev. 0 if it is not there (yet).
// The disk (fm_volume.h) that path, as the tree gives it, is on: also right
// when a disk of the same name has arrived that the tree has not seen yet.
ULONG fm_tree_path_id(const char *path);
int fm_tree_select_drive(const char *dev, const char *name);

// Path of the selected node ("DF0:", "Work:Docs/Old"); "" for the computer
// root. Returns 1 when it is a directory, 0 for the root.
int fm_tree_selected_path(char *out);

// Path of node n (as returned by fm_tree_hit) into out; "" for the root.
void fm_tree_node_path(UWORD n, char *out);

// Select node n (a drag & drop target) and redraw. Does not navigate.
void fm_tree_select_node(UWORD n);

// Select the node whose path is `path` ("" = the computer root), if the
// tree holds it. Returns 1 if found. Does not navigate or redraw.
int fm_tree_select_path(const char *path);

// Drag & drop (task 4.5). fm_tree_hit returns the node under a window
// position that is a valid drop target (any node, but never the computer
// root nor the +/- toggle column), or NONE. fm_tree_hover shows a box on
// the dragged-over node and clears the old one; only the two rows that
// change are repainted.
#define FM_TREE_NO_NODE ((UWORD)0xFFFF)
UWORD fm_tree_hit(WORD x, WORD y);
// Any node under (x, y), the computer root included; NONE off the rows.
UWORD fm_tree_node_at(WORD x, WORD y);
void fm_tree_hover(UWORD node);
// While dragging near the tree's top/bottom edge, scroll one row and
// return 1 so the caller redraws. 0 away from the edges (or at an end).
// fm_tree_hit must be re-run by the caller after this (the pointer may
// now sit on a different node).
int fm_tree_drag_scroll(WORD y);

// Select the node for path ("Vol:a/b"), reading and expanding the levels
// on the way. Returns 1 if found. Does not navigate or redraw.
int fm_tree_reveal(const char *path);

// FM_ERR_* of the last failed directory read, 0 if none, and the path it
// failed on (for the status line).
int fm_tree_last_error(const char **path);

// The computer root's label (renamable; fm_prefs keeps it). Redraw after.
void fm_tree_set_root_name(const char *name);

// Drives without a usable disk (change tree-improvements): FM_DISK_* of
// node n, of the selected node, or of the computer-root path ("DF1:",
// also "DF1: (No disk)" as the pane names it); FM_DISK_OK (0) for
// everything else. Such a node has no children and is not a drop target;
// its path must not be opened.
int fm_tree_node_disk(UWORD n);
int fm_tree_selected_disk(void);
int fm_tree_path_disk(const char *path);

// The selected node, and the drive of a computer-root node n (a volume or
// a drive without a disk): its name ("DF0", no ':') into dev
// (FM_MAX_DEV). Returns 0 for other nodes (change disk-copy).
UWORD fm_tree_selected_node(void);
// Node n's row in window coordinates (left edge of the tree, top, height):
// 0 when it is not in view (Shift+F10, change ui-polish).
int fm_tree_node_box(UWORD n, WORD *x, WORD *y, WORD *h);
int fm_tree_node_drive(UWORD n, char *dev);

// Box node n while its context menu, and the command chosen there, act on
// it; FM_TREE_NO_NODE takes the box away (change tree-improvements).
void fm_tree_mark(UWORD n);

// Nodes in use / capacity (memory audit, task 7.3).
UWORD fm_tree_nodes_used(void);
UWORD fm_tree_nodes_max(void);
