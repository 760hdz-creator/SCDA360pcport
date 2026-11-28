# tools/linux/run_window.sh <seconds> [env...]: windowed Linux run from ~/scda-run (WSLg, Vulkan via DXVK).
# Settings: ~/scda-run/test.ini (Monitor=1: second display). Frame dumps land in ~/scda-run.
cd ~/scda-run; cp ~/SCDA-Recomp/build-linux/scda .
mkdir -p la; [ -f test.ini ] || printf '[Display]\nMode=windowed\nScale=1\nMonitor=1\n' > test.ini
t=$1; shift
env LOCALAPPDATA=$HOME/scda-run/la SCDA_SETTINGS=$HOME/scda-run/test.ini DXVK_WSI_DRIVER=SDL3 DXVK_LOG_PATH=$HOME/scda-run "$@" timeout -s INT $t ./scda > out.txt 2> err.txt; echo "exit $?"
