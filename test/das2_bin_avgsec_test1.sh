#!/usr/bin/env bash

# The original input dataset was generated using the command:

# /opt/project/cassini/SunOS.sparc/bin/rpws_lr_das2rdr.sh  \
#   '2013-05-21T02:00:00.000Z' '2013-05-21T14:00:00.000Z' '-lfdr ExEw \
#   -mfdr ExEw -mfr 13ExEw -hfr ABC12EuEvEx -n hfr_snd -n lp_rswp \
#   -n bad_data -n dpf_zero -n mfdr_mfr2 -n mfr3_hfra -n hf1_hfrc -a 
#   -b 30 -bgday'


# Since das1ToDas2 outputs native endian streams, we have to run the
# output through toAscii to compare output in a platform neutral manner.
# We could start using platform specific comparison sets but that sounds
# like asking for trouble.


# make exports MD5SUM; find one when the script is run by hand
if [ -z "$MD5SUM" ]; then
	if   command -v md5sum >/dev/null 2>&1; then MD5SUM="md5sum"
	elif command -v md5    >/dev/null 2>&1; then MD5SUM="md5"
	else echo " Result: FAILED (no md5sum/md5 found)"; exit 5; fi
fi

echo "Testing: Bin Avgerage Seconds Reduction Single YScan"

echo "   exec: cat examples/ex06_cassini_rpws_redef.d2s |  ./$1/das2_bin_avgsec 300 | ./$1/das2_ascii -r 4 -s 3 > $1/ex06_cassini_rpws_redef.d2t"
cat examples/ex06_cassini_rpws_redef.d2s |  ./$1/das2_bin_avgsec 300 | ./$1/das2_ascii -r 4 -s 3 > $1/ex06_cassini_rpws_redef.d2t

if [ "$?" != "0" ]; then
	echo "  Result: FAILED"
	exit 4
fi

echo -n "   exec: cat examples/ex06_cassini_rpws_redef.d2t | ${MD5SUM}"
s1=$(cat examples/ex06_cassini_rpws_redef.d2t | ${MD5SUM})
echo " --> $s1"

if [ "$?" != "0" ]; then
	echo "  Result: FAILED"
	exit 4
fi


echo -n "   exec: cat $1/ex06_cassini_rpws_redef.d2t | ${MD5SUM}"
s2=$(cat $1/ex06_cassini_rpws_redef.d2t | ${MD5SUM})
echo " --> $s2"

if [ "$?" != "0" ]; then
	echo "  Result: FAILED"
	exit 4
fi


if [ "$s1" != "$s2" ] ; then
	echo " Result: FAILED"
	echo
	exit 4
fi

echo " Result: PASSED"
echo
exit 0
