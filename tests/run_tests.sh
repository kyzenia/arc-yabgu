#!/bin/bash
# Yabgu test suite: bash tests/run_tests.sh
# Builds tests/driver.c (a small test-only program around the engine in
# yabgu_core.c) in a few test versions (most use quick Argon2id settings, a
# few the real ones) and checks them against tests/reference.py, an
# independent Python model of the format. Needs gcc (or CC=...), and Python 3
# with argon2-cffi (pip install argon2-cffi); set PY to pick the Python.
HERE="$(cd "$(dirname "$0")" && pwd)"; ROOT="$HERE/.."
PY=${PY:-python3}
W=$(mktemp -d); cd "$W"
build(){ out=$1; shift; ${CC:-gcc} -O2 -w -pthread -DARGON2_NO_THREADS -I"$ROOT" -I"$ROOT/argon2" "$@" -o "$out" \
  "$HERE/driver.c" "$ROOT/yabgu_core.c" \
  "$ROOT"/argon2/argon2.c "$ROOT"/argon2/core.c "$ROOT"/argon2/ref.c "$ROOT"/argon2/thread.c \
  "$ROOT"/argon2/encoding.c "$ROOT"/argon2/blake2/blake2b.c; }
QUICK="-DYABGU_KDF_MEMORY_KIB=1024 -DYABGU_KDF_PASSES=1"
SMALL="-DBLOCK_SIZE=100 -DSEGMENT_BLOCKS=3"   # tiny blocks and segments, to test the layout on small files
build yreal; build yquick $QUICK; build yquick1 $QUICK -DMAX_THREADS=1
build ysmall $QUICK $SMALL; build ysmall1 $QUICK $SMALL -DMAX_THREADS=1
Y=$W/yquick
export KDF_T=1 KDF_M=1024
REF="$PY -I $HERE/reference.py"
pass=0; fail=0
ok(){ if [ "$1" = 0 ]; then pass=$((pass+1)); else fail=$((fail+1)); echo "FAIL: $2"; fi; }
run(){ "$Y" "$@" > out.log 2>&1; echo $? > rc; }
enc(){ run e "$@"; }      # enc file seed key: file -> file.yabgu, then the original is deleted
dec(){ run d "$@"; }      # dec file.yabgu seed key: file.yabgu -> file
head -c 3000 /dev/urandom > orig.bin
$PY -I -c "open('all.bin','wb').write(bytes(range(256))*4)"
# 1 reference model (independent Python version of the format), real settings
Y=$W/yreal; export KDF_T=2 KDF_M=262144
for args in "0 7" "007 7" "-9223372036854775808 987.1.242.43.67" "42 0.0.7" "-83749201837465019283746501928374000111222333 999999999999999999.3"; do
  set -- $args
  cp orig.bin f; enc f $1 $2; $REF e $1 $2 orig.bin exp
  cmp -s f.yabgu exp; ok $? "enc ref $args"; [ ! -e f ]; ok $? "original removed $args"
  $REF d $1 $2 f.yabgu exp2; dec f.yabgu $1 $2
  cmp -s f exp2; ok $? "dec ref $args"; cmp -s f orig.bin; ok $? "roundtrip $args"; [ ! -e f.yabgu ]; ok $? "yabgu removed $args"
  rm -f f
done
Y=$W/yquick; export KDF_T=1 KDF_M=1024
# 2 round trips + revive trick + mistaken decrypt, many seeds and keys
for seed in 0 1 -1 42 9223372036854775807 123456789012345678901234567890123456789; do
 for key in 0 7 2026 2.0.2.6 987.1.242.43.67 999999999999999999 1.1.1.1.1.1.1.1.1.2; do
  cp orig.bin f; enc f $seed $key; cp f.yabgu enc.bin
  dec f.yabgu $seed $key; cmp -s f orig.bin; ok $? "roundtrip $seed $key"
  rm f; cp enc.bin f.yabgu; dec f.yabgu ${seed}9 3.$key; grep -qx ok out.log; ok $? "wrong key no error $seed $key"
  ! cmp -s f orig.bin; ok $? "wrong key gives garbage $seed $key"
  enc f ${seed}9 3.$key; cmp -s f.yabgu enc.bin; ok $? "revive $seed $key"
  rm f.yabgu; cp all.bin g.yabgu; dec g.yabgu $seed $key; enc g $seed $key; cmp -s g.yabgu all.bin; ok $? "mistaken decrypt undone $seed $key"
  rm -f g.yabgu
 done
