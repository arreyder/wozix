# A2-1585/A2-1595 producer piped into `a2mux -S <name>`: run a window
# command, capture the child env, then detach with ^A d.  The guest's own
# sleeps pace the writes so the window shell is up before the first
# keystroke (mirrors a21556-mux.sh).  Keep every command line under ~30
# bytes: the window shell reads through the kernel's cooked line buffer,
# which merges longer lines.
sleep 15
printf '\r'
sleep 5
printf 'echo P2-W0-OK > /root/w\r'
sleep 4
printf 'echo $TERM > /root/t\r'
sleep 3
printf 'echo $COLUMNS > /root/c\r'
sleep 3
printf 'echo $LINES > /root/l\r'
sleep 4
printf '\001"'          # A2-1611: ^A " window picker
sleep 3
printf 'q'              # cancel it
sleep 3
printf '\001a'         # A2-1611: ^A a sends a literal ^A
sleep 2
printf '\001\001'     # A2-1611: ^A ^A last-window toggle
sleep 3
printf '\001d'
sleep 3
