;
; 68030+ versions of most of the render-routines
; from a.c / a.nasm
;
; Dante/Oxyron 2003
;

;    section "dukerender",code

	XREF    _asm1,_asm2,_asm3,_asm4
	XREF    _vplce,_vince
	XREF    _palookupoffse,_bufplce
	XREF    _ylookup
	XREF    _reciptable,_globalx3,_globaly3
	XREF    _duke16live
	XREF    _w16_sethlinesizes
	XREF    _w16_setpalookupaddress
	XREF    _w16_hlineasm4
	XREF    _w16_setuprmhlineasm4
	XREF    _w16_rmhlineasm4
	XREF    _w16_setvlinebpl
	XREF    _w16_fixtransluscence
	XREF    _w16_setupvlineasm
	XREF    _w16_prevlineasm1
	XREF    _w16_vlineasm1
	XREF    _w16_vlineasm4
	XREF    _w16_setuptvlineasm
	XREF    _w16_tvlineasm1
	XREF    _w16_settransnormal
	XREF    _w16_settransreverse
	XREF    _w16_setupmvlineasm
	XREF    _w16_mvlineasm1
	XREF    _w16_mvlineasm4
	XREF    _w16_tsetupspritevline
	XREF    _w16_tspritevline
	XREF    _w16_mhline
	XREF    _w16_thline
	XREF    _w16_msethlineshift
	XREF    _w16_tsethlineshift
	XREF    _w16_setupslopevlin
	XREF    _w16_slopevlin
	XREF    _w16_setuprhlineasm4
	XREF    _w16_rhlineasm4
	;XREF    _fpuasm

	;XREF    _slope_gbuf,_slope_ginc,_slopemach_edx
	;XREF    _slopemach_ah1,_slopemach_ah2
	;XREF    _asm2_f

	;XREF    _shlookup,_sqrtable

	;XDEF    _fixchain


;-----------------------------------------------------------------------------
; sethlinesizes
;   d0 = logx
;   d1 = logy
;   d2 = bufplc
;   clobbers: d3
;-----------------------------------------------------------------------------
	XDEF    _sethlinesizes
_sethlinesizes:
	; DUKE16: divert to the C RGB565 implementation (a16.c)
	tst.l   _duke16live
	beq.s   .d16no
	jmp     _w16_sethlinesizes
.d16no

	move.l  d3,-(sp)

	neg.b   d0
	move.b  d1,machxbits_bl
	move.l  d0,d3
	and.b   #$1f,d3
	move.b  d3,machxbits_al
	moveq   #-1,d3
	sub.b   d1,d0
	move.l  d2,machxbits_ecx
	lsr.l   d0,d3
	move.l  d3,machxbits_edx

	move.l  (sp)+,d3
	rts

	even

machxbits_ecx   dc.l    0
machxbits_edx   dc.l    0
machxbits_al    dc.b    0
machxbits_bl    dc.b    0

	even

;-----------------------------------------------------------------------------
; setpalookupaddress
;-----------------------------------------------------------------------------
	XDEF    _setpalookupaddress
_setpalookupaddress:
	; DUKE16: divert to the C RGB565 implementation (a16.c)
	tst.l   _duke16live
	beq.s   .d16no
	jmp     _w16_setpalookupaddress
.d16no

	move.l  d0,pal_eax
	rts

	even

pal_eax     dc.l    0

	even

;-----------------------------------------------------------------------------
; hlineasm4
; ---------
;   d0 = cnt
;   d1 = skiploadincs (STUB!!!)
;   d2 = paloffs
;   a0 = by
;   a1 = bx
;   a2 = p
;   clobbers: d2, d3, d4, d5, d6, d7, a2, a3, a4, a5, a6
;-----------------------------------------------------------------------------
	XDEF    _hlineasm4
_hlineasm4:
	; DUKE16: divert to the C RGB565 implementation (a16.c)
	tst.l   _duke16live
	beq.s   .d16no
	jmp     _w16_hlineasm4
.d16no

	movem.l d2-d7/a2-a6,-(sp)

	move.l  pal_eax(pc),a3

	move.l  machxbits_ecx(pc),a4
	move.b  machxbits_al(pc),d5
	move.b  machxbits_bl(pc),d6
	moveq   #32,d7
	sub.b   d6,d7
	move.l  _asm1,a5
	move.l  _asm2,a6

	addq.l  #1,a2

	addq.l  #1,d0
	move.l  d0,count
	cmp.l   #3,d0
	ble.w   .writerest

	move.l  a2,d0
	and.l   #3,d0
	beq.b   .writelong
	sub.l   d0,count

.writefirst
	move.l  a1,d1
	move.l  a0,d3
	lsr.l   d5,d1
	lsr.l   d7,d3
	lsl.l   d6,d1
	or.l    d3,d1
	sub.l   a5,a1
	move.b  (a4,d1.l),d2
	sub.l   a6,a0
	move.b  (a3,d2.l),-(a2)
	subq.l  #1,d0
	bne.b   .writefirst

.writelong
	move.l  count(pc),d3
	lsr.l   #2,d3
	;move.l  d3,count2
	move.l  d3,d4
	beq.b   .writerest
	bra.b   .loop1

	cnop 0,16

.loop1
	move.l  a1,d1
	move.l  a0,d3
	lsr.l   d5,d1
	lsr.l   d7,d3
	lsl.l   d6,d1
	or.l    d3,d1
	sub.l   a5,a1
	move.b  (a4,d1.l),d2
	sub.l   a6,a0
	move.b  (a3,d2.l),d0

	move.l  a1,d1
	move.l  a0,d3
	lsr.l   d5,d1
	lsr.l   d7,d3
	lsl.l   d6,d1
	or.l    d3,d1
	ror.l   #8,d0
	move.b  (a4,d1.l),d2
	sub.l   a5,a1
	move.b  (a3,d2.l),d0
	sub.l   a6,a0

	move.l  a1,d1
	move.l  a0,d3
	lsr.l   d5,d1
	lsr.l   d7,d3
	lsl.l   d6,d1
	or.l    d3,d1
	ror.l   #8,d0
	move.b  (a4,d1.l),d2
	sub.l   a5,a1
	move.b  (a3,d2.l),d0
	sub.l   a6,a0

	move.l  a1,d1
	move.l  a0,d3
	lsr.l   d5,d1
	lsr.l   d7,d3
	lsl.l   d6,d1
	or.l    d3,d1
	ror.l   #8,d0
	move.b  (a4,d1.l),d2
	sub.l   a5,a1
	move.b  (a3,d2.l),d0
	sub.l   a6,a0

	ror.l   #8,d0

	move.l  d0,-(a2)
	;subq.l  #1,count2
	subq.l  #1,d4
	bne.b   .loop1

.writerest
	move.l  count(pc),d0
	and.l   #3,d0
	beq.b   .end
.loop2
	move.l  a1,d1
	move.l  a0,d3
	lsr.l   d5,d1
	lsr.l   d7,d3
	lsl.l   d6,d1
	or.l    d3,d1
	sub.l   a5,a1
	move.b  (a4,d1.l),d2
	sub.l   a6,a0
	move.b  (a3,d2.l),-(a2)
	subq.l  #1,d0
	bne.b   .loop2
.end
	movem.l (sp)+,a2-a6/d2-d7
	rts

	even

count:  dc.l    0
;count2: dc.l    0

	even

;-----------------------------------------------------------------------------
; hlineasm4x -- flats span fill through the AMMX TEX8 instruction
; ---------------------------------------------------------------
; TEX8 (FE30 203E B800, decoded from Tommo's TexTest and verified on this
; machine by textest/tex8probe) samples sheet[(a3>>16 & $ff)*256 +
; (a2>>16 & $ff)] into d0, zero-extended, in ~2 cycles. That one instruction
; replaces hlineasm4's entire six-instruction address dance AND the texel
; load. The sheet is the tile replicated to 256x256 so the 8-bit coordinate
; wrap stands in for Build's masking; palette shading stays per pixel, which
; is what keeps this from repeating the pre-shading working-set mistake --
; one sheet per tile, shared by every shade.
;
; Register contract is forced by TEX8 itself: a0 = sheet, a2 = v accumulator,
; a3 = u accumulator, d0 = result. Everything else mirrors hlineasm4,
; including drawing right-to-left with -(a1) and stepping by subtraction.
;
;   d0 = cnt (pixels-1, same contract as hlineasm4)
;   d1 = u accumulator, 8.16 (Build bx  >> (16-log2w))
;   d2 = v accumulator, 8.16 (Build by  >> (16-log2h))
;   d3 = u step, 8.16        (Build asm1 >> (16-log2w), subtracted)
;   d4 = v step, 8.16        (Build asm2 >> (16-log2h), subtracted)
;   d5 = shade table pointer (palookup base + shade<<8)
;   a0 = sheet
;   a1 = p (rightmost pixel, exclusive after +1 like hlineasm4)
;   clobbers: d0-d7, a2, a3, a4
;-----------------------------------------------------------------------------
	XDEF    _hlineasm4x
