#!/bin/sh
# lib-spfxd test runner.
#
#   tests/run.sh [static] [dynamic]        (default: both)
#
# unit/*.c     built with lib/spfxd-gcc and run; must exit 0
# oracle/*.c   built with the host compiler/C library and with lib-spfxd;
#              the two outputs must be byte-identical
# dynamic/     shared libraries and dlopen (dynamic mode only)
# math/        libm accuracy oracle (requires python3 with mpmath)
#
# Logs and binaries go to tests/out/.  LIBDIR=<dir> OUT=<dir> test another
# build of the library, e.g. one made with "make O=build-dev L=lib-dev".
#
# ARCH=aarch64 tests the AArch64 build (lib-aarch64/) from any host: the
# programs run under qemu-aarch64 (RUN), and the oracle's reference
# programs are built with aarch64-linux-gnu-gcc against that toolchain's C
# library and run under qemu with its sysroot (HOSTRUN).
cd "$(dirname "$0")" || exit 1
TOP=$(cd .. && pwd)
HOSTARCH=$(uname -m)
[ "$HOSTARCH" = arm64 ] && HOSTARCH=aarch64
if [ -z "$ARCH" ]; then
	ARCH=x86_64
	[ "$HOSTARCH" = aarch64 ] && ARCH=aarch64
fi
# LIBDIR and OUT may be given to test another build (e.g. make L=lib-dev)
if [ "$ARCH" = x86_64 ]; then
	LIBDIR=${LIBDIR:-"$TOP/lib"}
	OUT=${OUT:-"$TOP/tests/out"}
else
	LIBDIR=${LIBDIR:-"$TOP/lib-$ARCH"}
	OUT=${OUT:-"$TOP/tests/out-$ARCH"}
fi
if [ "$HOSTARCH" = "$ARCH" ]; then
	HOSTCC=${HOSTCC:-cc}
else
	HOSTCC=${HOSTCC:-$ARCH-linux-gnu-gcc}
	RUN=${RUN:-qemu-$ARCH}
	HOSTRUN=${HOSTRUN:-qemu-$ARCH -L /usr/$ARCH-linux-gnu}
fi
export RUN
# lets tests skip checks that user-mode emulation cannot support
[ -n "$RUN" ] && export SPFXD_EMULATED=1
CC="$LIBDIR/spfxd-gcc"
CFLAGS="-O2 -g -Wall -Wno-unused-result -D_GNU_SOURCE -Icommon"
TIMEOUT=${TIMEOUT:-300}
MODES=${*:-static dynamic}
mkdir -p "$OUT"
pass=0; fail=0; failed=""

record() { # name status
	if [ "$2" = 0 ]; then pass=$((pass + 1)); printf '  PASS  %s\n' "$1"
	else fail=$((fail + 1)); failed="$failed $1"; printf '  FAIL  %s\n' "$1"; fi
}

