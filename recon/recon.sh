#!/bin/sh
# Phase 0 recon: characterize the BeagleV Fire micro-architecture.
# Run ON THE BOARD (not on Windows):  sh recon.sh 2>&1 | tee recon_output.txt
set -u

echo "================ CPU / cores ================"
lscpu 2>/dev/null || echo "(lscpu missing)"
echo
echo "---- /proc/cpuinfo (isa / model / uarch) ----"
grep -E 'processor|isa|model|uarch|mvendorid|marchid' /proc/cpuinfo

echo
echo "================ Cache topology ================"
for c in /sys/devices/system/cpu/cpu[0-9]*/cache/index*; do
  [ -d "$c" ] || continue
  echo "--- $c"
  for f in level type size ways_of_associativity coherency_line_size \
           number_of_sets shared_cpu_list; do
    if [ -r "$c/$f" ]; then printf "  %-22s %s\n" "$f:" "$(cat "$c/$f")"; fi
  done
done

echo
echo "================ Kernel / hugepages ================"
uname -a
echo "---- hugepages ----"
grep -i huge /proc/meminfo 2>/dev/null
ls -l /dev/hugepages 2>/dev/null || echo "(no /dev/hugepages)"

echo
echo "================ CPU frequency / governor ================"
for g in /sys/devices/system/cpu/cpu[0-9]*/cpufreq/scaling_governor; do
  [ -r "$g" ] && printf "  %s = %s\n" "$g" "$(cat "$g")"
done 2>/dev/null
grep -i mhz /proc/cpuinfo 2>/dev/null

echo
echo "================ Tools present? ================"
for t in gcc cc make taskset docker lxc-create perf python3; do
  if command -v "$t" >/dev/null 2>&1; then
    printf "  OK   %s -> %s\n" "$t" "$(command -v "$t")"
  else
    printf "  MISS %s\n" "$t"
  fi
done

echo
echo "================ pagemap readable? (for L2 phys addrs later) ================"
if [ -r /proc/self/pagemap ]; then echo "  /proc/self/pagemap readable"; else echo "  /proc/self/pagemap NOT readable (may need root / kernel allows)"; fi

echo
echo "================ done ================"
