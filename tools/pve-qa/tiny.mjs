// A tiny Linux that powers itself off when its power button is pressed: the node's own kernel, and busybox as everything else. 20 to 40 s to start without nested KVM;
// what it says on its serial port is in /var/log/tiny-<vmid>.log of its node (tinyReady). A copy restored under another number writes there too.
import { smbiosUuid } from '../../server/src/proxmox.mjs'; import { sleep, until } from './machines.mjs';
const IMAGE = `set -e; [ -s /root/tiny.img ] && exit 0; d=$(mktemp -d); mkdir -p $d/bin $d/dev $d/proc $d/sys; cp /bin/busybox $d/bin/; for l in $(ldd /bin/busybox | grep -o '/[^ ]*'); do mkdir -p $d$(dirname $l); cp $l $d$l; done
cat > $d/init <<'END'
#!/bin/busybox sh
/bin/busybox mount -t devtmpfs dev /dev; /bin/busybox mount -t proc proc /proc; /bin/busybox mount -t sysfs sys /sys
echo "tiny: up $(/bin/busybox cat /sys/class/dmi/id/product_uuid)"
for e in /dev/input/event*; do (/bin/busybox dd if=$e bs=24 count=1 > /dev/null 2>&1; echo "tiny: button"; /bin/busybox poweroff -f) & done
while :; do /bin/busybox sleep 60; done
END
chmod +x $d/init; (cd $d; find . | cpio -o -H newc --quiet | gzip) > /root/tiny.img; rm -r $d`;
export async function tinyLinux(m, vmid, { name = 'tiny-linux', memory = 256, disk = false } = {}) {
  await m.ssh(IMAGE); const kernel = (await m.ssh('ls /boot/vmlinuz-* | tail -1')).trim();
  await m.ssh(`qm create ${vmid} --name ${name} --memory ${memory} --kvm 0 --cpu qemu64 --vga std ${disk ? '--scsi0 local-lvm:1 ' : ''}--args "-serial file:/var/log/tiny-${vmid}.log -kernel ${kernel} -initrd /root/tiny.img -append 'console=ttyS0 quiet'"`);
  return { uuid: smbiosUuid(/^smbios1: (.*)$/m.exec(await m.ssh(`qm config ${vmid}`))[1]), kernel };
}
// Until it hears its power button.
export const tinyReady = async (m, vmid, log = vmid) => { await until(`VM ${vmid} on ${m.id} is up`, async () => (await m.ssh(`grep -c 'tiny: up' /var/log/tiny-${log}.log; qm status ${vmid}`, { allow: true })).match(/^1\b[\s\S]*running/m), { limit: 150_000, every: 1000 }); await sleep(1500); };
