# watch

[`watch(1)`](https://man7.org/linux/man-pages/man1/watch.1.html) will periodically invoke a command.

## Operation

1. Invoke the command using [`fork(2)`](https://man7.org/linux/man-pages/man2/fork.2.html) and [`exec(3)`](https://man7.org/linux/man-pages/man3/exec.3.html).
2. Wait `n` seconds. You should also take into account the time spent running the other process.
3. Clear the screen.
4. Repeat

## Command line options

```
watch [-n SECS] COMMAND ARGS...
```

- `--help`
- `-n` amount of seconds
try
```
./watch -n 1 uptime           # system load average ticking every second 
./watch -n 1 ps aux            # full process list refreshing live — very visual
./watch -n 2 ps aux             # same, a bit slower-paced
./watch -n 1 who                # logged-in users
./watch -n 1 cat /proc/loadavg  # the raw file the system itself uses for load
./watch -n 1 date "+%T"          # just the clock ticking
./watch -n 2 ls -la 
touch /tmp/demo1, wait, touch /tmp/demo2
```