# Cross-Binary Hotspot Map (A2-1392, HOST-only)

Binaries scanned: 121 · Symbols: 1819 · Profiles: 0 source(s) (none retained; cycle column is 0)

## Category totals

| Category | Total linked bytes | Symbols | Caller binaries |
|---|---:|---:|---:|
| crypto-sha256 | 7978 | 5 | 2 |
| crc32-checksum | 1842 | 6 | 21 |
| compression | 0 | 0 | 0 |
| math32-div-mul | 44355 | 11 | 70 |
| regex | 32 | 2 | 3 |
| json | 0 | 0 | 0 |
| dns-network | 31594 | 33 | 25 |
| sort | 1265 | 1 | 1 |
| string-memory | 37214 | 18 | 121 |
| syscalls | 138573 | 47 | 121 |
| other | 2238521 | 1696 | 121 |

## A2CoGS/RP2350 offload candidates (top 5)

| # | Symbol | Category | Total bytes | Callers | Cycles |
|---:|---|---|---:|---:|---:|
| 1 | __udivmodsi4 | math32-div-mul | 17720 | 40 | 0 |
| 2 | __udivsi3 | math32-div-mul | 11583 | 33 | 0 |
| 3 | __mulsi3 | math32-div-mul | 4704 | 42 | 0 |
| 4 | __umodsi3 | math32-div-mul | 5232 | 16 | 0 |
| 5 | maux__crc16 | crc32-checksum | 1098 | 18 | 0 |

## libmaux size/cycle optimization candidates (top 5)

| # | Symbol | Category | Total bytes | Callers | Cycles |
|---:|---|---|---:|---:|---:|
| 1 | maux_envinit | syscalls | 25583 | 121 | 0 |
| 2 | maux_fail | syscalls | 17278 | 121 | 0 |
| 3 | maux_mkpath | syscalls | 34413 | 54 | 0 |
| 4 | maux_envtab | syscalls | 15488 | 121 | 0 |
| 5 | __udivmodsi4 | math32-div-mul | 17720 | 40 | 0 |

## Top symbols by total linked bytes

| Symbol | Category | Total bytes | Callers | Cycles |
|---|---|---:|---:|---:|
| main | other | 514360 | 121 | 0 |
| _ZN12_GLOBAL__N_15printEPKcP6Status | other | 196847 | 61 | 0 |
| write | other | 66383 | 113 | 0 |
| read | other | 36443 | 53 | 0 |
| maux_mkpath | syscalls | 34413 | 54 | 0 |
| exchange | other | 34189 | 18 | 0 |
| tbuf | other | 30976 | 121 | 0 |
| vfprintf | other | 30476 | 57 | 0 |
| maux_envinit | syscalls | 25583 | 121 | 0 |
| open | other | 24176 | 55 | 0 |
| _ZN12_GLOBAL__N_112print_stringEPKcP6Status | other | 22692 | 61 | 0 |
| line | other | 22272 | 87 | 0 |
| free | other | 20841 | 48 | 0 |
| vsnprintf | other | 20670 | 30 | 0 |
| main.text | other | 20480 | 3 | 0 |
| flush_buffer | other | 19241 | 28 | 0 |
| malloc | other | 18308 | 35 | 0 |
| xact | other | 17991 | 15 | 0 |
| __udivmodsi4 | math32-div-mul | 17720 | 40 | 0 |
| maux_fail | syscalls | 17278 | 121 | 0 |
| _ZN12_GLOBAL__N_19FreeChunk6insertEPvj | other | 16027 | 47 | 0 |
| maux_envtab | syscalls | 15488 | 121 | 0 |
| ctx | other | 15402 | 1 | 0 |
| _ZN12_GLOBAL__N_13putEcP6Status | other | 14701 | 61 | 0 |
| pwdb_buf | other | 14448 | 7 | 0 |

## Per-binary caller index (top symbols)