_hlineasm4x:
	movem.l d2-d7/a2-a4,-(sp)

	move.l  d1,a3               ; u -> TEX8's row selector
	move.l  d2,a2               ; v -> TEX8's column selector
	move.l  d5,a4               ; shade table
	moveq   #0,d2               ; pixel accumulator
	; TEX writes ONLY the low byte of its destination and leaves the upper
	; bytes untouched (regprobe: d0=DEAD -> DE07). Every (table,d0.l) index
	; therefore needs d0's upper bytes clean BEFORE the loop; nothing inside
	; the loop dirties them again.

	addq.l  #1,a1

	addq.l  #1,d0
	move.l  d0,txcount
	cmp.l   #3,d0
	ble.b   .txshort

	; d7 counts the misaligned leading pixels; d0 belongs to TEX8 -- and it
	; still holds the COUNT here, so for spans wider than 255 pixels bit 8
	; is set and every palette index would land one whole shade table over.
	; That was live in the game: the widest flat spans drew one shade off.
	moveq   #0,d0
	move.l  a1,d7
	and.l   #3,d7
	beq.b   .txwritelong
	sub.l   d7,txcount

.txwritefirst
	tex.b   a0,a3,a2,#0,d0      ; d0 = texel
	sub.l   d3,a3
	sub.l   d4,a2
	move.b  (a4,d0.l),-(a1)
	subq.l  #1,d7
	bne.b   .txwritefirst

.txwritelong
	move.l  txcount(pc),d6
	lsr.l   #2,d6
	beq.b   .txwriterest
	bra.b   .txloop1

	cnop 0,16

.txloop1
	tex.b   a0,a3,a2,#0,d0
	sub.l   d3,a3
	sub.l   d4,a2
	move.b  (a4,d0.l),d2

	tex.b   a0,a3,a2,#0,d0
	sub.l   d3,a3
	ror.l   #8,d2
	sub.l   d4,a2
	move.b  (a4,d0.l),d2

	tex.b   a0,a3,a2,#0,d0
	sub.l   d3,a3
	ror.l   #8,d2
	sub.l   d4,a2
	move.b  (a4,d0.l),d2

	tex.b   a0,a3,a2,#0,d0
	sub.l   d3,a3
	ror.l   #8,d2
	sub.l   d4,a2
	move.b  (a4,d0.l),d2

	ror.l   #8,d2

	move.l  d2,-(a1)
	subq.l  #1,d6
	bne.b   .txloop1

.txshort
	moveq   #0,d0               ; same count-in-d0 hazard on the short path
.txwriterest
	move.l  txcount(pc),d6
	and.l   #3,d6
	beq.b   .txend
.txloop2
	tex.b   a0,a3,a2,#0,d0
	sub.l   d3,a3
	sub.l   d4,a2
	move.b  (a4,d0.l),-(a1)
	subq.l  #1,d6
	bne.b   .txloop2
.txend
	movem.l (sp)+,a2-a4/d2-d7
	rts

	even

;-----------------------------------------------------------------------------
; vlineasm1x -- one wall column through TEX8
; ------------------------------------------
; The wall-column counterpart of hlineasm4x: u is constant down a column, so
; only v steps. TEX8 pins a0/a2/a3/d0; the shade table is per column, the
; write strides one screen line per pixel. Unrolled twice so the loop tax is
; halved; the odd pixel is drawn first.
;
;   d0 = pixel count (>= 1)
;   d1 = v accumulator, 8.16  (vplce >> (globalshiftval-16))
;   d2 = v step, 8.16         (vince >> (globalshiftval-16), added)
;   d3 = u, 8.16              (texture column << 16)
;   d4 = shade table pointer
;   d5 = bytes per line
;   a0 = sheet
;   a1 = dest (top pixel)
;   clobbers: d0-d7, a2, a3, a4
;-----------------------------------------------------------------------------
	XDEF    _vlineasm1x
_vlineasm1x:
	movem.l d2-d5/a2-a4,-(sp)

	move.l  d1,a2               ; v
	move.l  d3,a3               ; u, fixed
	move.l  d4,a4               ; shade table

	move.l  d0,d1
	lsr.l   #1,d1               ; pair count
	and.l   #1,d0
	beq.b   .vxodd0
	; TEX only writes the low byte of d0; clear the rest once so the
	; (a4,d0.l) palette index stays clean for the whole column.
	moveq   #0,d0
	tex.b   a0,a3,a2,#0,d0
	add.l   d2,a2
	move.b  (a4,d0.l),(a1)
	adda.l  d5,a1

	bra.b   .vxpairs
.vxodd0
	moveq   #0,d0
.vxpairs
	tst.l   d1
	beq.b   .vxend

	cnop 0,16
.vxloop
	tex.b   a0,a3,a2,#0,d0
	add.l   d2,a2
	move.b  (a4,d0.l),(a1)
	adda.l  d5,a1

	tex.b   a0,a3,a2,#0,d0
	add.l   d2,a2
	move.b  (a4,d0.l),(a1)
	adda.l  d5,a1

	subq.l  #1,d1
	bne.b   .vxloop
.vxend
	movem.l (sp)+,a2-a4/d2-d5
	rts

	even

;-----------------------------------------------------------------------------
; mvlineasm1x -- one MASKED wall column through TEX8
; --------------------------------------------------
; vlineasm1x plus the transparency rule: texel 255 is not written. Same
; register contract.
;-----------------------------------------------------------------------------
	XDEF    _mvlineasm1x
_mvlineasm1x:
	movem.l d2-d6/a2-a4,-(sp)

	move.l  d1,a2               ; v
	move.l  d3,a3               ; u, fixed
	move.l  d4,a4               ; shade table
	move.l  d0,d6               ; count
	moveq   #-1,d1              ; 255 in the low byte for the skip compare
	moveq   #0,d0               ; TEX writes only d0's low byte; keep the rest clean

	cnop 0,16
.mvxloop
	tex.b   a0,a3,a2,#0,d0
	add.l   d2,a2
	cmp.b   d1,d0
	beq.b   .mvxskip
	move.b  (a4,d0.l),(a1)
.mvxskip
	adda.l  d5,a1
	subq.l  #1,d6
	bne.b   .mvxloop

	movem.l (sp)+,a2-a4/d2-d6
	rts

	even

;-----------------------------------------------------------------------------
; vlineasm2x -- TWO adjacent wall columns through TEX8, interleaved
; ----------------------------------------------------------------
; The single-column loop is one serial dependency chain: tex -> palette ->
; store. Two adjacent columns give the 080's second pipe an independent chain
; to chew on, and the two shaded bytes combine into ONE word store per line --
; half the write transactions. Requires both columns to share a shade table,
; which wallscan's own shared-palette history says is the common case.
;
; Inputs through the globals the classic four-wide code already uses:
;   vplce[0]/vplce[1]      v accumulators, 8.16
;   vince[0]/vince[1]      v steps, 8.16
;   bufplce[0]/bufplce[1]  u, 8.16 (texture column << 16)
;   palookupoffse[0]       the shared shade table
; and by register:
;   d0 = line count (>= 1)
;   d1 = bytes per line
;   a0 = sheet
;   a1 = dest, LEFT pixel of the pair
; The left pixel lands in the word's high byte -- big-endian puts it at the
; lower address, which is the left screen pixel.
;-----------------------------------------------------------------------------
	XDEF    _vlineasm2x
_vlineasm2x:
	movem.l d2-d7/a2-a6,-(sp)

	move.l  d1,d5
	move.l  d0,d6

	lea     _vince,a2
	move.l  (a2),d2
	move.l  4(a2),d3
	lea     _bufplce,a3
	move.l  4(a3),a5
	move.l  (a3),a3
	lea     _palookupoffse,a6
	move.l  (a6),a6
	lea     _vplce,a4
	move.l  (a4),a2
	move.l  4(a4),a4

	; TEX writes only the destination's low byte; d1 held the 320-byte line
	; stride, whose second byte survived into every (a6,d1.l) palette index
	; and shifted chain B one shade row off. Clear both once.
	moveq   #0,d0
	moveq   #0,d1

	; Two lines per iteration: halves the loop tax and gives the scheduler
	; four independent TEX chains in flight instead of two. The odd line, if
	; any, is drawn first.
	move.l  d6,d7
	lsr.l   #1,d7               ; line-pair count
	and.l   #1,d6
	beq.b   .px2pairs

	tex.b   a0,a3,a2,#0,d0
	tex.b   a0,a5,a4,#0,d1
	add.l   d2,a2
	add.l   d3,a4
	move.b  (a6,d0.l),d4
	lsl.w   #8,d4
	move.b  (a6,d1.l),d4
	move.w  d4,(a1)
	adda.l  d5,a1

.px2pairs
	tst.l   d7
	beq.b   .px2end

	cnop 0,16
