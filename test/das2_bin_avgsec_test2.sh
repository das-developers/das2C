#!/usr/bin/env bash

# This test sample if from the Juno Magentometer data reader

# /opt/project/juno/bin/centos5.x86_64/waves_invoke.sh \
#  fgm_pds_miscrdr --das2times=scet 2014-04-08T00:15 2014-04-08T00:30


# make exports MD5SUM; find one when the script is run by hand
if [ -z "$MD5SUM" ]; then
	if   command -v md5sum >/dev/null 2>&1; then MD5SUM="md5sum"
	elif command -v md5    >/dev/null 2>&1; then MD5SUM="md5"
	else echo " Result: FAILED (no md5sum/md5 found)"; exit 5; fi
fi

echo "Testing: Bin Avgerage Seconds Reduction X-Multi-Y"

echo "   exec: cat examples/ex11_juno_fgm_scse.d2s |  ./$1/das2_bin_avgsec 10 | ./$1/das2_ascii -r 4 -c > $1/ex11_juno_fgm_scse.d2t"
cat examples/ex11_juno_fgm_scse.d2s |  ./$1/das2_bin_avgsec 10 | ./$1/das2_ascii -r 4 -c > $1/ex11_juno_fgm_scse.d2t

if [ "$?" != "0" ]; then
	echo "  Result: FAILED"
	exit 4
fi

echo -n "   exec: cat examples/ex11_juno_fgm_scse.d2t | ${MD5SUM}"
s1=$(cat examples/ex11_juno_fgm_scse.d2t | ${MD5SUM})
echo " --> $s1"

if [ "$?" != "0" ]; then
	echo "  Result: FAILED"
	exit 4
fi


echo -n "   exec: cat $1/ex11_juno_fgm_scse.d2t | ${MD5SUM}"
s2=$(cat $1/ex11_juno_fgm_scse.d2t | ${MD5SUM})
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