- `/bin/a2dump` (lld-map): main.text (8192 B), main (5887 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B)
- `/bin/a2xterm` (lld-map): main (8939 B), grid (3851 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B)
- `/bin/adduser` (lld-map): main (4516 B), pwdb_buf (2064 B), pwdb_line (943 B)
- `/bin/anc` (lld-map): main (4389 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), exchange.45 (1936 B)
- `/bin/ask` (lld-map): resp (8192 B), text (8192 B), wrapped (8192 B)
- `/bin/awk` (lld-map): unescape (10780 B), run (6130 B), format (3106 B)
- `/bin/banner` (lld-map): main (2542 B), write (593 B), __udivmodsi4 (443 B)
- `/bin/base64` (lld-map): main (4391 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), read (674 B)
- `/bin/bc` (lld-map): bc_next (5734 B), run_file (4044 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B)
- `/bin/blkbench` (lld-map): main (4543 B), main.buf (4096 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B)
- `/bin/bsort` (lld-map): _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), main (2787 B), lines (2400 B)
- `/bin/cbank` (lld-map): main (7083 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), back (2100 B)
- `/bin/cc` (lld-map): main (10899 B), z_in (4112 B), cc_buf (4096 B)
- `/bin/cdiag` (lld-map): main (5586 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), write (593 B)
- `/bin/chello` (lld-map): _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), main (1037 B), write (584 B)
- `/bin/chime` (lld-map): main (2631 B), write (584 B), __udivsi3 (351 B)
- `/bin/chmod` (lld-map): main (1832 B), chmod_apply (969 B), maux_mkpath (620 B)
- `/bin/chown` (lld-map): resolve_side (5908 B), pwd_file (2048 B), main (1976 B)
- `/bin/chpasswd` (lld-map): main (5504 B), pwdb_buf (2064 B), read (712 B)
- `/bin/clear` (lld-map): write (593 B), tbuf (256 B), maux_envinit (212 B)
- `/bin/cogsbench` (lld-map): main (9142 B), rxbuf (4096 B), cmd_fifo (3871 B)
- `/bin/cogsctl` (lld-map): _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), cmd_time (2858 B), main (2500 B)
- `/bin/credtest` (lld-map): main (5296 B), maux_mkpath (710 B), write (593 B)
- `/bin/crond` (lld-map): cron_tab (9728 B), cron_file (4096 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B)
- `/bin/crontab` (lld-map): text (4097 B), main (3616 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B)
- `/bin/deluser` (lld-map): ud_rmtree (4898 B), main (3585 B), pwdb_buf (2064 B)
- `/bin/df` (lld-map): main (4322 B), imap_buf (4096 B), zmap_buf (4096 B)
- `/bin/dmesg` (lld-map): main (3722 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), flush_buffer (1026 B)
- `/bin/doas` (lld-map): main (8719 B), conf (4097 B), rules (3936 B)
- `/bin/dos33cp` (lld-map): _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), extract (2423 B), getsec (1314 B)
- `/bin/du` (lld-map): du_walk (5086 B), path_pool (768 B), read (645 B)
- `/bin/ed` (lld-map): main (5394 B), read_entire (1786 B), lines (1024 B)
- `/bin/evi` (lld-map): main (7711 B), lines (1024 B), obuf (1024 B)
- `/bin/fatcp` (lld-map): _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), main (3025 B), emit (1920 B)
- `/bin/fortune` (lld-map): main.text (4096 B), main (3023 B), write (584 B)
- `/bin/free` (lld-map): main (3568 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), write (593 B)
- `/bin/fsck` (lld-map): ctx (15402 B), fc_walk (4758 B), fsck_run (4397 B)
- `/bin/getty` (lld-map): main (6899 B), read (641 B), ut_read (637 B)
- `/bin/gopher` (lld-map): g_buf (8192 B), main (3260 B), exchange (1853 B)
- `/bin/gopherd` (lld-map): serve_conn.out (4096 B), serve_conn (3973 B), exchange (1839 B)
- `/bin/groups` (lld-map): main (2986 B), pwd_file (2048 B), maux_pwd_parse_line (1963 B)
- `/bin/hexdump` (lld-map): main (3272 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), read_chunk (2378 B)
- `/bin/host` (lld-map): _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), resolve_list (1979 B), exchange (1798 B)
- `/bin/hostname` (lld-map): main (1848 B), open (740 B), write (584 B)
- `/bin/httpd` (lld-map): httpd_headers (7562 B), arena (5448 B), serve (5373 B)
- `/bin/httpget` (lld-map): main (8513 B), nbuf (4300 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B)
- `/bin/id` (lld-map): main (3901 B), pwd_file (2048 B), maux_pwd_parse_line (1963 B)
- `/bin/ifconfig` (lld-map): main (11026 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), open (912 B)
- `/bin/inetd` (lld-map): main (9793 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), exchange (1945 B)
- `/bin/iostat` (lld-map): main (4628 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), write (593 B)
- `/bin/iotop` (lld-map): main (21127 B), obs_snapshot (1029 B), write (584 B)
- `/bin/jq` (lld-map): run_one (9017 B), jq_value (4796 B), g_c (4710 B)
- `/bin/lattest` (lld-map): main (1725 B), write (584 B), malloc (519 B)
- `/bin/less` (lld-map): search_from (10909 B), main (6997 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B)
- `/bin/linkmon` (lld-map): main (8626 B), read_text (1461 B), write (584 B)
- `/bin/ln` (lld-map): main (1366 B), maux_mkpath (710 B), write (593 B)
- `/bin/logger` (lld-map): main (3894 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), lf_log_line (1851 B)
- `/bin/login` (lld-map): main (7308 B), pwdb_buf (2064 B), read (712 B)
- `/bin/lsblk` (lld-map): probe_one (3406 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), main (603 B)
- `/bin/lsslot` (lld-map): main (5227 B), write (593 B), __udivmodsi4 (443 B)
- `/bin/lsx` (lld-map): names (8192 B), list_dir (5020 B), print_entry (2470 B)
- `/bin/mem` (lld-map): main (3901 B), write (593 B), mem_number (389 B)
- `/bin/mesg` (lld-map): ut_read (1416 B), main (971 B), maux_mkpath (620 B)
- `/bin/mktemp` (lld-map): main (2159 B), maux_mkpath (601 B), write (593 B)
- `/bin/motd` (lld-map): _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), main (2148 B), main.filebuf (2049 B)
- `/bin/msh` (lld-map): read_line_ed (11647 B), exec_simple (2100 B), parse_scmd (1795 B)
- `/bin/nc` (lld-map): main (5207 B), nbuf (4300 B), netd_tcp_once (4063 B)
- `/bin/netd` (lld-map): main (8969 B), input (5120 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B)
- `/bin/netstat` (lld-map): _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), main (2463 B), write (593 B)
- `/bin/nfscp` (lld-map): main (6121 B), rpc_finish (1605 B), copy_out (1283 B)
- `/bin/nget` (lld-map): _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), main (2913 B), exchange (2366 B)
- `/bin/nslookup` (lld-map): main (14094 B), main.text (8192 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B)
- `/bin/passwd` (lld-map): main (2139 B), pwdb_buf (2064 B), pw_hash (1511 B)
- `/bin/pdcp` (lld-map): _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), pd_read (2706 B), main (2017 B)
- `/bin/pgrep` (lld-map): main (2141 B), write (593 B), __udivmodsi4 (443 B)
- `/bin/ping` (lld-map): main (10630 B), ping_icmp_once.tap (8192 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B)
- `/bin/pkg` (lld-map): track_apply (9884 B), sha_block (3424 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B)
- `/bin/pkill` (lld-map): main (2732 B), write (593 B), __udivmodsi4 (443 B)
- `/bin/pppnetd` (lld-map): main (16613 B), txn (2698 B), output (1248 B)
- `/bin/prodoscp` (lld-map): _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), main (1406 B), rd (1352 B)
- `/bin/ramtest` (lld-map): _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), main (2233 B), vsnprintf (689 B)
- `/bin/readlink` (lld-map): main (1297 B), maux_mkpath (710 B), write (593 B)
- `/bin/resvtest` (lld-map): main (2423 B), start (638 B), maux_mkpath (620 B)
- `/bin/rgrep` (lld-map): add_pattern (7185 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), main (2696 B)
- `/bin/route` (lld-map): main (7106 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), dump_table.text (2048 B)
- `/bin/seq` (lld-map): main (2854 B), parse_long (693 B), write (593 B)
- `/bin/service` (lld-map): main (6333 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), cmd_enable (2882 B)
- `/bin/sesstest` (lld-map): main (1428 B), __sysremove (681 B), write (593 B)
- `/bin/settime` (lld-map): main (3102 B), write (593 B), __udivsi3 (351 B)
- `/bin/spflash` (lld-map): main (8764 B), read_unit_sig.maps (4096 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B)
- `/bin/sscstat` (lld-map): _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), main (2855 B), vsnprintf (689 B)
- `/bin/stat` (lld-map): main (3853 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), write (593 B)
- `/bin/stty` (lld-map): main (2515 B), ssc_net_holder (1510 B), write (593 B)
- `/bin/su` (lld-map): main (5606 B), pwdb_buf (2064 B), read (712 B)
- `/bin/sync` (lld-map): maux_mkpath (620 B), write (593 B), main (320 B)
- `/bin/sysmon` (lld-map): _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), render (2586 B), main (2045 B)
- `/bin/tac` (lld-map): _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), tac_fd (2804 B), main (1146 B)
- `/bin/tar` (lld-map): archive_path (6047 B), main (3985 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B)
- `/bin/telnet` (lld-map): main (4085 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), exchange (1934 B)
- `/bin/timesync` (lld-map): main (5897 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), exchange (1820 B)
- `/bin/top` (lld-map): main (11036 B), main.frame (4212 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B)
- `/bin/touch` (lld-map): main (1437 B), maux_mkpath (620 B), write (593 B)
- `/bin/tree` (lld-map): tr_walk (2252 B), readdir (2001 B), main (739 B)
- `/bin/tuidemo` (lld-map): _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), main (1156 B), vsnprintf (689 B)
- `/bin/unzx02` (lld-map): main.z (4109 B), main (1936 B), in_get (625 B)
- `/bin/ups` (lld-map): main (3864 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), vsnprintf (689 B)
- `/bin/uptime` (lld-map): _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), main (3158 B), write (593 B)
- `/bin/utime` (lld-map): main (6902 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), obs_snapshot (984 B)
- `/bin/viaprobe` (lld-map): _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), main (1351 B), write (593 B)
- `/bin/vidmode` (lld-map): _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), vsnprintf (689 B), main (615 B)
- `/bin/vmstat` (lld-map): main (4889 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), write (593 B)
- `/bin/w` (lld-map): main (4324 B), ut_read (1854 B), write (584 B)
- `/bin/w5100ctl` (lld-map): _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), main (2851 B), flush_buffer (1026 B)
- `/bin/wall` (lld-map): main (6132 B), pwd_file (2048 B), read (705 B)
- `/bin/watch` (lld-map): main (3039 B), access (887 B), write (593 B)
- `/bin/which` (lld-map): stat (1551 B), main (1006 B), write (593 B)
- `/bin/who` (lld-map): ut_read (1854 B), main (1544 B), write (584 B)
- `/bin/whoami` (lld-map): main (5111 B), pwd_file (2048 B), maux_mkpath (620 B)
- `/bin/write` (lld-map): whoami (3957 B), pwd_file (2048 B), main (1004 B)
- `/bin/xhello` (lld-map): main (8135 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), exchange (1820 B)
- `/bin/xsysmon` (lld-map): main (9232 B), _ZN12_GLOBAL__N_15printEPKcP6Status (3169 B), exchange (1820 B)
