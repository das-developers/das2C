#!/usr/bin/env bash

# The original input dataset was generated using the commands:

# vgr_env
# vgpw_sa_rdr -R /opt/project/voyager/DATA 1 2014-04-02 2014-04-12 > FILE


# make exports MD5SUM; find one when the script is run by hand
if [ -z "$MD5SUM" ]; then
	if   command -v md5sum >/dev/null 2>&1; then MD5SUM="md5sum"
	elif command -v md5    >/dev/null 2>&1; then MD5SUM="md5"
	else echo " Result: FAILED (no md5sum/md5 found)"; exit 5; fi
fi

echo "Testing: Peak Average Seconds Reduction Single YScan"

echo "   exec: cat examples/ex05_vgr_pws_sa_peaks.d2s |  ./$1/das2_bin_peakavgsec 1800 | ./$1/das2_ascii -r 4 -s 3 > $1/ex05_vgr_pws_sa_peaks.d2t"
cat examples/ex05_vgr_pws_sa_peaks.d2s |  ./$1/das2_bin_peakavgsec 1800 | ./$1/das2_ascii -r 4 -s 3 > $1/ex05_vgr_pws_sa_peaks.d2t

if [ "$?" != "0" ]; then
	echo "  Result: FAILED"
	exit 4
fi

echo -n "   exec: cat examples/ex05_vgr_pws_sa_peaks.d2t | ${MD5SUM}"
s1=$(cat examples/ex05_vgr_pws_sa_peaks.d2t | ${MD5SUM})
echo " --> $s1"

if [ "$?" != "0" ]; then
	echo "  Result: FAILED"
	exit 4
fi


echo -n "   exec: cat $1/ex05_vgr_pws_sa_peaks.d2t | ${MD5SUM}"
s2=$(cat $1/ex05_vgr_pws_sa_peaks.d2t | ${MD5SUM})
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
