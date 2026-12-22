/*
 * The motion compensation filters of _getRef0 (header.c), in R5900 multimedia instructions.
 */

#ifndef MPEG_MOTION_H
#define MPEG_MOTION_H

/*
 * Each plane has eight filters: copy, vertical, horizontal and bilinear
 * half-pel interpolation, each alone or averaged with the prediction
 * already in the buffer. One asm block holds the eight with a jump to the
 * entry label chosen by the caller (the mc_* tables of _getRef0) and a
 * common exit, so that all eight start with the same operands.
 *
 * The filters advance left, right, dst and rows in place although they
 * are input operands: the caller does not use them after the block.
 * left and right are the source macroblock and the one to its right;
 * offset is the byte offset of the first pixel, which aligns each pair of
 * loads; after rows lines the filter moves to the next macroblock row of
 * the column and goes on for tail lines.
 *
 * The prediction is stored as halfwords.
 */
/* clang-format off */
#define MC_ONES "pnor $25,$0,$0\npsrlh $25,$25,15\n"
#define MC_DISPATCH "jr %7\nnop\n"
#define MC_DONE "b 9f\nnop\n"
#define MC_BEGIN ".set push\n.set noreorder\n.set mips3\n"
#define MC_Y(left,right,dst,offset,lumaPitch,tail,rows,entry) __asm__ volatile(MC_BEGIN MC_LUMA ".set pop\n" : \
    : "r"(left),"r"(right),"r"(dst),"r"(offset),"r"(lumaPitch),"r"(tail),"r"(rows),"r"(entry) : \
    "$2","$3","$8","$9","$10","$11","$12","$24","$25")
#define MC_C(left,right,dst,rows,chromaPitch,offset,tail,entry) __asm__ volatile(MC_BEGIN MC_CHROMA ".set pop\n" : \
    : "r"(left),"r"(right),"r"(dst),"r"(rows),"r"(chromaPitch),"r"(offset),"r"(tail),"r"(entry) : \
    "$8","$9","$10","$11","$14","$15","$24","$25")
#define Y_STRIDE "sll $12,%4,1\n"
#define Y_NEXT "addu %0,%0,%4\naddu %1,%1,%4\n"
#define Y_END "bgtz %6,1b\naddu %2,%2,$12\n"
#define Y_WRAP "2: addiu %0,%0,128\naddiu %1,%1,128\nmove %6,%5\n" \
    "and $10,$24,%6\nbnez $10,1b\nmove $24,$0\n"
#define Y_STORE "sq $2,0(%2)\nsq $3,16(%2)\n"
#define Y_PAIR "lq $8,0(%0)\nlq $9,0(%1)\nmtsab %3,0\n"
#define Y_COPY Y_STRIDE "li $24,-1\nmtsab %3,0\n" \
    "1: lq $8,0(%0)\naddi %6,%6,-1\nlq $9,0(%1)\naddu %0,%0,%4\n" \
    "qfsrv $10,$9,$8\npextlb $8,$0,$10\npextub $9,$0,$10\n" \
    "sq $8,0(%2)\naddu %1,%1,%4\nsq $9,16(%2)\n" Y_END Y_WRAP
#define Y_BLEND_COPY MC_ONES Y_STRIDE "li $24,-1\nmtsab %3,0\n" \
    "1: lq $8,0(%0)\nlq $9,0(%1)\nqfsrv $2,$9,$8\n" \
    "pextlb $8,$0,$2\npextub $9,$0,$2\nlq $2,0(%2)\nlq $3,16(%2)\n" \
    "paddh $2,$2,$8\npaddh $3,$3,$9\npaddh $8,$2,$25\npsrlh $2,$8,1\n" \
    "paddh $8,$3,$25\npsrlh $3,$8,1\n" Y_STORE "addi %6,%6,-1\n" \
    "addu %0,%0,%4\naddu %2,%2,$12\nbgtz %6,1b\naddu %1,%1,%4\n" Y_WRAP
#define Y_BLEND(lo,hi) "lq " lo ",0(%2)\nlq " hi ",16(%2)\n" \
    "paddh $2,$2," lo "\npaddh $3,$3," hi "\npaddh " lo ",$2,$25\npsrlh $2," lo ",1\n" \
    "pcgth " lo ",$3,$0\npsrlh " lo "," lo ",15\npaddh " lo ",$3," lo "\npsrlh $3," lo ",1\n"
#define Y_ROUND(bits) "paddh $2,$2,$25\npaddh $3,$3,$25\npsrlh $2,$2," bits "\npsrlh $3,$3," bits "\n"
#define Y_VERTICAL_SUM "paddh $2,$8,$10\npaddh $3,$9,$11\npor $8,$10,$0\npor $9,$11,$0\n"
#define Y_VERTICAL(start,blend) MC_ONES start \
    "pextlb $8,$0,$10\nli $24,-1\nbeqz %6,2f\npextub $9,$0,$10\n" \
    "1: " Y_NEXT "lq $10,0(%0)\nlq $11,0(%1)\nqfsrv $2,$11,$10\n" \
    "pextlb $10,$0,$2\naddi %6,%6,-1\npextub $11,$0,$2\n" \
    Y_VERTICAL_SUM Y_ROUND("1") blend Y_STORE Y_END Y_WRAP