.px2loop
	tex.b   a0,a3,a2,#0,d0
	tex.b   a0,a5,a4,#0,d1
	add.l   d2,a2
	add.l   d3,a4
	move.b  (a6,d0.l),d4
	lsl.w   #8,d4
	move.b  (a6,d1.l),d4
	move.w  d4,(a1)
	adda.l  d5,a1

	tex.b   a0,a3,a2,#0,d0
	tex.b   a0,a5,a4,#0,d1
	add.l   d2,a2
	add.l   d3,a4
	move.b  (a6,d0.l),d4
	lsl.w   #8,d4
	move.b  (a6,d1.l),d4
	move.w  d4,(a1)
	adda.l  d5,a1

	subq.l  #1,d7
	bne.b   .px2loop
.px2end
	movem.l (sp)+,a2-a6/d2-d7
	rts

	even

	even

txcount:  dc.l    0

	even

	even

;-----------------------------------------------------------------------------
; setuprhlineasm4
; setupqrhlineasm4
;-----------------------------------------------------------------------------
	XDEF    _setuprhlineasm4
	XDEF    _setupqrhlineasm4
_setuprhlineasm4:
_setupqrhlineasm4:
	; DUKE16: divert to the C RGB565 implementation (a16.c)
	tst.l   _duke16live
	beq.s   .d16no
	jmp     _w16_setuprhlineasm4
.d16no

	movem.l d0-d4,rmach_eax
	rts

	even

rmach_eax   dc.l    0
rmach_ebx   dc.l    0
rmach_ecx   dc.l    0
rmach_edx   dc.l    0
rmach_esi   dc.l    0

	even

;-----------------------------------------------------------------------------
; rhlineasm4
; qrhlineasm4
; -----------
;   d0 = i1
;   d1 = i2
;   d2 = i3
;   d3 = i4
;   d4 = i5
;   d5 = i6
;   clobbers: d2, d3, d4, d5, d6, d7, a2, a3, a4
;-----------------------------------------------------------------------------
	XDEF    _rhlineasm4
	XDEF    _qrhlineasm4
_rhlineasm4:
_qrhlineasm4:
	; DUKE16: divert to the C RGB565 implementation (a16.c)
	tst.l   _duke16live
	beq.s   .d16no
	jmp     _w16_rhlineasm4
.d16no

	movem.l d2-d7/a2-a4,-(sp)

	tst.l   d0
	ble.b   .end

	move.l  rmach_edx(pc),a2

	move.l  d5,a1

	sub.l   a0,a0
	move.l  rmach_eax(pc),a3
	move.l  rmach_ebx(pc),a4
	move.l  rmach_ecx(pc),d7
	move.l  rmach_esi(pc),d6

	bra.b   .loop

	cnop 0,16
.loop
	move.b  (a0,d1.l),d2
	sub.l   a3,d3
	subx.l  d5,d5
	sub.l   a4,d4
	subx.l  d7,d1
	and.l   d6,d5
	move.b  (a2,d2.l),-(a1)
	sub.l   d5,a0
	subq.l  #1,d0
	bne.b   .loop

.end
	movem.l (sp)+,a2-a4/d2-d7
	rts

	even

;-----------------------------------------------------------------------------
; setuprmhlineasm4
;-----------------------------------------------------------------------------
	XDEF    _setuprmhlineasm4
_setuprmhlineasm4:
	; DUKE16: divert to the C RGB565 implementation (a16.c)
	tst.l   _duke16live
	beq.s   .d16no
	jmp     _w16_setuprmhlineasm4
.d16no

	movem.l d0-d4,rmmach_eax
	rts

	even

rmmach_eax  dc.l    0
rmmach_ebx  dc.l    0
rmmach_ecx  dc.l    0
rmmach_edx  dc.l    0
rmmach_esi  dc.l    0

	even

;-----------------------------------------------------------------------------
; rmhlineasm4
; -----------
;   d0 = i1
;   d1 = i2
;   d2 = i3
;   d3 = i4
;   d4 = i5
;   d5 = i6
;   clobbers: d2, d3, d4, d5, d6, d7, a2, a3, a4
;-----------------------------------------------------------------------------
	XDEF    _rmhlineasm4
_rmhlineasm4:
	; DUKE16: divert to the C RGB565 implementation (a16.c)
	tst.l   _duke16live
	beq.s   .d16no
	jmp     _w16_rmhlineasm4
.d16no

	movem.l d2-d7/a2-a4,-(sp)

	tst.l   d0
	ble.b   .end

	move.l  rmmach_edx(pc),a2

	move.l  d5,a1
	subq.l  #1,a1

	sub.l   a0,a0
	move.l  rmmach_eax(pc),a3
	move.l  rmmach_ebx(pc),a4
	move.l  rmmach_ecx(pc),d7
	move.l  rmmach_esi(pc),d6

	bra.b   .loop

	cnop 0,16
.loop
	move.b  (a0,d1.l),d2
	sub.l   a3,d3
	subx.l  d5,d5
	sub.l   a4,d4
	subx.l  d7,d1
	and.l   d6,d5
	cmp.b   #$ff,d2
	beq.b   .j1
	move.b  (a2,d2.l),(a1)
.j1
	sub.l   d5,a0
	subq.l  #1,a1
	subq.l  #1,d0
	bne.b   .loop

.end
	movem.l (sp)+,a2-a4/d2-d7
	rts

	even


;-----------------------------------------------------------------------------
; setvlinebpl
;-----------------------------------------------------------------------------
	XDEF    _setvlinebpl
_setvlinebpl
	; DUKE16: divert to the C RGB565 implementation (a16.c)
	tst.l   _duke16live
	beq.s   .d16no
	jmp     _w16_setvlinebpl
.d16no

	move.l  d0,_fixchain
	rts

	even

_fixchain:   dc.l    0

	even

;-----------------------------------------------------------------------------
; fixtransluscence
;-----------------------------------------------------------------------------
	XDEF    _fixtransluscence
_fixtransluscence
	; DUKE16: divert to the C RGB565 implementation (a16.c)
	tst.l   _duke16live
	beq.s   .d16no
	jmp     _w16_fixtransluscence
.d16no

	move.l  d0,tmach
	rts

	even

tmach:  dc.l    0

	even

;-----------------------------------------------------------------------------
; setupvlineasm
;-----------------------------------------------------------------------------
	XDEF    _setupvlineasm
_setupvlineasm
	; DUKE16: divert to the C RGB565 implementation (a16.c)
	tst.l   _duke16live
	beq.s   .d16no
	jmp     _w16_setupvlineasm
.d16no

	move.b  d0,d1
	and.l   #$1f,d1
	move.l  d1,mach3_al
	rts

	even

mach3_al:   dc.l    0

	even

;-----------------------------------------------------------------------------
; prevlineasm1
; ------------
;   d0 = i1
;   a0 = i2
;   d1 = i3
;   d2 = i4
;   a1 = i5
;   a2 = i6
;   clobbers: d2, d3, a2 + INT_vlineasm1 d4, d5, d6
;-----------------------------------------------------------------------------
	XDEF    _prevlineasm1
_prevlineasm1:
	; DUKE16: divert to the C RGB565 implementation (a16.c)
	tst.l   _duke16live
	beq.s   .d16no
	jmp     _w16_prevlineasm1
.d16no

	;movem.l d2-d3/a2,-(sp)
	movem.l d2-d6/a2,-(sp)

	tst.l   d1
	bne.b   INT_vlineasm1

	move.l  mach3_al(pc),d3
	add.l   d2,d0
	lsr.l   d3,d2
	move.b  (a1,d2.l),d2
	move.b  (a0,d2.l),(a2)
.end
	;movem.l (sp)+,a2/d2-d3
	movem.l (sp)+,a2/d2-d6
	rts

	even

;-----------------------------------------------------------------------------
; vlineasm1
; ---------
;   d0 = vince
;   a0 = palookupoffse
;   d1 = i3
;   d2 = vplce
;   a1 = bufplce
;   a2 = i6
;   clobbers: d2, d3, d4, d5, d6, a2
;-----------------------------------------------------------------------------
	XDEF    _vlineasm1
_vlineasm1:
	; DUKE16: divert to the C RGB565 implementation (a16.c)
	tst.l   _duke16live
	beq.s   .d16no
	jmp     _w16_vlineasm1
.d16no

	movem.l d2-d6/a2,-(sp)
INT_vlineasm1:
	move.l  mach3_al(pc),d3
	moveq   #0,d5
	move.l  _fixchain(pc),d6
	addq.l  #1,d1
	beq.b   .end

	bra.b   .loop

	cnop 0,16
.loop
	move.l  d2,d4
	lsr.l   d3,d4
	move.b  (a1,d4.l),d5
	add.l   d0,d2
	move.b  (a0,d5.l),(a2)
	subq.l  #1,d1
	add.l   d6,a2
	bne.b   .loop
.end
	move.l  d2,d0
	movem.l (sp)+,a2/d2-d6
	rts

	even

