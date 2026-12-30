# A2-1556 a2mux session producer (run by /bin/sh, piped into a2mux by
# a21556-foldmux.msh).  The writes are paced by the guest's own sleep, so a
# window PTY is never written before its shell starts.  Keep every command
# under ~30 bytes: the window shell reads through the kernel's cooked line
# buffer, which refuses/merges longer lines.
sleep 10
printf '\r'
sleep 5
printf 'echo W0-MUX-OK > /root/w0\r'
sleep 8
printf '\001c'
sleep 12
printf '\r'
sleep 5
printf 'echo W1-READY > /root/w1r\r'
sleep 8
printf 'uname -a > /root/w1u\r'
sleep 8
printf '\0010'
sleep 5
printf 'echo W0-BACK > /root/w0b\r'
sleep 6
printf '\001n'
sleep 5
printf 'echo W1-BACK > /root/w1b\r'
sleep 6
printf 'exit\r'
sleep 6
printf 'exit\r'
