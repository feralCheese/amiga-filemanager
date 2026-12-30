| OnePlane - for the 68000 boot floppy: gives a stock Amiga (512K, Kickstart
| 1.x) the memory of the AmigaDOS screen's second bitplane, 20K on PAL and 16K
| on NTSC. The screen then has 2 colours. With more memory it only clears the
| CLI window, and from Kickstart 2.0 on it does nothing at all (there the CLI
| window opens only when something is written to it). Replaces exe2adf's add21k, which frees a PAL-sized plane
| on every Amiga and so crashes NTSC ones (change ntsc-boot-disks).
|
| It changes the screen only if all of this is so:
|   - exec is older than V36 (2.0);
|   - there is less than 768K of memory in all;
|   - there is a Workbench screen, 2 planes deep, with a second plane.
| The display is rebuilt without the plane, and has been shown so, before
| the plane is freed. Its size is taken from the screen's own bitmap.
|
| Position-independent 68000 code. Built by build.ps1.
	.text
	.even
	.globl _start
_start:
	movem.l %d2-%d4/%a2-%a6,-(%sp)
	move.l 4.w,%a5              | exec
	cmp.w #36,20(%a5)           | LIB_VERSION
	jcc 9f
	| Clear the CLI window.
	move.l %a5,%a6
	lea dosname(%pc),%a1
	moveq #0,%d0
	jsr -552(%a6)               | OpenLibrary
	tst.l %d0
	jeq 1f
	move.l %d0,%a6
	jsr -60(%a6)                | Output
	move.l %d0,%d1
	jeq 0f
	lea ff(%pc),%a0
	move.l %a0,%d2
	moveq #1,%d3
	jsr -48(%a6)                | Write
0:	move.l %a6,%a1
	move.l %a5,%a6
	jsr -414(%a6)               | CloseLibrary
1:	| How much memory is there in all?
	move.l %a5,%a6
	jsr -132(%a6)               | Forbid
	moveq #0,%d2
	move.l 0x142(%a5),%a0       | MemList
2:	move.l (%a0),%d0            | the tail node has no successor
	jeq 3f
	add.l 24(%a0),%d2           | mh_Upper
	sub.l 20(%a0),%d2           | - mh_Lower
	move.l %d0,%a0
	jra 2b
3:	jsr -138(%a6)               | Permit
	cmp.l #0xC0000,%d2
	jcc 9f

	lea intname(%pc),%a1
	moveq #0,%d0
	jsr -552(%a6)
	move.l %d0,%d4
	jeq 9f
	move.l %d0,%a3              | intuition
	lea gfxname(%pc),%a1
	moveq #0,%d0
	jsr -552(%a6)
	move.l %d0,%a4              | graphics
	tst.l %d0
	jeq 8f
	| The Workbench screen.
	jsr -132(%a6)               | Forbid
	move.l 60(%a3),%d0          | FirstScreen
4:	jeq 5f
	move.l %d0,%a2
	moveq #15,%d1               | SCREENTYPE
	and.w 20(%a2),%d1
	subq.w #1,%d1               | WBENCHSCREEN
	jeq 5f
	move.l (%a2),%d0            | NextScreen
	jra 4b
5:	move.l %d0,%d2              | 0: none (a2 = the screen otherwise)
	jsr -138(%a6)               | Permit
	tst.l %d2
	jeq 7f
	cmp.b #2,189(%a2)           | BitMap.Depth
	jne 7f
	tst.l 196(%a2)              | BitMap.Planes[1]
	jeq 7f

	move.b #1,189(%a2)
	move.l %a3,%a6
	move.l %a2,%a0
	jsr -0x17a(%a6)             | MakeScreen
	jsr -0x186(%a6)             | RethinkDisplay
	move.l %a4,%a6
	jsr -270(%a6)               | WaitTOF: the old picture's last frame
	jsr -270(%a6)
	jsr -228(%a6)               | WaitBlit
	move.l 196(%a2),%a0
	clr.l 196(%a2)
	moveq #0,%d0
	move.w 184(%a2),%d0         | BytesPerRow
	lsl.w #3,%d0
	moveq #0,%d1
	move.w 186(%a2),%d1         | Rows
	jsr -498(%a6)               | FreeRaster(plane, width, height)

7:	move.l %a5,%a6
	move.l %a4,%a1
	jsr -414(%a6)               | CloseLibrary
8:	move.l %a5,%a6
	move.l %a3,%a1
	jsr -414(%a6)
9:	moveq #0,%d0
	movem.l (%sp)+,%d2-%d4/%a2-%a6
	rts
ff:	.byte 12
dosname: .asciz "dos.library"
intname: .asciz "intuition.library"
gfxname: .asciz "graphics.library"
	.even