;-----------------------------------------------------------------------------
; vlineasm4
; ---------
;   d0 = i1
;   d1 = i2
;   clobbers: d2, d3, d4, d5, d6, d7, a2, a3, a4, a5, a6
;-----------------------------------------------------------------------------
	XDEF    _vlineasm4
_vlineasm4:
	; DUKE16: divert to the C RGB565 implementation (a16.c)
	tst.l   _duke16live
	beq.s   .d16no
	jmp     _w16_vlineasm4
.d16no

	movem.l d2-d7/a2-a6,-(sp)

	lea     _ylookup,a0
	move.l  (a0,d0.l*4),d0

	move.l  d0,a0
	add.l   d1,a0

	neg.l   d0

	lea     _bufplce,a1
	lea     _palookupoffse,a2

	lea     _vince,a4
	move.l  (a4),d3
	move.l  4(a4),d4
	move.l  8(a4),d5
	move.l  12(a4),d6

	lea     _vplce,a3
	move.l  12(a3),a6
	move.l  8(a3),a5
	move.l  4(a3),a4
	move.l  (a3),a3

	move.l  mach3_al(pc),d7

; The four lanes almost always share one palookup pointer: wallscan() copies
; palookupoffse[0] into 1 and 2 whenever 0 and 3 agree, which is the case for
; any run of wall columns at the same shade. When they do agree, the palette
; can sit in a2 for the whole loop instead of being re-fetched through
; memory-indirect addressing on every single pixel.
;
;   ([a2],d1.w)  = read the pointer from palookupoffse[], then read the colour
;   (a2,d1.w)    = read the colour
;
; That is 3 memory accesses per pixel instead of 4. Same instruction count, no
; extra code in the loop body, and it needs nothing beyond a plain 68020.
	move.l  (a2),d1
	cmp.l   4(a2),d1
	bne.b   .mixedpal
	cmp.l   8(a2),d1
	bne.b   .mixedpal
	cmp.l   12(a2),d1
	bne.b   .mixedpal

	move.l  d1,a2               ; a2 = the shared palookup pointer itself
	move.l  a3,d1
	lsr.l   d7,d1
	bra.b   .sloop

.mixedpal
	move.l  a3,d1
	lsr.l   d7,d1
	bra.b   .loop

	cnop 0,16
.sloop
	move.b  ([a1],d1.w),d1
	add.l   d3,a3
	move.b  (a2,d1.w),d2
	move.l  a4,d1
	lsl.l   #8,d2

	lsr.l   d7,d1
	move.b  ([4,a1],d1.w),d1
	add.l   d4,a4
	move.b  (a2,d1.w),d2
	move.l  a5,d1
	lsl.l   #8,d2

	lsr.l   d7,d1
	move.b  ([8,a1],d1.w),d1
	add.l   d5,a5
	move.b  (a2,d1.w),d2
	move.l  a6,d1
	lsl.l   #8,d2

	lsr.l   d7,d1
	move.b  ([12,a1],d1.w),d1
	add.l   d6,a6
	move.b  (a2,d1.w),d2
	move.l  a3,d1

	move.l  d2,(a0,d0.l)
	lsr.l   d7,d1

	add.l   _fixchain(pc),d0
	bcc.b   .sloop
	bra.b   .end

	cnop 0,16
.loop
	move.b  ([a1],d1.w),d1
	add.l   d3,a3
	move.b  ([a2],d1.w),d2
	move.l  a4,d1
	lsl.l   #8,d2

	lsr.l   d7,d1
	move.b  ([4,a1],d1.w),d1
	add.l   d4,a4
	move.b  ([4,a2],d1.w),d2
	move.l  a5,d1
	lsl.l   #8,d2

	lsr.l   d7,d1
	move.b  ([8,a1],d1.w),d1
	add.l   d5,a5
	move.b  ([8,a2],d1.w),d2
	move.l  a6,d1
	lsl.l   #8,d2

	lsr.l   d7,d1
	move.b  ([12,a1],d1.w),d1
	add.l   d6,a6
	move.b  ([12,a2],d1.w),d2
	move.l  a3,d1

	move.l  d2,(a0,d0.l)
	lsr.l   d7,d1

	add.l   _fixchain(pc),d0
	bcc.b   .loop
.end
	lea     _vplce,a2
	move.l  a3,(a2)
	move.l  a4,4(a2)
	move.l  a5,8(a2)
	move.l  a6,12(a2)

	movem.l (sp)+,a2-a6/d2-d7
	rts

	even

;-----------------------------------------------------------------------------
; setuptvlineasm
;-----------------------------------------------------------------------------
	XDEF    _setuptvlineasm
_setuptvlineasm:
	; DUKE16: divert to the C RGB565 implementation (a16.c)
	tst.l   _duke16live
	beq.s   .d16no
	jmp     _w16_setuptvlineasm
.d16no

	move.l  d0,transmach3_al
	rts

	even

transmach3_al:  dc.l    0

	even

;-----------------------------------------------------------------------------
; tvlineasm1
; ----------
;   d0 = i1
;   a0 = i2
;   d1 = i3
;   d2 = i4
;   a1 = i5
;   a2 = i6
;   clobbers: d2, d3, d4, d5, d7, a2, a3
;-----------------------------------------------------------------------------
	XDEF    _tvlineasm1
_tvlineasm1:
	; DUKE16: divert to the C RGB565 implementation (a16.c)
	tst.l   _duke16live
	beq.s   .d16no
	jmp     _w16_tvlineasm1
.d16no

	movem.l d2-d7/a2-a3,-(sp)

	move.l  tmach(pc),a3
	;moveq   #0,d7
	move.l  transmach3_al(pc),d7
	moveq   #0,d4
	moveq   #0,d5
	tst.b   transrev(pc)
	bne.w   tvlineasm1_rev
.loop
	move.l  d2,d3
	lsr.l   d7,d3
	move.b  (a1,d3.w),d4
	cmp.b   #255,d4
	beq.b   .l2

	    move.b  (a2),d5
	    lsl.w   #8,d5
	    move.b  (a0,d4.w),d5
	    move.b  (a3,d5.l),(a2)
.l2
	add.l   d0,d2
	add.l   _fixchain(pc),a2
	subq.l  #1,d1
	bpl.b   .loop

	move.l  d2,d0
	movem.l (sp)+,a2-a3/d2-d7
	rts

	even

tvlineasm1_rev:
.loop
	move.l  d2,d3
	lsr.l   d7,d3
	move.b  (a1,d3.w),d4
	cmp.b   #255,d4
	beq.b   .l2

	    move.b  (a0,d4.w),d5
	    lsl.w   #8,d5
	    move.b  (a2),d5
	    move.b  (a3,d5.l),(a2)
.l2
	add.l   d0,d2
	add.l   _fixchain(pc),a2
	subq.l  #1,d1
	bpl.b   .loop

	move.l  d2,d0
	movem.l (sp)+,a2-a3/d2-d7
	rts

	even

transrev:   dc.b    0

	even

;-----------------------------------------------------------------------------
; setuptvlineasm2
;-----------------------------------------------------------------------------
	XDEF    _setuptvlineasm2
_setuptvlineasm2:
	and.l   #$1f,d0
	move.l  d0,tran2shr
	move.l  d1,tran2pal_ebx
	move.l  d2,tran2pal_ecx
	rts

	even
tran2pal_ebx:   dc.l    0
tran2pal_ecx:   dc.l    0
tran2shr:       dc.l    0
	even

;-----------------------------------------------------------------------------
; tvlineasm2
; ----------
;   d0 = ebp
;   d1 = tran2inca
;   a0 = tran2bufa
;   a1 = tran2bufb
;   a2 = i5
;   d2 = i6
;   clobbers: d2, d3, d4, d5, d6, d7, a2, a3, a4, a5, a6
;-----------------------------------------------------------------------------
	XDEF    _tvlineasm2
_tvlineasm2:
	movem.l d2-d7/a2-a6,-(sp)

	move.l  d1,tran2inca
	move.l  _asm1,tran2incb

	move.l  tran2shr(pc),d7
	move.l  tran2pal_ebx(pc),a3
	move.l  tran2pal_ecx(pc),a4
	move.l  _asm2,a5
	move.l  tmach(pc),a6

	moveq   #0,d4
	moveq   #0,d5
	moveq   #0,d6

	sub.l   a5,d2

	tst.b   transrev(pc)
	bne.w   tvlineasm2_rev
.loop
	move.l  a2,d1
	lsr.l   d7,d1       ;d2 => i1=i5>>tran2shr
	move.l  d0,d3
	lsr.l   d7,d3       ;d3 => i2=ebp>>tran2shr

	add.l   tran2inca(pc),a2    ;a3 => i5+=tran2inca
	add.l   tran2incb(pc),d0    ;d0 => ebp+=tran2incb

	move.b  (a0,d1.w),d4 ;d4=i3
	move.b  (a1,d3.w),d5 ;d5=i4

	cmp.b   #255,d4
	bne.b   .skip
	    cmp.b   #255,d5
	    beq.b   .skip3

		move.b  1(a5,d2.l),d6
		lsl.w   #8,d6
		move.b  (a4,d5.w),d6
		move.b  (a6,d6.l),1(a5,d2.l)
		bra.b   .skip3
