# tools/linux/vkd3d_hlsl_test.sh <dir>: compile every <hash>.vs.hlsl / <hash>.ps.hlsl (SCDA_DUMP_HLSL output)
# with vkd3d-compiler to DXBC TPF; prints failures and a count. VS files get SCDA_VERTEX like CompileHlsl.
C=~/deps/prefix/bin/vkd3d-compiler; dir=$1; ok=0; bad=0; out=$(mktemp -d)
for f in "$dir"/*.hlsl; do
  case "$f" in *.vs.hlsl) p=vs_5_0; src=$(printf '#define SCDA_VERTEX 1\n'; cat "$f");; *) p=ps_5_0; src=$(cat "$f");; esac
  if printf '%s\n' "$src" | $C -x hlsl -b dxbc-tpf -p $p -o $out/o.dxbc - > $out/log 2>&1; then ok=$((ok+1)); else bad=$((bad+1)); echo "FAIL $(basename $f): $(grep -m1 -i error $out/log)"; fi
done
echo "ok $ok fail $bad"; rm -rf $out