#define Y_V Y_VERTICAL("lq $8,0(%0)\n" Y_STRIDE "lq $9,0(%1)\nmtsab %3,0\nqfsrv $10,$9,$8\n","")
#define Y_BLEND_V Y_VERTICAL(Y_PAIR "qfsrv $10,$9,$8\n" Y_STRIDE,Y_BLEND("$10","$11"))
#define Y_NEIGHBOR "mtsab $0,1\nqfsrv $3,$3,$2\npextlb $2,$0,$3\npextub $3,$0,$3\n"
#define Y_HORIZONTAL(blend) MC_ONES Y_STRIDE "li $24,-1\n1: " Y_PAIR \
    "qfsrv $2,$9,$8\nqfsrv $3,$8,$9\npextlb $8,$0,$2\naddi %6,%6,-1\npextub $9,$0,$2\n" \
    Y_NEIGHBOR "paddh $8,$8,$2\npaddh $9,$9,$3\npaddh $2,$8,$25\npaddh $3,$9,$25\n" \
    "psrlh $2,$2,1\npsrlh $3,$3,1\n" blend Y_STORE Y_NEXT Y_END Y_WRAP
#define Y_BILINEAR(blend) MC_ONES "psllh $25,$25,1\n" Y_STRIDE Y_PAIR \
    "qfsrv $10,$9,$8\nqfsrv $11,$8,$9\npextlb $8,$0,$10\npextub $9,$0,$10\nli $24,-1\n" \
    "mtsab $0,1\nqfsrv $11,$11,$10\npextlb $10,$0,$11\npextub $11,$0,$11\n" \
    "paddh $8,$8,$10\nbeqz %6,2f\npaddh $9,$9,$11\n1: " Y_NEXT \
    "lq $10,0(%0)\nlq $11,0(%1)\nmtsab %3,0\nqfsrv $2,$11,$10\nqfsrv $3,$10,$11\n" \
    "pextlb $10,$0,$2\naddi %6,%6,-1\npextub $11,$0,$2\n" Y_NEIGHBOR \
    "paddh $10,$10,$2\npaddh $11,$11,$3\n" Y_VERTICAL_SUM Y_ROUND("2") blend Y_STORE Y_END Y_WRAP
#define Y_BLEND_HV "lq $10,0(%2)\nlq $11,16(%2)\npaddh $2,$2,$10\npaddh $3,$3,$11\n" \
    MC_ONES "paddh $10,$2,$25\npsrlh $2,$10,1\npaddh $10,$3,$25\npsrlh $3,$10,1\n"

/*
 * The two chroma planes are 64 bytes apart in the reference image and
 * 128 bytes apart after unpacking into the signed halfword buffer.
 */
#define C_STRIDE "sll $24,%4,1\n"
#define C_START C_STRIDE "li $11,-1\n"
#define C_NEXT "addu %0,%0,%4\naddu %1,%1,%4\n"
#define C_END "bgtz %3,1b\naddu %2,%2,$24\n"
#define C_AGAIN "and $10,$11,%3\nbnez $10,1b\nmove $11,$0\n"
#define C_WRAP "addiu %0,%0,320\naddiu %1,%1,320\nmove %3,%6\n" C_AGAIN
#define C_WRAP_V "2: addiu %0,%0,320\nmove %3,%6\naddiu %1,%1,320\n" C_AGAIN
#define C_LOAD(off) "ld $8," off "(%0)\nld $9," off "(%1)\npcpyld $8,$9,$8\n"
#define C_ALIGN(off) C_LOAD(off) "qfsrv $8,$8,$8\n"
#define C_COPY_PLANE(src,out) C_LOAD(src) "qfsrv $9,$8,$8\npextlb $8,$0,$9\nsq $8," out "(%2)\n"
#define C_COPY C_START "mtsab %5,0\n1: " C_COPY_PLANE("0","0") C_COPY_PLANE("64","128") \
    "addi %3,%3,-1\naddu %0,%0,%4\naddu %2,%2,$24\nbgtz %3,1b\naddu %1,%1,%4\n" C_WRAP
#define C_PUT(src,tmp,round,off) "sq $10," off "(%2)\n"
#define C_AVG(src,tmp,round,off) "lq " tmp "," off "(%2)\npaddh $10," src "," tmp "\n" \
    "pcgth " round ",$10,$0\npsrlh " round "," round ",15\npaddh $10,$10," round "\n" \
    "psrlh $10,$10,1\nsq $10," off "(%2)\n"
#define C_BLEND_COPY C_STRIDE "mtsab %5,0\nli $11,-1\n1: " C_ALIGN("0") \
    "pextlb $9,$0,$8\n" C_AVG("$9","$8","$9","0") C_ALIGN("64") \
    "pextlb $9,$0,$8\naddi %3,%3,-1\n" C_NEXT C_AVG("$9","$8","$9","128") C_END C_WRAP