.skip
	cmp.b   #255,d5
	bne.b   .skip2

	    move.b  (a5,d2.l),d6
	    lsl.w   #8,d6
	    move.b  (a3,d4.w),d6
	    move.b  (a6,d6.l),(a5,d2.l)
	    bra.b   .skip3
.skip2
	move.b  (a5,d2.l),d6
	lsl.w   #8,d6
	move.b  (a3,d4.w),d6
	move.b  (a6,d6.l),d1

	move.b  1(a5,d2.l),d6
	lsl.w   #8,d1
	lsl.w   #8,d6
	move.b  (a4,d5.w),d6
	move.b  (a6,d6.l),d1

	move.w  d1,(a5,d2.l)
.skip3
	add.l   _fixchain(pc),d2
	bcc.b   .loop

	move.l  a2,_asm1
	move.l  d0,_asm2

	movem.l (sp)+,a2-a6/d2-d7
	rts

	even

tvlineasm2_rev:
.loop
	move.l  a2,d1
	lsr.l   d7,d1       ;d2 => i1=i5>>tran2shr
	move.l  d0,d3
	lsr.l   d7,d3       ;d3 => i2=ebp>>tran2shr

	add.l   tran2inca(pc),a2    ;a3 => i5+=tran2inca
	add.l   tran2incb(pc),d0    ;d0 => ebp+=tran2incb

	move.b  (a0,d1.w),d4 ;d4=i3
	move.b  (a1,d3.w),d5 ;d5=i4

	cmp.b   #255,d4
	bne.b   .skip
	    cmp.b   #255,d5
	    beq.b   .skip3

		move.b  (a4,d5.w),d6
		lsl.w   #8,d6
		move.b  1(a5,d2.l),d6
		move.b  (a6,d6.l),1(a5,d2.l)
		bra.b   .skip3
.skip
	cmp.b   #255,d5
	bne.b   .skip2

	    move.b  (a3,d4.w),d6
	    lsl.w   #8,d6
	    move.b  (a5,d2.l),d6
	    move.b  (a6,d6.l),(a5,d2.l)
	    bra.b   .skip3
.skip2
	move.b  (a3,d4.w),d6
	lsl.w   #8,d6
	move.b  (a5,d2.l),d6
	move.b  (a6,d6.l),d1

	move.b  (a4,d5.w),d6
	lsl.w   #8,d1
	lsl.w   #8,d6
	move.b  1(a5,d2.l),d6
	move.b  (a6,d6.l),d1

	move.w  d1,(a5,d2.l)
.skip3
	add.l   _fixchain(pc),d2
	bcc.b   .loop

	move.l  a2,_asm1
	move.l  d0,_asm2

	movem.l (sp)+,a2-a6/d2-d7
	rts

	even

tran2inca:  dc.l    0
tran2incb:  dc.l    0

	even

;-----------------------------------------------------------------------------
; settransnormal
;-----------------------------------------------------------------------------
	XDEF    _settransnormal
_settransnormal:
	; DUKE16: divert to the C RGB565 implementation (a16.c)
	tst.l   _duke16live
	beq.s   .d16no
	jmp     _w16_settransnormal
.d16no

	clr.b   transrev
	rts

	even

;-----------------------------------------------------------------------------
; settransreverse
;-----------------------------------------------------------------------------
	XDEF    _settransreverse
_settransreverse
	; DUKE16: divert to the C RGB565 implementation (a16.c)
	tst.l   _duke16live
	beq.s   .d16no
	jmp     _w16_settransreverse
.d16no

	move.b  #1,transrev
	rts

	even

;-----------------------------------------------------------------------------
; setupmvlineasm
;-----------------------------------------------------------------------------
	XDEF    _setupmvlineasm
_setupmvlineasm
	; DUKE16: divert to the C RGB565 implementation (a16.c)
	tst.l   _duke16live
	beq.s   .d16no
	jmp     _w16_setupmvlineasm
.d16no

	move.l  d0,machmv
	rts

	even

machmv:     dc.l    0

	even

;-----------------------------------------------------------------------------
; mvlineasm1
; ----------
;   d0=vince
;   a0=palookupoffse
;   d1=cnt
;   d2=vplce
;   a1=bufplce
;   a2=p
;   clobbers: d2, d3, d4, d6, d7, a2
;-----------------------------------------------------------------------------
	XDEF    _mvlineasm1
_mvlineasm1:
	; DUKE16: divert to the C RGB565 implementation (a16.c)
	tst.l   _duke16live
	beq.s   .d16no
	jmp     _w16_mvlineasm1
.d16no

	movem.l d2-d7/a2,-(sp)

	moveq   #0,d4
	move.l  _fixchain(pc),d6
	move.l  machmv(pc),d7
.loop
	move.l  d2,d3
	lsr.l   d7,d3
	move.b  (a1,d3.w),d4
	cmp.b   #255,d4
	beq.b   .skip
	move.b  (a0,d4.w),(a2)
.skip
	add.l   d0,d2
	add.l   d6,a2
	subq.l  #1,d1
	bpl.b   .loop

	move.l  d2,d0
	movem.l (sp)+,a2/d2-d7
	rts

	even

;-----------------------------------------------------------------------------
; mvlineasm4
; ----------
;   d0=i1
;   d1=p
;   clobbers: d2, d3, d4, d5, d6, d7, a2, a3, a4, a5, a6
;-----------------------------------------------------------------------------
	XDEF    _mvlineasm4
_mvlineasm4:
	; DUKE16: divert to the C RGB565 implementation (a16.c)
	tst.l   _duke16live
	beq.s   .d16no
	jmp     _w16_mvlineasm4
.d16no

	movem.l d2-d7/a2-a6,-(sp)

	lea     _ylookup,a0
	move.l  (a0,d0.l*4),d0

	move.l  d0,a0
	add.l   d1,a0

	neg.l   d0

	lea     _bufplce,a1
	lea     _palookupoffse,a2

	lea     _vince,a4
	move.l  (a4),d3           ; d3 = vince[0]
	move.l  4(a4),d4          ; d4 = vince[1]
	move.l  8(a4),d5          ; d5 = vince[2]
	move.l  12(a4),d6         ; d6 = vince[3]

	lea     _vplce,a3
	move.l  12(a3),a6         ; a6 = vplce[3]
	move.l  8(a3),a5          ; a5 = vplce[2]
	move.l  4(a3),a4          ; a4 = vplce[1]
	move.l  (a3),a3           ; a3 = vplce[0]

	move.l  machmv(pc),d7

; Same shared-palette specialisation as in vlineasm4: when all four lanes use
; the same palookup pointer, keep it in a2 and address the palette directly
; instead of going through memory-indirect addressing on every pixel.
; 3 memory accesses per drawn pixel instead of 4.
	move.l  (a2),d1
	cmp.l   4(a2),d1
	bne.w   .mixedpal
	cmp.l   8(a2),d1
	bne.w   .mixedpal
	cmp.l   12(a2),d1
	bne.w   .mixedpal

	move.l  d1,a2            ; a2 = the shared palookup pointer itself
	move.l  a3,d1
	lsr.l   d7,d1
	bra.w   .sloop

.mixedpal
	move.l  a3,d1            ; d1 = vplce[0]
	lsr.l   d7,d1            ; d1 = vplce[0] >> machmv
	bra.w   .loop

	cnop 0,16
.sloop
	move.b  ([a1],d1.w),d1
	add.l   d3,a3
	cmp.b   #255,d1
	beq.b   .s1a
	move.b  (a2,d1.w),d2
	move.b  d2,(a0,d0.l)
.s1a
	move.l  a4,d1
	lsr.l   d7,d1
	move.b  ([4,a1],d1.w),d1
	add.l   d4,a4
	cmp.b   #255,d1
	beq.b   .s2a
	move.b  (a2,d1.w),d2
	move.b  d2,1(a0,d0.l)
.s2a
	move.l  a5,d1
	lsr.l   d7,d1
	move.b  ([8,a1],d1.w),d1
	add.l   d5,a5
	cmp.b   #255,d1
	beq.b   .s3a
	move.b  (a2,d1.w),d2
	move.b  d2,2(a0,d0.l)
.s3a
	move.l  a6,d1
	lsr.l   d7,d1
	move.b  ([12,a1],d1.w),d1
	add.l   d6,a6
	cmp.b   #255,d1
	beq.b   .s4a
	move.b  (a2,d1.w),d2
	move.b  d2,3(a0,d0.l)
.s4a
	move.l  a3,d1
	lsr.l   d7,d1
	add.l   _fixchain(pc),d0
	bcc.w   .sloop
	bra.w   .end

	cnop 0,16
