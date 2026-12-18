# A2-1585 producer piped into `a2mux -S s1`: run a window command, then
# detach with ^A d.  The guest's own sleeps pace the writes so the window
# shell is up before the first keystroke (mirrors a21556-mux.sh).  Keep
# every command line under ~30 bytes: the window shell reads through the
# kernel's cooked line buffer, which merges longer lines.
sleep 15
printf '\r'
sleep 5
printf 'echo P2-W0-OK > /root/w\r'
sleep 8
printf '\001d'
sleep 3
