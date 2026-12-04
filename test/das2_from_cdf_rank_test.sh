#!/usr/bin/env bash

# das2_from_cdf -A and -S: rank reduction so a das2 packet can hold arrays
# with more than one coordinate past time.
#
# The input is ex20_tracers_aci.cdf, made earlier in test_cdf: 4 records of
# 47 energies by 16 look directions.  Its energy table sweeps up and then
# back down, so the ascending yTag sort is exercised as well.  The file has
# no fill, that path is not covered here.
#
#   1. The whole array is refused, and the message points at -A and -S.
#   2. -A over look direction matches means computed from das3_from_cdf's
#      CSV, a path that shares none of the reduction code.  yTags ascend.
#   3. -S is the count of positions times -A when nothing is fill.
#   4. Both coordinates removed gives one <y> value per record.
#   5. A coordinate name that is no variable is an error.

BD=$1
f=$BD/ex20_tracers_aci.cdf
sVar=ts2_l1b_aci_flux
sDir=ts2_l1b_aci_ion_velocity_dir
sEn=ts2_l1b_aci_energy
sRng="2026-10-14 2026-10-15"

echo "Testing: das2_from_cdf refuses rank 3 and names the way out"
sOut=$($BD/das2_from_cdf -n $f $sVar 2>/dev/null | grep "(refused)")
if [[ "$sOut" != *"-A or -S"*"$sEn, $sDir"* ]]; then
	echo " Result: FAILED (got: $sOut)"; exit 4
fi
echo " Result: PASSED"
echo

echo "Testing: das2_from_cdf -A against means from das3_from_cdf | das3_csv"
# Reference: long form rows of time;energy;direction;flux, 47*16 per record.
# One line per record, means in order of ascending energy.
$BD/das3_from_cdf -l error $f $sVar | $BD/das3_csv -r 9 | awk -F';' '
	$2 == "\"values\"" {
		iRec = int(n / 752); ++n
		k = iRec SUBSEP ($4 + 0)
		sum[k] += $6; cnt[k] += 1
	}
	END {
		for(k in sum){ split(k, a, SUBSEP); printf "%d %.9e %.4e\n", a[1], a[2], sum[k] / cnt[k] }
	}' | sort -k1,1n -k2,2g | awk '
	$1 != iRec { if(NR > 1) print s; s = ""; iRec = $1 }
	{ s = s " " $3 }
	END { print s }' > $BD/ex20_rank_ref.txt

$BD/das2_from_cdf -l error -c dir:$sDir -A dir $f $sRng $sVar | $BD/das2_ascii -r 9 > $BD/ex20_rank_avg.d2t
if [ "$?" != "0" ]; then echo " Result: FAILED (das2_from_cdf -A errored)"; exit 4; fi

grep '^:01:' $BD/ex20_rank_avg.d2t | awk '{
	s = ""; for(i = 2; i <= NF; ++i) s = s sprintf(" %.4e", $i); print s }' > $BD/ex20_rank_avg.txt

if [ $(wc -l < $BD/ex20_rank_ref.txt) -ne 4 ] || ! diff -q $BD/ex20_rank_ref.txt $BD/ex20_rank_avg.txt > /dev/null; then
	echo " Result: FAILED ($BD/ex20_rank_avg.txt differs from $BD/ex20_rank_ref.txt)"; exit 4
fi

# yTags in the header ascend
sTags=$(tr '\n' ' ' < $BD/ex20_rank_avg.d2t | grep -o 'yTags="[^"]*"' | tr -d '"' | sed 's/yTags=//' | tr ',' '\n')
if [ "$(echo "$sTags" | grep -c .)" != "47" ] || ! echo "$sTags" | sort -g -c 2>/dev/null; then
	echo " Result: FAILED (47 ascending yTags expected)"; exit 4
fi
if ! grep -q "averagedOver=\"$sDir (16 values)\"" $BD/ex20_rank_avg.d2t; then
	echo " Result: FAILED (no averagedOver property)"; exit 4
fi
echo " Result: PASSED"
echo

echo "Testing: das2_from_cdf -S is 16 times -A on a file with no fill"
sBad=$(paste \
	<($BD/das2_from_cdf -l error -S $sDir $f $sRng $sVar | $BD/das2_ascii -r 9 | grep '^:01:') \
	<(grep '^:01:' $BD/ex20_rank_avg.d2t) | awk '{
		n = NF / 2
		for(i = 2; i <= n; ++i){
			r = $i / (16 * $(i + n)) - 1
			if((r > 1e-6)||(r < -1e-6)) ++nBad
		}
	}
	END { print (NR == 4) ? nBad + 0 : "rows" }')
if [ "$sBad" != "0" ]; then echo " Result: FAILED ($sBad)"; exit 4; fi
echo " Result: PASSED"
echo

echo "Testing: das2_from_cdf -A over both coordinates gives a <y> plane"
$BD/das2_from_cdf -l error -A $sEn,$sDir $f $sRng $sVar | $BD/das2_ascii -r 6 > $BD/ex20_rank_y.d2t
n=$(grep '^:01:' $BD/ex20_rank_y.d2t | awk 'NF == 2' | wc -l)
if [ $n -ne 4 ] || ! grep -q '<y name' $BD/ex20_rank_y.d2t || grep -q '<yscan' $BD/ex20_rank_y.d2t; then
	echo " Result: FAILED (see $BD/ex20_rank_y.d2t)"; exit 4
fi
echo " Result: PASSED"
echo

echo "Testing: das2_from_cdf -A with a name that is no variable"
$BD/das2_from_cdf -l critical -A no_such_coord $f $sRng $sVar > /dev/null 2>&1
if [ "$?" == "0" ]; then echo " Result: FAILED (exit status 0)"; exit 4; fi
echo " Result: PASSED"
echo

exit 0