done
# 3 layout: a build with 100-byte blocks and 300-byte segments checks the
# head, blocks, segments and batches against the reference model, then the
# normal build; the result must not depend on the number of cores
for size in 1 63 64 65 99 100 164 165 364 365 663 664 665 2463 2464 2465 5000 25000; do
  head -c $size /dev/urandom > p.bin; cp p.bin f; Y=./ysmall enc f -0007 987.1.242; $REF e -0007 987.1.242 p.bin exp 100 3
  cmp -s f.yabgu exp; ok $? "blocks enc ref $size"; $REF d -0007 987.1.242 f.yabgu exp2 100 3
  cp p.bin g; Y=./ysmall1 enc g -0007 987.1.242; cmp -s g.yabgu f.yabgu; ok $? "blocks 1 core same $size"; rm -f g.yabgu
  Y=./ysmall dec f.yabgu -0007 987.1.242; cmp -s f exp2; ok $? "blocks dec ref $size"; cmp -s f p.bin; ok $? "blocks roundtrip $size"
  cp f g.yabgu; Y=./ysmall dec g.yabgu 1 2.3; Y=./ysmall enc g 1 2.3; cmp -s g.yabgu p.bin; ok $? "blocks mistaken decrypt undone $size"; rm -f f g.yabgu
done
for size in 4160 4161 70000; do
  head -c $size /dev/urandom > p.bin; cp p.bin f; enc f 31 4.1.5; $REF e 31 4.1.5 p.bin exp
  cmp -s f.yabgu exp; ok $? "4 KB blocks enc ref $size"; dec f.yabgu 31 4.1.5; cmp -s f p.bin; ok $? "4 KB blocks roundtrip $size"; rm -f f