.loop
	move.b  ([a1],d1.w),d1   ; bufplce[0][vplce[0] >> machmv]
	add.l   d3,a3            ; vplce[0] += vince[0]
	cmp.b   #255,d1
	beq.b   .l1a
	move.b  ([a2],d1.w),d2   ; d2 = palookupoffse[d1]
	move.b  d2,(a0,d0.l)     ; *p = d2
.l1a
	move.l  a4,d1            ; d1 = vplce[1]
	;cmp.b   #255,d2
	;beq.b   .l1
	;move.b  d2,(a0,d0.l)
;.l1
	lsr.l   d7,d1
	move.b  ([4,a1],d1.w),d1
	add.l   d4,a4
	cmp.b   #255,d1
	beq.b   .l2a
	move.b  ([4,a2],d1.w),d2
	move.b  d2,1(a0,d0.l)
.l2a
	move.l  a5,d1
	;cmp.b   #255,d2
	;beq.b   .l2
	;move.b  d2,1(a0,d0.l)
;.l2
	lsr.l   d7,d1
	move.b  ([8,a1],d1.w),d1
	add.l   d5,a5
	cmp.b   #255,d1
	beq.b   .l3a
	move.b  ([8,a2],d1.w),d2
	move.b  d2,2(a0,d0.l)
.l3a
	move.l  a6,d1
	;cmp.b   #255,d2
	;beq.b   .l3
	;move.b  d2,2(a0,d0.l)
;.l3
	lsr.l   d7,d1
	move.b  ([12,a1],d1.w),d1
	add.l   d6,a6
	cmp.b   #255,d1
	beq.b   .l4a
	move.b  ([12,a2],d1.w),d2
	move.b  d2,3(a0,d0.l)
.l4a
	move.l  a3,d1
	;cmp.b   #255,d2
	;beq.b   .l4
	;move.b  d2,3(a0,d0.l)
;.l4
	lsr.l   d7,d1
	add.l   _fixchain(pc),d0
	bcc.b   .loop
.end
	lea     _vplce,a2
	move.l  a3,(a2)
	move.l  a4,4(a2)
	move.l  a5,8(a2)
	move.l  a6,12(a2)

	movem.l (sp)+,a2-a6/d2-d7
	rts

	even

;-----------------------------------------------------------------------------
; tsetupspritevline
; ----------
;   d0=paloffs
;   d1=xinc???
;   d2=yinc???
;   d3=ysiz
;   d4=byinc
;   d5=unused
;   clobbers: d4, d6, d7
;-----------------------------------------------------------------------------
	XDEF    _tsetupspritevline
_tsetupspritevline:
	; DUKE16: divert to the C RGB565 implementation (a16.c)
	tst.l   _duke16live
	beq.s   .d16no
	jmp     _w16_tsetupspritevline
.d16no

	movem.l d4-d7,-(sp)

	moveq   #16,d7
	move.l  d0,tspal
	move.l  d4,d6
	lsl.l   d7,d4
	move.l  d4,tsmach_eax1
	lsr.l   d7,d6
	add.l   d1,d6
	move.l  d6,tsmach_eax2
	add.l   d3,d6
	move.l  d6,tsmach_eax3
	move.l  d2,tsmach_ecx

	movem.l (sp)+,d4-d7
	rts

	even

tspal:          dc.l    0
tsmach_eax1:    dc.l    0
tsmach_eax2:    dc.l    0
tsmach_eax3:    dc.l    0
tsmach_ecx:     dc.l    0

	even

;-----------------------------------------------------------------------------
; tspritevline
; ------------
;   d0=unused
;   d1=bx
;   d2=cnt
;   d3=by
;   a0=bufplc
;   a1=p
;   clobbers: d2, d3, d4, d5, d6, d7, a2, a3, a4, a5
;-----------------------------------------------------------------------------
	XDEF    _tspritevline
_tspritevline:
	; DUKE16: divert to the C RGB565 implementation (a16.c)
	tst.l   _duke16live
	beq.s   .d16no
	jmp     _w16_tspritevline
.d16no

	movem.l d2-d7/a2-a5,-(sp)

	move.l  tspal(pc),a2
	move.l  tmach(pc),a3

	move.l  tsmach_eax1(pc),a4
	moveq   #0,d0
	move.l  tsmach_eax2(pc),d4
	moveq   #0,d6
	move.l  tsmach_eax3(pc),d5
	moveq   #0,d7
	move.l  tsmach_ecx(pc),a5

	subq.l  #1,d2
	beq.b   .end

	tst.b   transrev(pc)
	bne.b   tspritevline_rev
.loop
	move.b  (a0,d7.l),d0
	add.l   a5,d3
	bcs.b   .l1
	add.l   a4,d1
	addx.l  d4,d7
	cmp.b   #255,d0
	beq.b   .skip1
	move.b  (a1),d6
	lsl.w   #8,d6
	move.b  (a2,d0.w),d6
	move.b  (a3,d6.l),(a1)
.skip1
	subq.l  #1,d2
	add.l   _fixchain(pc),a1
	bne.b   .loop
	bra.b   .end

.l1
	add.l   a4,d1
	addx.l  d5,d7
	cmp.b   #255,d0
	beq.b   .skip2
	move.b  (a1),d6
	lsl.w   #8,d6
	move.b  (a2,d0.w),d6
	move.b  (a3,d6.l),(a1)
.skip2
	subq.l  #1,d2
	add.l   _fixchain(pc),a1
	bne.b   .loop
.end
	movem.l (sp)+,a2-a5/d2-d7
	rts

	even

tspritevline_rev:
.loop
	move.b  (a0,d7.l),d0
	add.l   a5,d3
	bcs.b   .l1
	add.l   a4,d1
	addx.l  d4,d7
	cmp.b   #255,d0
	beq.b   .skip1
	move.b  (a2,d0.w),d6
	lsl.w   #8,d6
	move.b  (a1),d6
	move.b  (a3,d6.l),(a1)
.skip1
	subq.l  #1,d2
	add.l   _fixchain(pc),a1
	bne.b   .loop
	bra.b   .end

.l1
	add.l   a4,d1
	addx.l  d5,d7
	cmp.b   #255,d0
	beq.b   .skip2
	move.b  (a2,d0.w),d6
	lsl.w   #8,d6
	move.b  (a1),d6
	move.b  (a3,d6.l),(a1)
.skip2
	subq.l  #1,d2
	add.l   _fixchain(pc),a1
	bne.b   .loop
.end
	movem.l (sp)+,a2-a5/d2-d7
	rts

	even

;-----------------------------------------------------------------------------
; mhline
; ------
;   d0=i1  - unused
;   d1=i2
;   d2=i3
;   d3=i4  - unused
;   a0=i5
;   a1=i6
;   clobbers: none
;-----------------------------------------------------------------------------
	XDEF    _mhline
_mhline:
	; DUKE16: divert to the C RGB565 implementation (a16.c)
	tst.l   _duke16live
	beq.s   .d16no
	jmp     _w16_mhline
.d16no

	move.l  d0,mmach_eax
	move.l  _asm3,mmach_asm3
	move.l  _asm1,mmach_asm1
	move.l  _asm2,mmach_asm2

	move.l  _asm2,d0
	bra.b   _mhlineskipmodify

	even

mmach_eax:  dc.l    0
mmach_asm3: dc.l    0
mmach_asm1: dc.l    0
mmach_asm2: dc.l    0

	even

;-----------------------------------------------------------------------------
; mhlineskipmodify
; ----------------
;   d0=i1  - unused
;   d1=i2
;   d2=i3
;   d3=i4  - unused
;   a0=i5
;   a1=i6
;   clobbers: d2, d3, d4, d5, d6, d7, a2, a3, a4, a5
;-----------------------------------------------------------------------------
	XDEF    _mhlineskipmodify
_mhlineskipmodify:
	movem.l d2-d7/a2-a5,-(sp)
	move.l  mshift_al(pc),d3
	lsr.l   #8,d2
	move.l  mshift_bl(pc),d5
	lsr.l   #8,d2
	move.l  mshift_bl_r(pc),d6
	moveq   #0,d4
	movem.l mmach_eax(pc),a2-a5
.loop
	move.l  d1,d0
	lsr.l   d3,d0

	move.l  a0,d7
	lsl.l   d5,d0
	lsr.l   d6,d7
	or.l    d7,d0

	move.b  (a2,d0.l),d4
	cmp.b   #255,d4
	beq.b   .skip
	move.b  (a3,d4.w),(a1)
.skip
	add.l   a4,d1
	add.l   a5,a0
	addq.l  #1,a1
	subq.l  #1,d2
	bpl.b   .loop

	movem.l (sp)+,a2-a5/d2-d7
	rts

	even

;-----------------------------------------------------------------------------
; msethlineshift
;   clobbers: d2
;-----------------------------------------------------------------------------
	XDEF    _msethlineshift
