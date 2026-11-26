# batt_monitor

`batt_monitor` reads the BeagleBone ADC, classifies the robot battery, and is
the single owner of low-voltage shutdown policy. It publishes an atomic JSON
snapshot at `/run/batt_status.json` for Robot Link, OLED displays, dashboards,
and other consumers.

## Hardware

The pack feeds the BeagleBone Blue's DC jack, and the Blue's own 47k/4.7k
divider brings it to **AIN5** (nominal ratio 11.0). The installed divider is
calibrated against a meter: **11.2702** on this robot (2026-09-21: 11.00 V at the
pack read 10.736 V at the nominal ratio, -2.4 %, within the 5 % resistors). It
is a single-point trim of the ratio, not an offset. Re-trim with:

```bash
batt_monitor --channel 5 --calibrate 12.00      # the voltage your meter reads now
```

and put the printed `--divider` value into `/etc/default/batt_monitor`.

For a 3S pack the thresholds are warning 10.5 V, low 9.9 V, critical 9.6 V
(3.50 / 3.30 / 3.20 V per cell, scaled by `--cells`).

## Services

Two systemd units are provided:

- `batt_check.service` takes one early boot reading and publishes it. It does
  not shut down because Robot Link and the Pi may not be available yet.
- `batt_monitor.service` watches continuously and owns coordinated runtime
  shutdown. With `setup-bone.sh` it is started by `batt_monitor.timer` three
  minutes after boot (a recovery window: a low pack at power-on does not shut
  the Bone down before you can reach it), so the unit itself shows `static`.

The watch service enables shutdown by default through
`/etc/default/batt_monitor`. Its default policy is:

- sample every 10 seconds
- require three critical samples
- permit the first critical sample to trigger when voltage has remained below
  the warning threshold for at least two hours and fallen at least 0.30 V
- publish a unique shutdown event
- wait 15 seconds for Robot Link to halt the Pi
- halt the Bone

The RoboClaw retains its own independent undervoltage protection.

## Status interface

Normal status resembles:

```json
{"voltage":10.757,"status":"ok","shutdown_enabled":1,"critical_samples":0,"shutdown_requested":0,"shutdown_event":0,"updated":1790000000}
```

When shutdown commits, `shutdown_requested` becomes `1` and
`shutdown_event` receives a timestamp. `robot-link-boned` forwards each new
event to the Pi exactly once. Consumers must reject a stale status file.

## Build and install

On the Bone, the supported install is the setup script. It builds, runs the
policy tests, installs the binary, writes `/etc/default/batt_monitor` (saving
the old one as `/etc/default/batt_monitor.previous`), and sets up the boot check
and the three-minute timer:

```bash
sudo ~/batt_monitor/setup-bone.sh install
sudo ~/batt_monitor/setup-bone.sh status
sudo ~/batt_monitor/setup-bone.sh disable     # stop timer + watcher, keep the boot check
sudo ~/batt_monitor/setup-bone.sh enable      # timer back, watcher now
systemctl list-timers batt_monitor.timer --all --no-pager
sudo cat /run/batt_status.json
```

`setup-bone.sh install` writes its own AIN5 / 11.2702 settings every time; a
re-trimmed divider has to go into the script too, or it is replaced on the next
install (the previous file is kept as `.previous`).

`make install` still exists but **enables the watch service directly, bypassing
the timer**, and installs `batt_monitor.env.example` only if no config exists.
Do not mix the two on one board.

### From the Mac

The tree lives in git on the Mac and is rsynced to `~/batt_monitor` on the Bone
(`boneblue-0`):

```bash
make sync            # rsync sources to the Bone
make remote          # sync + build there
make print           # sync, build, print one reading
make log             # tail /var/log/batt_monitor.log
make status          # service state + /run/batt_status.json
make test            # policy tests, on the Mac
```

`make remote-install` runs `sudo make install` on the Bone -- the path that
bypasses the timer. Prefer `make sync` followed by
`sudo ~/batt_monitor/setup-bone.sh install` on the Bone.

## Options

