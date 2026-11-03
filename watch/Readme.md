<!-- SPDX-License-Identifier: MIT -->

# watch

Unix [`watch(1)`](https://man7.org/linux/man-pages/man1/watch.1.html) will periodically invoke a command.
My watch version sleeps full interval between runs; doesn't care child's execution time.

## Building

Tested on: Ubuntu 24.04 (needs `getopt_long`, so GNU/Linux).

```sh
make
```

## Running

```sh
./watch [-n SECS] COMMAND [ARGS...]
```

- `-n SECS`        seconds to wait between runs (default: 2)
- `-h`, `--help`   show help and exit

Example:

```sh
./watch -n 1 date
```


## Design notes

- `runcmd.c` / `runcmd.h` fork + exec + wait separate from argument parsing and main loop in `watch.c`.
- Screen wiping with raw ANSI escape sequence
  `\033[2J\033[H`, sent with `write()` instead of `printf()` so it is
  not held back by `printf`'s line buffering.

## License

MIT [LICENSE](LICENSE).