done
head -c $((3*1024*1024 + 4321)) /dev/urandom > big.bin
cp big.bin f; enc f 5 31.41.59; cp f.yabgu bigenc; cp big.bin g; Y=./yquick1 enc g 5 31.41.59; cmp -s g.yabgu bigenc; ok $? "big file 1 core same"; rm -f g.yabgu
dec f.yabgu 5 31.41.59; cmp -s f big.bin; ok $? "big file roundtrip"
rm f; cp bigenc f.yabgu; dec f.yabgu 6 31.41.59; enc f 6 31.41.59; cmp -s f.yabgu bigenc; ok $? "big file revive"; rm -f f.yabgu
head -c $((17*1024*1024)) /dev/urandom > huge.bin; cp huge.bin f; PROGRESS=1 enc f 8 9.9
grep -qx "100%" out.log && [ "$(grep -c %$ out.log)" -ge 5 ]; ok $? "progress encrypting"
cp huge.bin g; Y=./yquick1 enc g 8 9.9; cmp -s g.yabgu f.yabgu; ok $? "17 MB 1 core (3 batches) same"; rm -f g.yabgu
PROGRESS=1 dec f.yabgu 8 9.9
grep -qx "100%" out.log && [ "$(grep -c %$ out.log)" -ge 5 ]; ok $? "progress decrypting"; cmp -s f huge.bin; ok $? "17 MB roundtrip"; rm -f f huge.bin
: > empty; enc empty 1 1; [ -e empty.yabgu ] && [ ! -s empty.yabgu ]; ok $? "empty file"; dec empty.yabgu 1 1; [ -e empty ] && [ ! -s empty ]; ok $? "empty roundtrip"; rm -f empty
# 3b diffusion: one changed byte anywhere changes (almost) every byte, both
# ways, in every 1000-byte stretch (a byte stays the same by chance 1 time in 256)
differ(){ $PY -I -c "
import sys; a=open(sys.argv[1],'rb').read(); b=open(sys.argv[2],'rb').read(); P=1000
d=sum(x!=y for x,y in zip(a,b)); w=[sum(x!=y for x,y in zip(a[i:i+P],b[i:i+P]))/len(a[i:i+P]) for i in range(0,len(a),P)]
print(d,len(a),min(w)); sys.exit(0 if len(a)==len(b) and d>=0.98*len(a) and min(w)>=0.9 else 1)" "$@"; }
poke(){ $PY -I -c "
import sys; t=bytearray(open(sys.argv[1],'rb').read()); i=int(sys.argv[2])%len(t); t[i]^=1; open(sys.argv[3],'wb').write(t)" "$@"; }
head -c 5000 /dev/urandom > d.bin
for at in 2500 0 63 64 -1; do
  cp d.bin f; Y=./ysmall enc f 77 4.5.6; mv f.yabgu e1; poke d.bin $at f; Y=./ysmall enc f 77 4.5.6; mv f.yabgu e2
  differ e1 e2 > /dev/null; ok $? "one plain byte ($at) -> whole file changes, 50 blocks"
  poke e1 $at f.yabgu; Y=./ysmall dec f.yabgu 77 4.5.6; differ f d.bin > /dev/null; ok $? "one encrypted byte ($at) -> whole decrypt changes, 50 blocks"; rm -f f
  cp d.bin f; enc f 77 4.5.6; mv f.yabgu e1; poke d.bin $at f; enc f 77 4.5.6; mv f.yabgu e2
  differ e1 e2 > /dev/null; ok $? "one plain byte ($at) -> whole file changes"
  poke e1 $at f.yabgu; dec f.yabgu 77 4.5.6; differ f d.bin > /dev/null; ok $? "one encrypted byte ($at) -> whole decrypt changes"; rm -f f
done
cp d.bin f; enc f 77 4.5.6; mv f.yabgu e1; cp d.bin f; Y=./ysmall enc f 77 4.5.6; ! cmp -s e1 f.yabgu; ok $? "block size is part of the format"; rm -f f.yabgu
# 4 seed rules: leading zeros, sign, -0, long seeds differing in one digit
same(){ cp orig.bin s; enc s "$1" 7; mv s.yabgu a; cp orig.bin s; enc s "$2" 7; cmp -s a s.yabgu; r=$?; rm -f s.yabgu; return $r; }
! same 0007 7; ok $? "seed 0007 != 7"; ! same 0 00; ok $? "seed 0 != 00"; same +7 7; ok $? "seed +7 == 7"; ! same -0 0; ok $? "seed -0 != 0"
! same -5 5; ok $? "seed -5 != 5"
! same 1234567890123456789012345678901234567890 1234567890123456789012345678901234567891; ok $? "long seeds differ"
! same 123456789012345678 1234567890123456780; ok $? "18-digit boundary differs"
LONG=$($PY -I -c "print('9'*4000)"); cp orig.bin f; enc f $LONG 7; dec f.yabgu $LONG 7; cmp -s f orig.bin; ok $? "4000-digit seed"
L4001=$($PY -I -c "print('9'*4001)"); "$Y" seed $L4001 | grep -qx BAD_SEED; ok $? "4001-digit seed rejected"
cp orig.bin f; enc f $L4001 7; grep -qx BAD_SEED out.log && cmp -s f orig.bin && [ ! -e f.yabgu ]; ok $? "4001-digit seed: nothing changed"; rm f
cp orig.bin f; enc f "+$LONG"$'\r\n' $' 7\r\n'; mv f.yabgu a; cp orig.bin f; enc f $LONG 7; cmp -s a f.yabgu; ok $? "+4000 digits, spaces and CRLF around: same seed"; rm -f f.yabgu
for s in "" "-" "+" "1-2" "12a" "1 2" "- 5" "5-" "１２"; do "$Y" seed "$s" | grep -qx BAD_SEED; ok $? "bad seed '$s' rejected"; done
for s in 0 -0 +0 007 " 5" "5 " $'\t-12\n'; do "$Y" seed "$s" | grep -qx ok; ok $? "seed '$s' accepted"; done
cp orig.bin f; enc f 12a 7; grep -qx BAD_SEED out.log && cmp -s f orig.bin && [ ! -e f.yabgu ]; ok $? "bad seed: nothing changed"; rm f
# 4b seed and key go into Argon2id together, without mixing up where one ends
sk(){ cp orig.bin s; enc s "$1" "$2"; mv s.yabgu a; cp orig.bin s; enc s "$3" "$4"; cmp -s a s.yabgu; r=$?; rm -f s.yabgu; return $r; }
! sk 1 23 12 3; ok $? "seed 1 key 23 != seed 12 key 3"; ! sk 1 2.3 12 3; ok $? "seed 1 key 2.3 != seed 12 key 3"
cp orig.bin f; PROGRESS=1 enc f 1 1; [ "$(head -1 out.log)" = stretching ]; ok $? "stretching comes first"; rm -f f.yabgu
# 5 key rules
samek(){ cp orig.bin s; enc s 5 "$1"; mv s.yabgu a; cp orig.bin s; enc s 5 "$2"; cmp -s a s.yabgu; r=$?; rm -f s.yabgu; return $r; }
! samek 2026 2.0.2.6; ok $? "2026 != 2.0.2.6"; ! samek 1.2 1.2.1.2; ok $? "1.2 != 1.2.1.2"; samek 07 7; ok $? "07 == 7"; ! samek 1.2 2.1; ok $? "1.2 != 2.1"
K=$($PY -I -c "print('.'.join(str(i*7919) for i in range(256)))"); cp orig.bin f; enc f 9 $K; dec f.yabgu 9 $K; cmp -s f orig.bin; ok $? "256-part key"
for k in "" "." "1..2" "1." ".1" "1a" "1234567890123456789" "$K.1" "1 .2" "1,2" "-1"; do "$Y" key "$k" | grep -qx BAD_KEY; ok $? "bad key '${k:0:30}' rejected"; done
for k in 0 18.7 " 5.5 " 123456789012345678 "$K"; do "$Y" key "$k" | grep -qx ok; ok $? "key '${k:0:30}' accepted"; done
cp orig.bin f; enc f 1 1..2; grep -qx BAD_KEY out.log && cmp -s f orig.bin && [ ! -e f.yabgu ]; ok $? "bad key: nothing changed"
samek " 5.5 " 5.5; ok $? "spaces around a key ignored"; rm -f f
# 6 one byte repeated comes out as all 256 values, evenly
head -c 200000 /dev/zero > z; enc z 77 1; $PY -I -c "
import sys,collections; c=collections.Counter(open('z.yabgu','rb').read()); print(len(c), min(c.values()), max(c.values()))
sys.exit(0 if len(c)==256 and min(c.values())>640 and max(c.values())<930 else 1)" > /dev/null; ok $? "zeros look random"; rm -f z.yabgu
# 7 chaining: three layers, undone in reverse order
cp orig.bin c; enc c 1 11; mv c.yabgu c; enc c 2 22.2; mv c.yabgu c; enc c -3 3.33; mv c.yabgu c.yabgu.tmp
mv c.yabgu.tmp c.yabgu; dec c.yabgu -3 3.33; mv c c.yabgu; dec c.yabgu 2 22.2; mv c c.yabgu; dec c.yabgu 1 11; cmp -s c orig.bin; ok $? "chain 3"; rm -f c
cp orig.bin h; enc h 1 1; enc h.yabgu 2 2; [ -e h.yabgu.yabgu ]; ok $? "h.yabgu.yabgu"; dec h.yabgu.yabgu 2 2; dec h.yabgu 1 1; cmp -s h orig.bin; ok $? "chain by name"; rm -f h
# 8 old rules still hold
cp orig.bin f; cp orig.bin f.yabgu; enc f 1 1; grep -qx OUTPUT_EXISTS out.log; ok $? "existing output refused"; cmp -s f orig.bin && cmp -s f.yabgu orig.bin; ok $? "both untouched"; rm -f f.yabgu
dec f 1 1; grep -qx NOT_YABGU out.log; ok $? "decrypt needs .yabgu"; cp orig.bin .yabgu; dec .yabgu 1 1; grep -qx NOT_YABGU out.log; ok $? "decrypt needs more than .yabgu"; rm .yabgu
[ "$(cat rc)" = 2 ]; ok $? "exit code 2 on failure"; cp orig.bin f; enc f 1 1; [ "$(cat rc)" = 0 ]; ok $? "exit code 0 on success"; rm -f f.yabgu
enc missing 1 1; grep -q "^NO_INPUT err=2$" out.log; ok $? "missing file"
mkdir dir; enc dir 1 1; grep -qx NOT_A_FILE out.log && [ ! -e dir.yabgu ]; ok $? "a folder is refused"; rmdir dir
# 8b cancelling: the new file is deleted and the original stays, at any point
cp big.bin f; CANCEL_AT=s enc f 1 1; grep -qx CANCELLED out.log && cmp -s f big.bin && [ ! -e f.yabgu ]; ok $? "cancel while stretching"
for at in 0 0.02 0.3 0.6 0.99; do
  CANCEL_AT=$at enc f 1 1; grep -qx CANCELLED out.log && cmp -s f big.bin && [ ! -e f.yabgu ]; ok $? "cancel encrypting at $at"
done
enc f 1 1; cp f.yabgu bigenc1
for at in 0.3 0.9; do   # 0.9 is in the second pass, which works on the new file
  CANCEL_AT=$at dec f.yabgu 1 1; grep -qx CANCELLED out.log && cmp -s f.yabgu bigenc1 && [ ! -e f ]; ok $? "cancel decrypting at $at"
done
dec f.yabgu 1 1; cmp -s f big.bin; ok $? "then it still works"; rm -f f
# 8c the stream version (for Android) gives the same files and deletes nothing
for size in 0 1 64 65 5000 70000; do
  head -c $size /dev/urandom > p.bin; cp p.bin f; enc f 3 1.4.1; "$Y" se p.bin s.out 3 1.4.1 > out.log; grep -qx ok out.log && cmp -s s.out f.yabgu && [ -e p.bin ]; ok $? "stream encrypt same $size"
  "$Y" sd s.out s.back 3 1.4.1 > out.log; grep -qx ok out.log && cmp -s s.back p.bin; ok $? "stream decrypt $size"; rm -f f.yabgu s.out s.back
done
cp big.bin p.bin; "$Y" se p.bin s.out 5 31.41.59 > out.log; cmp -s s.out bigenc; ok $? "stream encrypt 3 MB same"
CANCEL_AT=0.5 "$Y" sd s.out s.back 5 31.41.59 > out.log; grep -qx CANCELLED out.log; ok $? "stream cancel"; rm -f s.back
"$Y" sd s.out s.back 1 2 > out.log; "$Y" se s.back s.again 1 2 > out.log; cmp -s s.again bigenc; ok $? "stream revive"; rm -f s.out s.back s.again p.bin
# 9 safety: the new file is created fresh, never written through a link,
# readable only by you, and the original stays if anything fails
cp orig.bin f; echo "victim" > victim; ln -s victim f.yabgu; enc f 1 1
[ "$(cat victim)" = victim ] && cmp -s f orig.bin; ok $? "link to another file not followed"; rm -f f.yabgu
ln -s missing f.yabgu; enc f 1 1; [ ! -e missing ] && cmp -s f orig.bin; ok $? "dangling link not followed"
grep -qx OUTPUT_EXISTS out.log; ok $? "dangling link message"; rm -f f.yabgu
echo "secret" > target; ln -s target lnk; enc lnk 1 1
grep -qx NOT_A_FILE out.log && [ ! -e lnk.yabgu ] && [ -L lnk ] && [ "$(cat target)" = secret ]; ok $? "a link to the file is refused (deleting it would leave the file)"; rm -f lnk target
enc f 1 1; [ "$(stat -c %a f.yabgu)" = 600 ]; ok $? "new file readable only by you"; dec f.yabgu 1 1; [ "$(stat -c %a f)" = 600 ]; ok $? "decrypted file too"
if [ -n "$SMALLFS" ]; then   # a directory on a tiny file system, like a 64 KB tmpfs
  head -c 50000 /dev/urandom > "$SMALLFS/full"; cp "$SMALLFS/full" fullo; enc "$SMALLFS/full" 1 1
  cmp -s "$SMALLFS/full" fullo && [ ! -e "$SMALLFS/full.yabgu" ]; ok $? "disk full: original kept, partial file deleted"
  grep -q "^WRITE_FAILED err=28$" out.log; ok $? "disk full message"; rm -f "$SMALLFS/full"
fi
if [ -n "$ROFS" ]; then      # a file in a read-only folder: done, but the original can't be deleted
  enc "$ROFS/file" 1 1 "$W/ro.yabgu"; grep -q "^ok original-kept err=30$" out.log && [ -e "$ROFS/file" ]; ok $? "original that can't be deleted is reported"
  dec "$W/ro.yabgu" 1 1 "$W/ro.back"; cmp -s "$W/ro.back" "$ROFS/file"; ok $? "and the new file is fine"
fi
# 10 the engine wipes the seed and key from memory (Linux)
head -c 5000 /dev/urandom > m.bin; $PY -I "$HERE/memscan.py" "$W/yquick" m.bin 31415926535897932384626433832795 2718281828.4590452353.602874713 > scan.log; r=$?
if [ $r = 2 ]; then echo "(memory scan skipped: can't read the process memory here)"; else ok $r "seed and key wiped from memory"; fi
echo "passed: $pass, failed: $fail"
cd /; rm -rf "$W"
[ $fail = 0 ]
