#!/usr/bin/env bash

# das3_cache_rdr and das3_bin_avgsec on a small saved cache, no network.
#
# test/cache/efi_hsk holds three one minute blocks of TRACERS-2 l2/efi_hsk,
# 2025-10-01 00:00 to 00:03, fetched one block at a time with das_fetch and
# saved as das3 text.  The gold, test/cache/efi_hsk_sub.d3t, is a single
# server fetch of 00:00:30 to 00:02:30 put through das3_text.  Reading that
# range from the cache trims both edge blocks and passes the middle one
# through, and das3 text blocks pass through as text, so the output must
# match the gold byte for byte.  The merged stream is then reduced with
# das3_bin_avgsec, which must exit 0 and give a readable stream; float
# results are not compared.  Last, a template with an unknown extension is
# refused.
#
# windows.mak test_main and the CTest list run the same checks.  The network
# version, with more sources and das2 caches, is das3_cache_rdr_net_test.sh.

BD=$1
RDR=$BD/das3_cache_rdr
AVG=$BD/das3_bin_avgsec
INFO=$BD/das3_info

TPLT='test/cache/efi_hsk/$Y/$m/$Y-$m-$dT$H$M.d3t'
RANGE=time:2025-10-01T00:00:30,2025-10-01T00:02:30
OUT=$BD/efi_hsk_sub.d3t

fail(){ echo " Result: FAILED ($1)"; exit 4; }

echo "Testing: das3_cache_rdr, three text blocks, both edges trimmed"
echo "   exec: $RDR '$TPLT' $RANGE"
$RDR "$TPLT" $RANGE > $OUT 2>/dev/null || fail "das3_cache_rdr errored"
cmp $OUT test/cache/efi_hsk_sub.d3t || fail "$OUT differs from test/cache/efi_hsk_sub.d3t"
echo "   same as test/cache/efi_hsk_sub.d3t"

echo "Testing: das3_bin_avgsec 10 on the merged stream"
$AVG 10 < $OUT > $BD/efi_hsk_sub_b10.d3b 2>/dev/null || fail "das3_bin_avgsec errored"
$INFO -q $BD/efi_hsk_sub_b10.d3b || fail "das3_info can't read the reduced stream"

echo "Testing: das3_cache_rdr refuses an unknown extension"
if $RDR 'test/cache/efi_hsk/$Y/$m/$Y-$m-$dT$H$M.dat' $RANGE > /dev/null 2>&1; then
	fail "TEMPLATE ending in .dat was accepted"
fi

echo " Result: PASSED"
exit 0
