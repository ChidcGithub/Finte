# Original 1994 Linux 1.0 a.out fixtures

These stripped i386 `a.out` binaries are taken unmodified from the **SLS
1.05** distribution (April 1994, Linux 1.0 kernel), preserved by the Old
Linux archive:

- `echo-sls-1.05.gz` — `usr/bin/echo` from `sls-1.05/a2/bin.tgz`,
  timestamp 1994-02-20, GNU shellutils 1.8.
- `cal-sls-1.05.gz` — `usr/bin/cal` from `sls-1.05/a2/bin.tgz`,
  timestamp 1994-02-20.
- `hexdump-sls-1.05.gz` — `usr/bin/hexdump` from `sls-1.05/a2/bin.tgz`,
  timestamp 1994-02-20.
- `ld.so-4.5.23.gz`, `libc.so.4.5.23.gz` — the matching 1994 a.out
  dynamic linker and shared libc from `sls-1.05/a4/shlibs.tgz`
  (`lib/ld.so`, `lib/libc.so.4.5.23`).

They are dynamically linked a.out executables: the startup stub calls
`uselib("/lib/ld.so")` and the dynamic linker loads `/lib/libc.so.4` at
its fixed address `0x60000000`. `make aout-test` unpacks them onto an lfc1
disk and runs them in Finte's compatibility-mode Linux 1.0 personality.