_msethlineshift:
	; DUKE16: divert to the C RGB565 implementation (a16.c)
	tst.l   _duke16live
	beq.s   .d16no
	jmp     _w16_msethlineshift
.d16no

	move.l d2,-(sp)

	and.l   #$1f,d0
	and.l   #$1f,d1

	moveq   #32,d2
	sub.b   d0,d2
	move.l  d2,mshift_al

	move.l  d1,mshift_bl

	moveq   #32,d0
	sub.l   d1,d0
	move.l  d0,mshift_bl_r

	move.l (sp)+,d2
	rts

	even

mshift_bl_r:    dc.l    26
mshift_bl:      dc.l    6
mshift_al:      dc.l    26

	even

;-----------------------------------------------------------------------------
; thline
; ------
;   d0=i1  - unused
;   d1=i2
;   d2=i3
;   d3=i4  - unused
;   a0=i5
;   a1=i6
;   clobbers: none
;-----------------------------------------------------------------------------
	XDEF    _thline
_thline:
	; DUKE16: divert to the C RGB565 implementation (a16.c)
	tst.l   _duke16live
	beq.s   .d16no
	jmp     _w16_thline
.d16no

	move.l  d0,tmach_eax
	move.l  _asm3,tmach_asm3
	move.l  _asm1,tmach_asm1
	move.l  _asm2,tmach_asm2

	move.l  _asm2,d0
	bra.b   _thlineskipmodify

	even

tmach_eax:  dc.l    0
tmach_asm3: dc.l    0
tmach_asm1: dc.l    0
tmach_asm2: dc.l    0

	even

;-----------------------------------------------------------------------------
; thlineskipmodify
; ----------------
;   d0=i1  - unused
;   d1=i2
;   d2=i3
;   d3=i4  - unused
;   a0=i5
;   a1=i6
;   clobbers: d2, d3, d4, d5, d6, d7, a2, a3, a4, a5, a6
;-----------------------------------------------------------------------------
	XDEF    _thlineskipmodify
_thlineskipmodify:
	movem.l d2-d7/a2-a6,-(sp)
	move.l  tshift_al(pc),d3
	lsr.l   #8,d2
	move.l  tshift_bl(pc),d5
	lsr.l   #8,d2
	move.l  tshift_bl_r(pc),d6
	moveq   #0,d4
	movem.l tmach_eax(pc),a2-a5
	move.l  tmach(pc),a6

	tst.b   transrev(pc)
	bne.b   thlineskipmodify_rev
.loop
	move.l  d1,d0
	lsr.l   d3,d0

	move.l  a0,d7
	lsl.l   d5,d0
	lsr.l   d6,d7
	or.l    d7,d0

	move.b  (a2,d0.l),d4
	cmp.b   #255,d4
	beq.b   .skip

	move.b  (a1),d7
	lsl.w   #8,d7
	move.b  (a3,d4.w),d7
	and.l   #$0000ffff,d7
	move.b  (a6,d7.l),(a1)
.skip
	add.l   a4,d1
	add.l   a5,a0
	addq.l  #1,a1
	subq.l  #1,d2
	bpl.b   .loop

	movem.l (sp)+,a2-a6/d2-d7
	rts

	even

thlineskipmodify_rev:
.loop
	move.l  d1,d0
	lsr.l   d3,d0

	move.l  a0,d7
	lsl.l   d5,d0
	lsr.l   d6,d7
	or.l    d7,d0

	move.b  (a2,d0.l),d4
	cmp.b   #255,d4
	beq.b   .skip

	move.b  (a3,d4.w),d7
	lsl.w   #8,d7
	move.b  (a1),d7
	and.l   #$0000ffff,d7
	move.b  (a6,d7.l),(a1)
.skip
	add.l   a4,d1
	add.l   a5,a0
	addq.l  #1,a1
	subq.l  #1,d2
	bpl.b   .loop

	movem.l (sp)+,a2-a6/d2-d7
	rts

	even

;-----------------------------------------------------------------------------
; tsethlineshift
;   clobbers: d2
;-----------------------------------------------------------------------------
	XDEF    _tsethlineshift
_tsethlineshift:
	; DUKE16: divert to the C RGB565 implementation (a16.c)
	tst.l   _duke16live
	beq.s   .d16no
	jmp     _w16_tsethlineshift
.d16no

	move.l d2,-(sp)

	and.l   #$1f,d0
	and.l   #$1f,d1

	moveq   #32,d2
	sub.b   d0,d2
	move.l  d2,tshift_al

	move.l  d1,tshift_bl

	moveq   #32,d0
	sub.l   d1,d0
	move.l  d0,tshift_bl_r

	move.l (sp)+,d2
	rts

	even

tshift_bl_r:    dc.l    26
tshift_bl:      dc.l    6
tshift_al:      dc.l    26

	even

;-----------------------------------------------------------------------------
; setupslopevlin
; ----------------
;   d0=logylogx
;   d1=bufplc
;   d2=pinc
;   clobbers: d2, d3
;-----------------------------------------------------------------------------
	XDEF    _setupslopevlin
_setupslopevlin:
	; DUKE16: divert to the C RGB565 implementation (a16.c)
	tst.l   _duke16live
	beq.s   .d16no
	jmp     _w16_setupslopevlin
.d16no

	move.l  d2,-(sp)
	move.l  d3,-(sp)

	move.l  d1,slope_gbuf
	move.l  d2,slope_ginc

	move.l  d0,d2
	moveq   #1,d3
	and.l   #$0000001f,d2
	lsl.l   d2,d3
	subq.l  #1,d3

	move.l  d0,d2
	and.l   #$00001f00,d2
	lsr.l   #8,d2
	lsl.l   d2,d3

	move.l  d3,slopemach_edx


	move.l  d0,d2
	and.l   #$0000ff00,d2
	lsr.l   #8,d2
	move.l  #256,d3
	sub.l   d2,d3

	and.l   #$000000ff,d0
	move.l  d3,d2
	sub.l   d0,d2

	and.l   #$1f,d3
	and.l   #$1f,d2

	move.l  d3,slopemach_ah1
	move.l  d2,slopemach_ah2

	fmove.l _asm1,fp0
	fmove.s fp0,asm2_f
	;move.l  asm2_f(pc),_asm2

	move.l  (sp)+,d3
	move.l  (sp)+,d2
	rts

	even

slope_gbuf:  dc.l    0
slope_ginc:  dc.l    0
slopemach_edx:  dc.l    0
slopemach_ah1:  dc.l    0
slopemach_ah2:  dc.l    0
asm2_f:         dc.l    0

	even

;-----------------------------------------------------------------------------
; slopevlin
; ---------
; a0=p
; a1=i
; a2=slopaloffs
; d0=cnt
; d1=bx
; a4=by
;   clobbers: d2, d3, d4, d5, d6, d7, a2, a3, a4, a5, a6
;-----------------------------------------------------------------------------
	XDEF    _slopevlin
_slopevlin:
	; DUKE16: divert to the C RGB565 implementation (a16.c)
	tst.l   _duke16live
	beq.s   .d16no
	jmp     _w16_slopevlin
.d16no

	movem.l d2-d7/a2-a6,-(sp)

	move.l  d0,_asm4

	move.l  slopemach_ah1(pc),d6
	move.l  slopemach_ah2(pc),d7
	move.l  slope_gbuf(pc),a5


	fmove.l _asm3,fp0
	fmove.s asm2_f(pc),fp1
	fadd.s  fp1,fp0  ; fp0 = a

	sub.l   slope_ginc(pc),a0

	move.l  a1,d3
	lsl.l   #3,d3
	move.l  _globalx3,d4
	;mulu.l  d3,d5:d4
	mulu.l  d3,d4
	add.l   d4,d1
	move.l  _globaly3,d4
	;mulu.l  d3,d5:d4
	mulu.l  d3,d4
	add.l   d4,a4

	move.l  slope_ginc(pc),a3

.outerloop
	; krecipasm
	;fmove.s fp0,_fpuasm
	;lea     _reciptable,a3
	;move.l  _fpuasm,d3
	fmove.s fp0,d3
	add.l   d3,d3
	subx.l  d4,d4
	; TODO use bfextu
	move.l  d3,d5
	and.l   #$ff000000,d5
	and.l   #$00ffe000,d3
	rol.l   #8,d5
	lsr.l   #8,d3
	subq.b  #2,d5
	lsr.l   #3,d3
	and.l   #$1f,d5
	;move.l  (a3,d3.w),d3
	move.l  (_reciptable,d3.w),d3
	lsr.l   d5,d3
	eor.l   d4,d3
	;--------------------------------------

	move.l  d3,d4
	sub.l   a1,d4
	move.l  d3,a1
	move.l  d4,d5

	;mulu.l  _globaly3,d3:d4
	mulu.l  _globaly3,d4
	;mulu.l  _globalx3,d3:d5
	mulu.l  _globalx3,d5

	fadd.s  fp1,fp0

	move.b  _asm4+3,d5
	cmp.l   #8,_asm4
	blt.b   .o2
	move.b  #8,d5

