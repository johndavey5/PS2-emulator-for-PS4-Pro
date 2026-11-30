#!/bin/sh
# Builds MIPS test programs (EE: mips3, IOP: mips1). Output goes to the build dir given as $1.
set -e
OUT=${1:-.}
DIR=$(dirname "$0")
CF="-target mipsel-none-elf -mabi=32 -O2 -ffreestanding -nostdlib -fno-pic -mno-abicalls -G0 -fno-builtin"
clang $CF -march=mips3 -c "$DIR/cputest.c" -o "$OUT/cputest_ee.o"
ld.lld -T "$DIR/link.ld" "$OUT/cputest_ee.o" -o "$OUT/cputest_ee.elf"
clang $CF -march=mips1 -mno-check-zero-division -c "$DIR/cputest.c" -o "$OUT/cputest_iop.o"
ld.lld -T "$DIR/link.ld" "$OUT/cputest_iop.o" -o "$OUT/cputest_iop.elf"