```text
--check                 publish one reading and exit
--watch                 monitor continuously
--print                 print one voltage and exit
--calibrate V           read the ADC against a known input of V volts and
                        print the divider that makes the reading match
--shutdown              enable coordinated shutdown
--interval S            watch interval
--confirm-samples N     critical readings required, minimum 2
--trend-hours H         continuous warning/low duration for fast confirmation
--trend-drop V          required net drop across the trend window
--shutdown-grace S      delay before Bone shutdown
--warning V             warning threshold
--low V                 low threshold
--critical V            critical threshold
--cells N               scale default thresholds
--divider R             calibrated divider ratio
--channel N             ADC channel
--speak                 announce level changes out loud through robot-link
--speak-socket P        robot-link Bone socket (default /run/robot-link/bone.sock)
```

## Spoken alarm

The Bone has the ADC and the Pi has the speaker, so `--speak` sends one JSON
line to robot-link's Bone socket (`{"op":"speak","text":...}`) and the Pi says
it. What it says is decided by attention, not by volts:

| Level | Announced |
|---|---|
| warning | once, on the way in |
| low | on the way in, then every 60 s while it stays there |
| critical | on the way in, then every 20 s — the shutdown is coming, and this is the time to put the robot down somewhere sensible |
| recovered | once, when a fresh pack brings it back |

Warning is deliberately a single announcement: it is reached on nearly every
run of a nearly-empty pack, and a voice that cries wolf at the first sag is a
voice you stop hearing.

Nothing about this can hold up the monitor. The socket is opened with short
timeouts and the line is sent with `MSG_NOSIGNAL`, so robot-link being down,
the Pi being off, or the daemon restarting mid-write costs one lost
announcement rather than a missed shutdown. A transition that could not be
delivered is retried on the next sample rather than being marked as spoken.

Test it without draining a pack:

```bash
sudo robot-linkctl speak "Battery low. 10.2 volts."     # the path itself
batt_monitor --check --speak --warning 99 --low 99      # the policy, once
```

## Findings and gotchas

- **`write()` to the robot-link socket can kill the monitor.** If the daemon
  closes while an announcement is going out — a restart, a crash, a `stop` —
  a plain write raises SIGPIPE, whose default action is fatal. The monitor has
  to outlive anything it talks to, so the alarm uses
  `send(..., MSG_NOSIGNAL)`. Caught by `tests/test_speak.c`, which kills the
  fake daemon mid-conversation on purpose.

- **Two copies of this repo drifted apart.** The Mac had the AIN5/`--calibrate`
  work uncommitted while the Bone had committed and pushed the coordinated
  shutdown policy. Fetch before editing on either side; the version without
  `shutdown_event` silently breaks Pi shutdown.
- **Timing on shutdown is tight.** After the event, robot-link starts the Pi's
  shutdown within ~1 s, after its own 5 s delay, and a Pi 5 needs ~5-10 s more
  to power off -- most of the 15 s grace. If the Bone halting ever cuts the Pi's
  power, raise `--shutdown-grace` (30) or lower `ROBOT_LINK_PI_SHUTDOWN_DELAY`.
- **The boot check publishes once; the watcher starts three minutes later.** In
  between, the reading ages past consumers' 120 s staleness limit, so the OLEDs
  show `BATT stale` for roughly the second and third minute after boot. That is
  expected.
- **The watcher's trend history is in memory** and starts over on restart.
- **Writes are atomic** (temp file + rename). Keep it that way: robot-link and
  balance_bot both read this file, and a half-written one used to be able to
  stop robot-link's battery loop.
- **Test the shutdown chain without draining the pack** by writing a fake event
  on the Bone (not with the robot armed; balance_bot reads the file too):
  `echo '{"voltage":9.5,"status":"critical","shutdown_requested":1,"shutdown_event":999001}' | sudo tee /run/batt_status.json`
  -- robot-link logs the forward and the Pi schedules its shutdown. The watcher
  overwrites the file on its next sample and the Bone does not shut down.
- **The committed `batt_monitor` binary is a Mac build** (Mach-O); it is
  excluded from the rsync and rebuilt on the Bone.

## Safety

Software shutdown is not hardware undervoltage protection. The Pi currently
receives an orderly Linux shutdown request but the Bone cannot remove Pi power
electrically. Battery and motor hardware protections remain necessary.
