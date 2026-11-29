#!/bin/sh
# Runs inside the build container (see build.sh / build.bat): exe/mbwr_pc.exe -> output/mwr.nro.
set -eu
cd /work
EXE=$(ls exe/*.[eE][xX][eE] 2>/dev/null | head -1 || true)
[ -n "$EXE" ] || { echo "ERROR: put your mbwr_pc.exe into the exe folder first."; exit 1; }
echo "exe: $EXE"

SUM=$(sha256sum "$EXE" | cut -d' ' -f1)
case "$SUM" in
  2201ca36b9f5b8fd0e0b201b5dfcf0e666a3e73880148f654878f1eb55843802) echo "exe: version 1.1.7 (Computer Bild), tested" ;;
  84675509688c95dac83e9fded4cbe07f57f6372125436c646d308c9b801f20b8) echo "exe: version 1.1.6 (no-CD), tested" ;;
  *) echo "WARNING: this mbwr_pc.exe is not one of the tested versions (sha256 $SUM)."
     echo "         The build continues, but the result may not work." ;;
esac

# parallel jobs: about 2 GB of memory each
MEM_GB=$(awk '/MemTotal/ {print int($2 / 1048576)}' /proc/meminfo)
JOBS=${JOBS:-$(( MEM_GB / 2 ))}
[ "$JOBS" -ge 1 ] || JOBS=1
[ "$JOBS" -le "$(nproc)" ] || JOBS=$(nproc)
echo "using $JOBS parallel jobs (${MEM_GB} GB memory)"

mkdir -p out/recomp output
echo "[1/4] finding the game's functions"
python3 tools/mwr/discover.py "$EXE" | tail -1
echo "[2/4] translating them to C++"
python3 tools/recomp.py --exe "$EXE" --shards 32 > out/recomp.log 2>&1 || { tail -20 out/recomp.log; exit 1; }
grep -a "__ftol2" out/recomp.log || true
python3 tools/gen_import_table.py --exe "$EXE"
python3 tools/gen_com_tables.py > /dev/null
python3 tools/gen_d3d9_caps.py > /dev/null
echo "#define MWR_EXE_SIZE $(stat -c %s "$EXE")" > out/recomp/exe_info.h
echo "[3/4] compiling for the Switch 2 (this takes a while)"
make -C port/switch2/mwr -j"$JOBS" LTO_JOBS="$JOBS" > out/make.log 2>&1 || { grep -a -m20 -E "error|Error" out/make.log; exit 1; }
echo "[4/4] done"
cp out/switch2/mwr.nro output/mwr.nro
ls -la output/mwr.nro
