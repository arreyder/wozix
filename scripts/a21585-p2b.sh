# A2-1585 producer piped into `a2mux -a s1`: reattach, run a window command,
# then `exit` the window so the server tears the session down.  Commands
# stay under ~30 bytes (cooked line-buffer limit).
sleep 12
printf '\r'
sleep 4
printf 'echo P2-REATTACH > /root/r\r'
sleep 8
printf 'exit\r'
sleep 5
