# tools/linux/run_headless.sh <seconds> [env...]: headless Linux boot from ~/scda-run (ext4 copy of _install/game)
cd ~/scda-run; cp ~/SCDA-Recomp/build-linux/scda .
mkdir -p la; t=$1; shift
env LOCALAPPDATA=$HOME/scda-run/la SCDA_HEADLESS=1 "$@" timeout -s INT $t ./scda > out.txt 2> err.txt; echo "exit $?"
wc -l scda.log; grep -c "" err.txt
