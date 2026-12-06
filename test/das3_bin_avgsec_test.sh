#!/usr/bin/env bash

# das3_bin_avgsec regression tests.
#
# The main check holds das3_bin_avgsec to das2_bin_avgsec: the Juno Waves
# survey example is reduced to 60 s bins by each program (the das2 result is
# the existing gold, ex09_juno_waves_survey.avg60.d2t) and both are printed
# with das3_csv.  das2_bin_avgsec starts bins at the first record, 0.4 s after
# midnight here, so -b puts das3_bin_avgsec's bins in the same place.  The
# input values are 4 digit text, so averages may differ in the
# last digit, rows are compared with a relative tolerance.  The other checks
# are structural: a waveform that fits in a bin collapses to one value,
# vectors take every statistic, das2 input and text values are refused, and
# a record that arrives after its bin closed needs -w.
#
# Drafted by Claude Opus 5.5, filed by Chris Piker.

BD=$1
PROG=$BD/das3_bin_avgsec
UP=$BD/das3_from_das2
CSV=$BD/das3_csv
INFO=$BD/das3_info
EX=examples

fail(){ echo " Result: FAILED ($1)"; exit 4; }

f=ex09_juno_waves_survey
echo "Testing: das3_bin_avgsec against das2_bin_avgsec, $f 60 s"
BEG=2017-01-01T00:00:00.4
echo "   exec: $UP < $EX/$f.d2t | $PROG -b $BEG 60 | $CSV"
$UP < $EX/$f.d2t 2>/dev/null | $PROG -b $BEG 60 2>/dev/null | $CSV 2>/dev/null \
	| grep ';"values";' | sort > $BD/${f}_d3avg.csv
[ "${PIPESTATUS[1]}" = "0" ] || fail "das3_bin_avgsec errored"
$UP < $EX/$f.avg60.d2t 2>/dev/null | $CSV 2>/dev/null \
	| grep ';"values";' | sort > $BD/${f}_d2avg.csv

n1=$(wc -l < $BD/${f}_d3avg.csv)
n2=$(wc -l < $BD/${f}_d2avg.csv)
echo "   rows: das3_bin_avgsec $n1, das2_bin_avgsec $n2"
if [ "$n1" = "0" ] || [ "$n1" != "$n2" ]; then fail "row counts differ"; fi

nBad=$(paste -d'|' $BD/${f}_d3avg.csv $BD/${f}_d2avg.csv | awk -F'|' '
	{
		na = split($1, a, ";"); nb = split($2, b, ";")
		if((na != nb) || (a[1] != b[1]) || (a[3] != b[3])){ bad++; next }
		for(i = 4; i <= na; ++i){
			d = a[i] - b[i]; if(d < 0) d = -d
			m = (b[i] < 0) ? -b[i] : b[i]
			if(d > 2e-3*m) bad++
		}
	}
	END { print bad + 0 }')
echo "   rows outside tolerance: $nBad"
[ "$nBad" = "0" ] || fail "values differ from das2_bin_avgsec"
echo " Result: PASSED"
echo

f=ex07_cassini_rpws_wbr
echo "Testing: das3_bin_avgsec waveform collapse, $f 1 s with -r -s"
$UP < $EX/$f.d2s 2>/dev/null | $PROG -r -s 1 2>/dev/null | $INFO > $BD/${f}_avg.info 2>/dev/null
[ "$?" = "0" ] || fail "output did not parse"
grep -q "| i:1 |" $BD/${f}_avg.info  || fail "expected one rank 1 record"
for role in min max std_dev; do
	grep -q "Var: $role" $BD/${f}_avg.info || fail "no $role variable"
done
echo " Result: PASSED"
echo

f=ex11_juno_fgm_scse
echo "Testing: das3_bin_avgsec vector statistics, $f.d3t 300 s with -r -s -c"
$PROG -r -s -c 300 < $EX/$f.d3t 2>/dev/null | $INFO > $BD/${f}_avg.info 2>/dev/null
[ "$?" = "0" ] || fail "output did not parse"
for role in min max std_dev count; do
	grep -q "Var: $role" $BD/${f}_avg.info || fail "no $role variable"
done
echo " Result: PASSED"
echo

echo "Testing: das3_bin_avgsec refuses das2 input"
$PROG 60 < $EX/ex09_juno_waves_survey.d2t > /dev/null 2>&1
[ "$?" != "0" ] || fail "das2 input was accepted"
echo " Result: PASSED"
echo

echo "Testing: das3_bin_avgsec refuses text values"
for f in ex21_tracers_cdpu_status.d3b ex45_free_text.d3t; do
	$PROG 60 < $EX/$f > /dev/null 2>&1
	[ "$?" != "0" ] || fail "text values in $f were accepted"
done
echo " Result: PASSED"
echo

f=test/streams/das3_out_of_order.d3t
echo "Testing: das3_bin_avgsec late records, $f"
$PROG 60 < $f > /dev/null 2>&1
[ "$?" != "0" ] || fail "a record after its bin closed was accepted"
sOut=$($PROG -w 10 60 < $f 2>/dev/null | $CSV 2>/dev/null | grep ';"values";' | cut -d';' -f4 | tr -d '\r' | tr '\n' ' ')
echo "   -w 10 bins: $sOut"
[ "$sOut" = "2.3329999e+00 4.0000000e+00 " ] || fail "late record not binned by -w"
echo " Result: PASSED"
echo

exit 0
