#!/usr/bin/env bash

# das3_cache_rdr and das3_bin_avgsec against live das servers.
#
# Each case builds a small cache the way a dasFlex server would: one fetch
# per block, das2 replies converted with das3_from_das2, and a reduced copy
# of every block made with das3_bin_avgsec.  das3_cache_rdr then plays the
# blocks back and the result is held to a single fetch of the same span:
#
#   intrinsic, whole span   == fetch(span)
#   intrinsic, sub range    == fetch(sub)
#   reduced, whole span     == fetch(span) | das3_bin_avgsec
#   reduced, sub range      == fetch(sub)  | das3_bin_avgsec
#
# Streams are compared as das3_text output, headers included.  The sub range
# starts and ends half way into the first and last blocks, on bin edges, so
# both edge blocks are trimmed and every bin is whole.  The merged streams
# must also read with das3_csv and das3_info.  One extra run checks that -p
# properties land in a das3 stream header.
#
# Needs the network.  Run with 'make test_net'.

BD=$1
RDR=$BD/das3_cache_rdr
AVG=$BD/das3_bin_avgsec
FETCH=$BD/das_fetch
UP=$BD/das3_from_das2
TXT=$BD/das3_text
CSV=$BD/das3_csv
INFO=$BD/das3_info

WORK=$BD/cache_rdr_net
rm -rf $WORK
mkdir -p $WORK

nFail=0
fail(){ echo "   FAILED: $1"; nFail=$((nFail + 1)); }

# ISO time plus seconds, by das2C's own tools since date -d is GNU only
addSec(){ $BD/das2_prtime -s $($BD/das1_inctime $1 $2); }

# Block file path for an ISO time, in the layout of the template below
blockPath(){
	local s=$1
	case $2 in
		60)    echo ${s:0:4}/${s:5:2}/${s:0:10}T${s:11:2}${s:14:2}.d3b ;;
		3600)  echo ${s:0:4}/${s:5:2}/${s:0:10}T${s:11:2}.d3b ;;
		86400) echo ${s:0:4}/${s:5:2}/${s:0:10}.d3b ;;
	esac
}

# fetch SRC FMT BEG END OUT
fetch(){
	if [ "$2" = "das2" ]; then
		$FETCH -l error -t das2 data $1 time.min=$3 time.max=$4 | $UP 2>/dev/null > $5
		[ "${PIPESTATUS[0]}${PIPESTATUS[1]}" = "00" ]
	else
		$FETCH -l error -t das3 data $1 time.min=$3 time.max=$4 > $5
	fi
}

# same LABEL GOT EXPECTED [BEG END]
#
# With BEG and END only the data packets are compared, and the expected
# ones are first cut to the records whose time tag is in [BEG, END).  For
# das2 servers, which stamp each reply's header with its own range, send
# progress comments, pad the range, and number packets per reply, so a
# layout's ID in one block need not match the single fetch.  Packet IDs are
# left out of this comparison, and packets are sorted: das3_bin_avgsec
# holds the last bin of an idle dataset to the end of its input, which is
# the end of a block for one and of the span for the other.  The time tag
# must be the first value printed, ISO times compare as text.
same(){
	$TXT $2 > $2.txt 2>/dev/null || { fail "$1, das3_text $2"; return; }
	$TXT $3 > $3.txt 2>/dev/null || { fail "$1, das3_text $3"; return; }
	local sGot=$2.txt sExp=$3.txt
	if [ -n "$4" ]; then
		awk -F'|' '/^\|Pd\|/ {print $4 "|" $5}' $2.txt | sort > $2.pkt
		awk -F'|' -v b=$4 -v e=$5 \
			'/^\|Pd\|/ {split($5, a, " "); if(a[1] >= b && a[1] < e) print $4 "|" $5}' \
			$3.txt | sort > $3.pkt
		sGot=$2.pkt; sExp=$3.pkt
	fi
	if diff -q $sGot $sExp > /dev/null; then
		echo "   $1: same, $(grep -c '^|Pd|' $2.txt) packets"
	else
		fail "$1, compare $sGot $sExp"
	fi
}

