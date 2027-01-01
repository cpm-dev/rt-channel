# Preparing the Pi for measurement

For a Raspberry Pi 4 or 5 with 64-bit Raspberry Pi OS. **These steps have not been tried on a Pi yet.**
They need reboots and slow the machine down while measuring, so don't use a Pi that is doing another job.

Keep a copy of the boot files before changing them:

```bash
sudo cp /boot/firmware/cmdline.txt /boot/firmware/cmdline.txt.orig
sudo cp /boot/firmware/config.txt /boot/firmware/config.txt.orig
```

## 1. Tools and build

```bash
sudo apt install -y git cmake g++ stress-ng python3-numpy python3-matplotlib
cmake -B build && cmake --build build -j4
sudo ctest --test-dir build --output-on-failure
```

Tested with GCC 13; the code needs C++23 `<expected>`. `failure_modes` must say Passed, not Skipped: skipped
means the producer couldn't get real-time scheduling, and nothing below would work.

## 2. Baseline: stock kernel, no isolated CPU

Check that `cat /sys/devices/system/cpu/isolated` prints an empty line, then try a short run first:

```bash
sudo scripts/run_experiment.sh none 10 1
```

Move or delete that result, then run each configuration in full (about 30 minutes each):

```bash
sudo scripts/run_experiment.sh none
sudo scripts/run_experiment.sh cgroup
```

If `cgroup` can't enable the `cpu` controller, check that `cat /sys/fs/cgroup/cgroup.controllers` lists it.

## 3. Dedicated core

`cmdline.txt` must stay a single line. Append to it, separated by a space:

```
isolcpus=3 nohz_full=3 rcu_nocbs=3
```

Reboot. `/sys/devices/system/cpu/isolated` must now print `3`. `nohz_full` and `rcu_nocbs` only work if
the kernel was built with them; without them the CPU is isolated but still gets a timer tick. Check with
`cat /sys/devices/system/cpu/nohz_full`, and say in the write-up which case you measured.

```bash
sudo scripts/run_experiment.sh dedicated
```

To undo: restore `cmdline.txt.orig` and reboot.

## 4. PREEMPT_RT kernel

See whether your release packages one:

```bash
apt-cache search linux-image | grep -- -rt
```

If it lists none for your model, build one with `CONFIG_PREEMPT_RT=y` by following the
[official kernel guide](https://www.raspberrypi.com/documentation/linux/kernel/building.html). Install it
under its own file name and select it with `kernel=` in `config.txt`, so the stock kernel stays bootable.

After booting it, `cat /sys/kernel/realtime` must print `1`. Move the stock-kernel results to another
folder, then repeat steps 2 and 3.
