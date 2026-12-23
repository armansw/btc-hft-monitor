#!/bin/bash
# Keep Linux off the two CPUs that `mm ... --low-latency E,N` occupies. Ubuntu with GRUB, as root, then reboot.
#   mm/deploy/low-latency.sh 2,3     reserve CPUs 2 and 3
#   mm/deploy/low-latency.sh off     undo
set -euo pipefail
cfg=/etc/default/grub.d/99-mm-low-latency.cfg
want=${1:?usage: low-latency.sh E,N or off}
if [ "$want" = off ]; then
  rm -f "$cfg"
  update-grub
  ! systemctl cat irqbalance >/dev/null 2>&1 || systemctl enable irqbalance
  echo "Undone. Reboot to apply."
  exit
fi
[[ $want =~ ^([0-9]+),([0-9]+)$ ]] && [ "${BASH_REMATCH[1]}" != "${BASH_REMATCH[2]}" ] || { echo "two different CPUs, such as 2,3" >&2; exit 1; }
n=$(nproc --all)
[ "$n" -ge 4 ] || { echo "needs at least 4 CPUs, this machine has $n" >&2; exit 1; }
rest=
for ((i = 0; i < n; i++)); do case ",$want," in *",$i,"*) ;; *) rest+=${rest:+,}$i ;; esac; done
for c in ${want//,/ }; do
  [ "$c" -gt 0 ] && [ "$c" -lt "$n" ] || { echo "CPU $c: must be 1 to $((n - 1)). Linux needs CPU 0" >&2; exit 1; }
  echo "CPU $c shares a physical core with: $(cat /sys/devices/system/cpu/cpu"$c"/topology/thread_siblings_list 2>/dev/null || echo unknown)"
done
mkdir -p "${cfg%/*}"
# isolcpus: no other programs. nohz_full, rcu_nocbs: no timer ticks and kernel chores where the kernel supports it.
# irqaffinity: network and disk interrupts go to the other CPUs.
echo "GRUB_CMDLINE_LINUX_DEFAULT=\"\$GRUB_CMDLINE_LINUX_DEFAULT isolcpus=managed_irq,domain,$want nohz_full=$want rcu_nocbs=$want irqaffinity=$rest\"" > "$cfg"
update-grub
# It would spread interrupts over all CPUs again.
! systemctl cat irqbalance >/dev/null 2>&1 || systemctl disable irqbalance
echo "Written to $cfg. Reboot, then check: cat /sys/devices/system/cpu/isolated"