.o2
	;move.l  slope_ginc(pc),a3
	move.l  slopemach_edx(pc),d3

	move.l  d1,d0
	move.l  a4,d2

.innerloop
	lsr.l   d7,d0
	add.l   d5,d1

	and.l   d3,d0
	lsr.l   d6,d2

	add.l   a3,a0
	add.l   d0,d2

	move.l  (a2),a6
	and.w   #$0000,d0

	subq.l  #4,a2
	move.b  (a5,d2.l),d0

	add.l   d4,a4
	move.b  (a6,d0.w),(a0)

	move.l  a4,d2
	move.l  d1,d0

	subq.b  #1,d5
	bne.b   .innerloop
.loopend
	subq.l  #8,_asm4
	bgt.w   .outerloop

	movem.l (sp)+,a2-a6/d2-d7
	rts

	even

;-----------------------------------------------------------------------------
; setupslopevlin8x / slopevlin8x lived here and are deleted (2026-08-23).
; They were the all-asm TEX8 sloped-span kernel. Unreachable in production
; (DUKE16 clears dukeprof_tex8) and built on the old `tex.b` encoding, which
; is broken on core 12398. Sloped planes go through slope16_scan (engine.c)
; and w16_sloperow (a16.c) now. Recover from git if the 8-bit path ever
; matters again.
;-----------------------------------------------------------------------------

;----------------------------------------------------------------------------
; TEX dn,(an,ax,ay*dm)  ->  dn.b = *(an + ax + ay*dm), one cycle.
;
; NOTE: TEX reads, REX WRITES to the address. They are the same encoding with
; one bit in word 2: $3E reads, $3F writes. We want the read. Getting this
; backwards writes into the tile data and leaves dn untouched, which renders
; every pixel as palette entry 0 -- solid black, and fast, because a store
; does not stall on the dependency a load would.
;
; The successor to TEX on core 12398+. an is the texture base, ay is scaled by
; the width register dm, ax is added plain, and ay/ax are 16.16 fixed point
; with the integer part taken. That is exactly Build's column-major tile
; addressing, tile[u*height + v], so we can sample the ORIGINAL tile and no
; longer need the replicated 256x256 sheet TEX forced on us.
;
; Encoding from Gunnar (word 2 holds the width and destination registers plus
; the instruction id; word 3 holds the two address registers):
;   word1 = $FE28 | an
;   word2 = $003E | dm<<12 | dn<<8   ($003F would be REX, the store)
;   word3 = $8008 | ay<<12 | ax
; Checked against his examples: an=a0 -> FE28, and ay=a1,ax=a2 -> 900A.
;
; vasm has no mnemonic for it, so arguments are register NUMBERS.
;----------------------------------------------------------------------------
TEX5	MACRO	; \1=dn \2=an \3=ax \4=ay \5=dm
	dc.w	$FE28|(\2)
	dc.w	$003E|((\5)<<12)|((\1)<<8)
	dc.w	$8008|((\4)<<12)|(\3)
	ENDM

;----------------------------------------------------------------------------
; w16_vline2x -- two 16-bit wall columns through TEX8, DUKE16 mode.
;
; The 8-bit twin (vlineasm2x) reads vince/bufplce/vplce/palookupoffse out of
; the engine globals. This one takes everything in registers instead: under
; DUKE16 those globals still hold the CLASSIC format (a tile pointer and v in
; globalshiftval fixed point), while TEX8 wants the column in the top byte of
; Av and v as 8.16 in Au. a16.c does that conversion once per column.
;
;   d0 = line count (> 0)      a0 = 256x256 sheet
;   d1 = bytes per line        a1 = dest, left pixel of the pair
;   d2 = v0 (8.16)             a2 = palette, 256 x RGB565
;   d3 = v1 (8.16)             a3 = col0 << 16
;   d4 = dv0                   a4 = col1 << 16
;   d5 = dv1
;
; Both columns must share the palette; a16.c only pairs them when they do.
; The caller recomputes v afterwards as v + dv*cnt, so nothing is returned.
;----------------------------------------------------------------------------
	XDEF    _w16_vline2x
_w16_vline2x:
	movem.l d2-d7/a2-a6,-(sp)

	move.l  d2,a5               ; Au0
	move.l  d3,a6               ; Au1
	move.l  d1,d7               ; line stride, out of d1 before it is a TEX dest
	move.l  d4,d2               ; dv0
	move.l  d5,d3               ; dv1
	move.l  d0,d6               ; line counter

	; TEX writes ONLY the destination's low byte -- the upper three survive
	; into (a2,dn.l*2) and index the palette far out of range. Clear once;
	; nothing in the loop touches them again.
	moveq   #0,d0
	moveq   #0,d1

	; Two lines per iteration, as in the 8-bit twin: it halves the loop tax
	; and keeps four independent TEX chains in flight instead of two. The
	; odd line, if any, is drawn first.
	move.l  d6,d4               ; d4 = line-pair count
	lsr.l   #1,d4
	and.l   #1,d6
	beq.b   .v2pairs

	tex.b   a0,a3,a5,#0,d0
	tex.b   a0,a4,a6,#0,d1
	add.l   d2,a5
	add.l   d3,a6
	move.w  (a2,d0.l*2),(a1)
	move.w  (a2,d1.l*2),2(a1)
	adda.l  d7,a1

.v2pairs
	tst.l   d4
	beq.b   .v2end

	cnop 0,16
.v2loop
	tex.b   a0,a3,a5,#0,d0
	tex.b   a0,a4,a6,#0,d1
	add.l   d2,a5
	add.l   d3,a6
	move.w  (a2,d0.l*2),(a1)
	move.w  (a2,d1.l*2),2(a1)
	adda.l  d7,a1

	tex.b   a0,a3,a5,#0,d0
	tex.b   a0,a4,a6,#0,d1
	add.l   d2,a5
	add.l   d3,a6
	move.w  (a2,d0.l*2),(a1)
	move.w  (a2,d1.l*2),2(a1)
	adda.l  d7,a1

	subq.l  #1,d4
	bne.b   .v2loop

.v2end
	movem.l (sp)+,a2-a6/d2-d7
	rts

;----------------------------------------------------------------------------
; w16_vline2xr -- two 16-bit wall columns through REX, sampling the ORIGINAL
; Build tile. No sheet: the tile is column-major, tile[u*height + v], which is
; exactly REX's an + ay*dm + ax with dm = tile height.
;
;   d0 = line count (> 0)      a0 = tile base (waloff[picnum])
;   d1 = bytes per line        a1 = dest, left pixel of the pair
;   d2 = v0 (16.16)            a2 = palette, 256 x RGB565
;   d3 = v1 (16.16)            a3 = u0 (16.16, constant down the column)
;   d4 = dv0                   a4 = u1 (16.16)
;   d5 = dv1
;   d6 = tile height (the width register REX multiplies by)
;
; Caller guarantees v never leaves [0,height) over the run, so no wrapping is
; needed -- REX does not mask the way TEX's hardwired &$FF did.
;----------------------------------------------------------------------------
	XDEF	_w16_vline2xr
_w16_vline2xr:
	movem.l	d2-d7/a2-a6,-(sp)

	move.l	d2,a5			; ax0 = v0
	move.l	d3,a6			; ax1 = v1
	move.l	d1,d7			; line stride, out of d1's way
	move.l	d4,d2			; dv0
	move.l	d5,d3			; dv1
	move.l	d6,d5			; width register = tile height
	move.l	d0,d6			; line counter

	moveq	#0,d0			; TEX wrote only the low byte; harmless if
	moveq	#0,d1			; REX replaces the whole register

	move.l	d6,d4
	lsr.l	#1,d4
	and.l	#1,d6
	beq.b	.r2pairs

	TEX5	0,0,5,3,5
	TEX5	1,0,6,4,5
	add.l	d2,a5
	add.l	d3,a6
	move.w	(a2,d0.l*2),(a1)
	move.w	(a2,d1.l*2),2(a1)
	adda.l	d7,a1

.r2pairs
	tst.l	d4
	beq.b	.r2end

	cnop 0,16
.r2loop
	TEX5	0,0,5,3,5
	TEX5	1,0,6,4,5
	add.l	d2,a5
	add.l	d3,a6
	move.w	(a2,d0.l*2),(a1)
	move.w	(a2,d1.l*2),2(a1)
	adda.l	d7,a1

	TEX5	0,0,5,3,5
	TEX5	1,0,6,4,5
	add.l	d2,a5
	add.l	d3,a6
	move.w	(a2,d0.l*2),(a1)
	move.w	(a2,d1.l*2),2(a1)
	adda.l	d7,a1

	subq.l	#1,d4
	bne.b	.r2loop

.r2end
	movem.l	(sp)+,a2-a6/d2-d7
	rts

	even

	END