for mode in $MODES; do
	case $mode in static) MFLAG=-static ;; dynamic) MFLAG= ;; *) echo "unknown mode $mode"; exit 2 ;; esac
	echo "== $mode =="
	mkdir -p "$OUT/$mode"
	for src in unit/*.c; do
		n=$(basename "$src" .c)
		bin="$OUT/$mode/$n"
		if ! "$CC" $MFLAG $CFLAGS -o "$bin" "$src" -lm -lpthread >"$bin.build.log" 2>&1; then
			cat "$bin.build.log"; record "$mode/unit/$n (build)" 1; continue
		fi
		(cd "$OUT/$mode" && timeout "$TIMEOUT" $RUN "$bin" >"$bin.log" 2>&1); st=$?
		[ $st != 0 ] && tail -20 "$bin.log"
		record "$mode/unit/$n" $st
		case $n in memstr_fuzz|string)
			# again on the baseline (SSE2) code paths
			(cd "$OUT/$mode" && LIBSPFXD_CPU=baseline timeout "$TIMEOUT" $RUN "$bin" >"$bin.base.log" 2>&1); st=$?
			[ $st != 0 ] && tail -20 "$bin.base.log"
			record "$mode/unit/$n (baseline cpu)" $st ;;
		esac
	done
	for src in oracle/*.c; do
		n=$(basename "$src" .c)
		ref="$OUT/host-$n"
		# Oracles marked ORACLE_PORTABLE produce architecture-independent
		# output; when cross-testing they take their reference from the
		# native C library (the cross sysroot's may lack parts, e.g. the
		# iconv converter modules).
		refcc=$HOSTCC refrun=$HOSTRUN
		if [ -n "$HOSTRUN" ] && grep -q ORACLE_PORTABLE "$src"; then
			refcc=cc refrun= ref="$OUT/host-native-$n"
		fi
		if [ ! -x "$ref" ] || [ "$src" -nt "$ref" ]; then
			"$refcc" -O1 $CFLAGS -o "$ref" "$src" -lm >/dev/null 2>&1 || { echo "  (host build of $n failed, skipped)"; continue; }
		fi
		bin="$OUT/$mode/oracle-$n"
		if ! "$CC" $MFLAG -O1 $CFLAGS -o "$bin" "$src" -lm >"$bin.build.log" 2>&1; then
			cat "$bin.build.log"; record "$mode/oracle/$n (build)" 1; continue
		fi
		timeout "$TIMEOUT" $refrun "$ref" >"$ref.out" 2>&1
		timeout "$TIMEOUT" $RUN "$bin" >"$bin.out" 2>&1
		if cmp -s "$ref.out" "$bin.out"; then record "$mode/oracle/$n" 0
		else diff "$ref.out" "$bin.out" | head -20; record "$mode/oracle/$n" 1; fi
	done
	if [ $mode = dynamic ]; then
		# once per TLS dialect: traditional (__tls_get_addr) and TLS
		# descriptors, so both relocation paths of the loader run
		case $ARCH in
		x86_64)  DIALECTS="trad:-mtls-dialect=gnu desc:-mtls-dialect=gnu2" ;;
		aarch64) DIALECTS="trad:-mtls-dialect=trad desc:-mtls-dialect=desc" ;;
		*)       DIALECTS="trad:" ;;
		esac
		for dl in $DIALECTS; do
			tag=${dl%%:*} tf=${dl#*:}
			d="$OUT/dynamic/dl-$tag"; mkdir -p "$d"
			if "$CC" -O2 $tf -fPIC -shared -o "$d/libdep.so" dynamic/libdep.c &&
			   "$CC" -O2 $tf -fPIC -shared -o "$d/libmid.so" dynamic/libmid.c -L"$d" -ldep &&
			   "$CC" -O2 $tf -fPIC -shared -o "$d/libplug.so" dynamic/libplug.c &&
			   "$CC" -O2 $tf -rdynamic -o "$d/dyn_main" dynamic/dyn_main.c -L"$d" -lmid -ldep -Wl,-rpath,'$ORIGIN' -lpthread; then
				timeout "$TIMEOUT" $RUN "$d/dyn_main" >"$d/dyn_main.log" 2>&1; st=$?
				[ $st != 0 ] && tail -20 "$d/dyn_main.log"
				record "dynamic/dlopen ($tag TLS)" $st
			else
				record "dynamic/dlopen ($tag TLS, build)" 1
			fi
		done
	fi
done

if python3 -c "import mpmath" 2>/dev/null; then
	echo "== libm accuracy =="
	"$CC" -static -O2 -o "$OUT/ulp_driver" math/ulp_driver.c -lm &&
	python3 math/ulp_check.py "$OUT/ulp_driver" >"$OUT/ulp.log" 2>&1; st=$?
	grep -c ok "$OUT/ulp.log" | sed 's/^/  cases ok: /'
	[ $st != 0 ] && grep FAIL "$OUT/ulp.log"
	record "math/ulp" $st
	# correct rounding of the fast-path functions in all four rounding modes
	"$CC" -static -O2 -o "$OUT/mdump" math/mdump.c -lm
	st=0
	for m in near up down zero; do
		for f in exp exp2 log log2 log10 pow atan; do
			$RUN "$OUT/mdump" $f 1500 5 $m | python3 math/judge.py $f $m >>"$OUT/judge.log" 2>&1 || st=1
		done
	done
	[ $st != 0 ] && grep "ulp)" "$OUT/judge.log" | head
	record "math/rounding-modes" $st
else
	echo "== libm accuracy: skipped (python3 mpmath not available) =="
fi

echo "== $pass passed, $fail failed =="
[ $fail = 0 ] || { echo "failed:$failed"; exit 1; }
