#!/bin/sh
# rc-dmesg-snippet.sh -- /etc/rc boot-time message capture for maux (A2-502).
#
# Source (or paste) this early in /etc/rc, before maux starts the shell, so the
# boot configuration lands in the dmesg log that `dmesg` later prints. All the
# work is done by the native `logger` utility: `-f /var/log/dmesg` appends RFC
# 3164 lines to /var/log/dmesg instead of the default /var/log/messages, and
# `-t boot` tags them (priority defaults to user.notice = 13).

boot_log() {
    {
        uname -a
        free
        uptime
        df
    } | logger -t boot -f /var/log/dmesg
}

# Also drop a plain breadcrumb into the general message log.
logger -t boot "boot capture complete"