# runCase NAME SRC FMT BEG BLOCK_SEC NBLOCKS BIN_SEC
#   FMT das2 compares data packets only, see same()
runCase(){
	local NAME=$1 SRC=$2 FMT=$3 BEG=$4 BLK=$5 NBLK=$6 BIN=$7
	local D=$WORK/$NAME
	local sT0=$(addSec $BEG 0)
	local sT1=$(addSec $BEG $((BLK*NBLK)))
	local sS0=$(addSec $BEG $((BLK/2)))
	local sS1=$(addSec $sT1 -$((BLK/2)))

	# uri.h takes a file to cover one unit of the finest field in its path
	local TPLT
	case $BLK in
		60)    TPLT='$Y/$m/$Y-$m-$dT$H$M.d3b' ;;
		3600)  TPLT='$Y/$m/$Y-$m-$dT$H.d3b' ;;
		86400) TPLT='$Y/$m/$Y-$m-$d.d3b' ;;
		*) fail "no template for $BLK s blocks"; return ;;
	esac

	echo "Testing: $NAME, $SRC, $NBLK blocks of $BLK s, bins of $BIN s"
	for ((i = 0; i < NBLK; ++i)); do
		local sB0=$(addSec $BEG $((i*BLK))) sB1=$(addSec $BEG $(((i+1)*BLK)))
		local sPath=$(blockPath $sB0 $BLK)
		mkdir -p $(dirname $D/int/$sPath) $(dirname $D/b$BIN/$sPath)
		if ! fetch $SRC $FMT $sB0 $sB1 $D/int/$sPath; then
			fail "fetch $sB0 to $sB1"; return
		fi
		if ! $AVG $BIN < $D/int/$sPath > $D/b$BIN/$sPath 2>$D/avg.log; then
			fail "das3_bin_avgsec on $sPath, $(tail -1 $D/avg.log)"; return
		fi
	done

	fetch $SRC $FMT $sT0 $sT1 $D/span.d3b || { fail "fetch span"; return; }
	fetch $SRC $FMT $sS0 $sS1 $D/sub.d3b  || { fail "fetch sub range"; return; }
	$AVG $BIN < $D/span.d3b > $D/span_b.d3b 2>/dev/null || fail "das3_bin_avgsec on span"
	$AVG $BIN < $D/sub.d3b  > $D/sub_b.d3b  2>/dev/null || fail "das3_bin_avgsec on sub"

	local sLvl
	for sLvl in int b$BIN; do
		local sExp=span sExpSub=sub
		[ "$sLvl" = "int" ] || { sExp=span_b; sExpSub=sub_b; }

		echo "   exec: $RDR '$D/$sLvl/$TPLT' time:$sT0,$sT1"
		if ! $RDR "$D/$sLvl/$TPLT" time:$sT0,$sT1 > $D/${sLvl}_span.d3b 2>$D/rdr.log; then
			fail "das3_cache_rdr, $(tail -1 $D/rdr.log)"; continue
		fi
		local aSpan=() aSub=()
		[ "$FMT" = "das2" ] && { aSpan=($sT0 $sT1); aSub=($sS0 $sS1); }
		same "$sLvl whole span" $D/${sLvl}_span.d3b $D/$sExp.d3b ${aSpan[@]}

		if ! $RDR "$D/$sLvl/$TPLT" time:$sS0,$sS1 > $D/${sLvl}_sub.d3b 2>$D/rdr.log; then
			fail "das3_cache_rdr sub range, $(tail -1 $D/rdr.log)"; continue
		fi
		same "$sLvl sub range" $D/${sLvl}_sub.d3b $D/$sExpSub.d3b ${aSub[@]}

		$CSV < $D/${sLvl}_span.d3b > /dev/null 2>&1  || fail "das3_csv read $sLvl"
		$INFO < $D/${sLvl}_span.d3b > /dev/null 2>&1 || fail "das3_info read $sLvl"
	done
}

# Spectra, one dataset, one record a minute
runCase efi_eac_spec uiowa/tracers/tracers-2/l2/efi_eac_spec das3 \
	2025-10-01T00:00:00 3600 4 60

# Several scalars in one dataset, 1 sps
runCase efi_hsk uiowa/tracers/tracers-2/l2/efi_hsk das3 \
	2025-10-01T00:00:00 3600 3 60

# Rank 3, energy by angle
runCase ace_def uiowa/tracers/tracers-2/l2/ace_def das3 \
	2025-10-01T01:00:00 60 4 10

# das2 waveforms, reference plus offset times, two datasets
runCase wfr uiowa/cassini/rpws/hires_lofreq_waveform das2 \
	2008-08-11T00:00:00 3600 3 60

# das2 spectra from several receivers, the most used cached dataset,
# https://das2.org/catalog/das/site/uiowa/juno/wav/survey/das2.json
# Only the last 6 months need a login, so a fixed old range runs anywhere.
runCase juno_survey uiowa/juno/wav/survey das2 \
	2017-01-01T00:00:00 3600 3 60

# Header properties requested by the server
echo "Testing: -p properties in a das3 header"
D=$WORK/efi_eac_spec
if [ -d $D/int ]; then
	$RDR -p cacheTag=HFRL -p real:cacheRes=60s -p stringArray:bands=LFRL,LFRH \
		-p datetimeRange:cacheRange=2025-10-01,2025-10-02 \
		"$D/int/\$Y/\$m/\$Y-\$m-\$dT\$H.d3b" time:2025-10-01T00:00,2025-10-01T00:10 \
		2>/dev/null | $TXT 2>/dev/null | grep -E 'cacheTag|cacheRes|bands|cacheRange' \
		> $WORK/props.txt
	n=$(wc -l < $WORK/props.txt)
	if [ "$n" = "4" ] && grep -q 'type="stringArray" name="bands">LFRL LFRH<' $WORK/props.txt \
		&& grep -q 'units="s">60<' $WORK/props.txt; then
		echo "   4 properties, typed"
	else
		fail "properties, see $WORK/props.txt"
	fi
fi

if [ $nFail -ne 0 ]; then
	echo " Result: FAILED ($nFail)"
	exit 4
fi
echo " Result: PASSED"
exit 0
