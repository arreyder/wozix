# A2-1585 producer piped into `a2mux -a s1`: reattach, run a window command,
# then `^A k` + `y` (kill the active window) so the server tears down.  Commands
# stay under ~30 bytes (cooked line-buffer limit).
sleep 12
printf '\r'
sleep 4
printf 'echo P2-REATTACH > /root/r\r'
sleep 8
printf '\001k'
sleep 2
printf 'y'
sleep 5
