# sysbit 🖥️

![Build and Test](https://github.com/iameijaz/sysbit/actions/workflows/build-and-test.yml/badge.svg)

One-command hardware health snapshot for robot onboard computers.

SSH into your Jetson, Pi, or any Linux embedded target and know everything in one line.
CPU load, temperature, memory, disk, and network — coloured by severity, no config needed.

## Why

When something goes wrong on a robot mid-run, you SSH in and need to know what's happening
*now*. `top` and `htop` are verbose. `df`, `free`, `sensors` are separate commands with
ugly output. `sysbit` gives you everything at a glance, designed for a narrow SSH terminal.

## Usage

```bash
sysbit              # full health table
sysbit -c           # one-line compact output
sysbit -j           # JSON (for logging or scripts)
sysbit -w           # watch mode — refresh every 2s
sysbit -w 5         # watch mode — refresh every 5s
sysbit --disk /data # check a different disk path
```

## Output

### Full table (default)
```
sysbit v1.0.0  jetson-orin  aarch64
────────────────────────────────────────
  CPU    23.4%  [####................]  6 cores  load 1.42
  TEMP   61.2°C [############........]  GPU 58.1°C
  MEM    67.8%  [#############.......]  5.4 GB / 8.0 GB
  DISK    34.1% [######..............]  52.3 GB free of 79.3 GB  (/)
  NET
    eth0         up    ↓ 1.2 GB  ↑ 342.1 MB
    wlan0        up    ↓ 45.3 MB ↑ 12.1 MB

  uptime  2d 4h 17m
```

### Compact one-liner
```
CPU:23% TEMP:61°C MEM:68%(5.4 GB/8.0 GB) DISK:34%(52 GB free) NET:eth0(up)
```

### JSON (for logging)
```json
{
  "cpu": { "usage_pct": 23.4, "cores": 6, "load_1m": 1.42 },
  "temp_c": 61.2,
  "memory": { "used_pct": 67.8, "used": 5799788544, "total": 8589934592 },
  "disk": { "used_pct": 34.1, "avail": 56150663168, "total": 85196668928, "path": "/" },
  "network": [
    { "name": "eth0", "up": true, "rx_bytes": 1288490189, "tx_bytes": 358783426 }
  ],
  "uptime_s": 187020
}
```

## Colour thresholds

| Metric | Warning | Critical |
|--------|---------|----------|
| CPU | 70% | 90% |
| Temperature | 70°C | 85°C |
| Memory | 75% | 90% |
| Disk | 80% | 95% |
| Swap | 50% | 80% |

## Hardware support

| Platform | CPU temp | GPU temp | GPU usage |
|----------|----------|----------|-----------|
| NVIDIA Jetson (all) | ✓ | ✓ | ✓ |
| Raspberry Pi | ✓ | — | — |
| x86 (Intel/AMD) | ✓ | — | — |
| Any Linux | ✓ (thermal zones) | — | — |

## Use in robotics

```bash
# Log health every 10s during a run
watch -n 10 sysbit -j >> /var/log/robot_health.log

# One-liner in a launch script to check before starting
sysbit -c

# Pipe JSON to a ROS2 topic (with ros2 topic pub)
sysbit -j | python3 -c "import json,sys; d=json.load(sys.stdin); print(d['temp_c'])"

# Alert if CPU temp is critical
TEMP=$(sysbit -j | python3 -c "import json,sys; print(json.load(sys.stdin).get('temp_c',-1))")
[ $(echo "$TEMP > 85" | bc) -eq 1 ] && echo "CRITICAL: CPU temp ${TEMP}°C"
```

## Installation

```bash
git clone https://github.com/iameijaz/sysbit.git
cd sysbit
make
sudo make install
```

## Requirements

- Linux only (reads `/proc`, `/sys`, thermal zones)
- No external libraries — stdlib + libm only
- Not available for Windows (Linux `/proc` filesystem required)

## License

MIT — see [LICENSE](LICENSE)

---

*Part of the [Verbit](https://github.com/iameijaz) robotics utility toolkit.*
*Related: [netwatch](https://github.com/iameijaz/netwatch) · [ros-kill-all](https://github.com/iameijaz/ros-kill-all) · [urdf-doctor](https://github.com/iameijaz/urdf-doctor) · [inertiagen](https://github.com/iameijaz/inertiagen) · [dmitree](https://github.com/iameijaz/dmitree)*