#define C_VSUM(prev) "paddh $9,$10," prev "\npor " prev ",$10,$0\npaddh $10,$9,$25\npsrlh $10,$10,1\n"
#define C_VERTICAL(store) MC_ONES C_START "mtsab %5,0\n" C_ALIGN("0") "pextlb $14,$0,$8\n" \
    C_ALIGN("64") "beqz %3,2f\npextlb $15,$0,$8\n1: " C_NEXT \
    C_ALIGN("0") "pextlb $10,$0,$8\n" C_VSUM("$14") store("$10","$8","$9","0") \
    C_ALIGN("64") "pextlb $10,$0,$8\naddi %3,%3,-1\n" C_VSUM("$15") store("$10","$8","$9","128") C_END C_WRAP_V
#define C_PAIR "ld $8,0(%0)\nld $9,0(%1)\nmtsab %5,0\npcpyld $8,$9,$8\nqfsrv $8,$8,$8\n" \
    "ld $14,64(%0)\nld $15,64(%1)\n"
#define C_HSUM(src,tmp) "pextlb " tmp ",$0," src "\nqfsrv $10,$0," src "\npextlb " src ",$0,$10\n" \
    "paddh $10," tmp "," src "\npaddh $10,$10,$25\npsrlh $10,$10,1\n"
#define C_HORIZONTAL(store) MC_ONES C_START "1: " C_PAIR \
    "pcpyld $14,$15,$14\nqfsrv $14,$14,$14\nmtsab $0,1\naddi %3,%3,-1\n" C_NEXT \
    C_HSUM("$8","$9") store("$10","$8","$9","0") C_HSUM("$14","$15") store("$10","$8","$9","128") C_END C_WRAP
#define C_HVSUM(src,prev) "qfsrv $10,$0," src "\npextlb " src ",$0," src "\npextlb $10,$0,$10\n" \
    "paddh $10," src ",$10\npaddh " src ",$10," prev "\npor " prev ",$10,$0\n" \
    "paddh $10," src ",$25\npsrlh $10,$10,2\n"
#define C_BILINEAR(store) MC_ONES "psllh $25,$25,1\n" C_START C_PAIR \
    "pcpyld $15,$15,$14\nqfsrv $15,$15,$15\naddu %0,%0,%4\nmtsab $0,1\n" \
    "pextlb $9,$0,$8\nqfsrv $10,$0,$8\npextlb $8,$0,$10\npaddh $14,$9,$8\n" \
    "pextlb $9,$0,$15\nqfsrv $10,$0,$15\npextlb $8,$0,$10\nbeqz %3,2f\npaddh $15,$9,$8\n" \
    "1: addu %1,%1,%4\nmtsab %5,0\n" C_ALIGN("0") \
    "ld $9,64(%0)\nld $10,64(%1)\npcpyld $9,$10,$9\nqfsrv $9,$9,$9\n" \
    "addi %3,%3,-1\naddu %0,%0,%4\nmtsab $0,1\n" \
    C_HVSUM("$8","$14") store("$10","$8","$8","0") C_HVSUM("$9","$15") store("$10","$9","$9","128") C_END C_WRAP_V
#define MC_LUMA MC_DISPATCH \
    "mc_Y:\n" Y_COPY MC_DONE \
    "mc_YV:\n" Y_V MC_DONE \
    "mc_YH:\n" Y_HORIZONTAL("") MC_DONE \
    "mc_YHV:\n" Y_BILINEAR("") MC_DONE \
    "mc_AY:\n" Y_BLEND_COPY MC_DONE \
    "mc_AYV:\n" Y_BLEND_V MC_DONE \
    "mc_AYH:\n" Y_HORIZONTAL(Y_BLEND("$8", "$9")) MC_DONE \
    "mc_AYHV:\n" Y_BILINEAR(Y_BLEND_HV) "9:\n"

#define MC_CHROMA MC_DISPATCH \
    "mc_C:\n" C_COPY MC_DONE \
    "mc_CV:\n" C_VERTICAL(C_PUT) MC_DONE \
    "mc_CH:\n" C_HORIZONTAL(C_PUT) MC_DONE \
    "mc_CHV:\n" C_BILINEAR(C_PUT) MC_DONE \
    "mc_AC:\n" C_BLEND_COPY MC_DONE \
    "mc_ACV:\n" C_VERTICAL(C_AVG) MC_DONE \
    "mc_ACH:\n" C_HORIZONTAL(C_AVG) MC_DONE \
    "mc_ACHV:\n" C_BILINEAR(C_AVG) "9:\n"

/* clang-format on */

/*
 * The entry labels of the filters, defined by MC_LUMA and MC_CHROMA: [A]verage, then [H]orizontal and [V]ertical
 * half-pel interpolation.
 */
extern char mc_Y[], mc_YV[], mc_YH[], mc_YHV[], mc_AY[], mc_AYV[], mc_AYH[], mc_AYHV[];
extern char mc_C[], mc_CV[], mc_CH[], mc_CHV[], mc_AC[], mc_ACV[], mc_ACH[], mc_ACHV[];

#endif
