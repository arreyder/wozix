#!/bin/sh
# a2slipd-nat-helper -- the exact host commands for a2slipd's TUN routing mode.
#
#   scripts/a2slipd-nat-helper.sh              # dry run: print the commands
#   scripts/a2slipd-nat-helper.sh --help       # this help
#   sudo scripts/a2slipd-nat-helper.sh apply   # do it (needs root)
#   sudo scripts/a2slipd-nat-helper.sh down    # undo it
#
# It is deliberately non-destructive: without `apply` it only prints. It sets up
# the a2slip TUN interface, forwarding and a NAT rule so the Apple IIe at
# $APPLE_IP can reach the LAN and the Internet through this host. Needs
# CAP_NET_ADMIN (root); the default zero-root peer mode needs none of this.
set -eu

IFACE="${IFACE:-a2slip}"
HOST_IP="${HOST_IP:-${A2_HOST_IP:-192.0.2.1}}"
APPLE_IP="${APPLE_IP:-${A2_APPLE_IP:-192.0.2.2}}"
PREFIX="${PREFIX:-24}"
UPLINK="${UPLINK:-}"

usage() {
    sed -n '2,16p' "$0" | sed 's/^# \{0,1\}//'
    echo
    echo "Environment: IFACE=$IFACE HOST_IP=$HOST_IP APPLE_IP=$APPLE_IP PREFIX=$PREFIX UPLINK=<iface|default route>"
}

case "${1:-}" in
-h|--help) usage; exit 0 ;;
esac

ACTION="${1:-print}"
[ "$ACTION" = "print" ] || [ "$ACTION" = "apply" ] || [ "$ACTION" = "down" ] || { usage; exit 2; }

if [ -z "$UPLINK" ]; then
    UPLINK="$(ip route show default 2>/dev/null | awk '{print $5; exit}')"
    [ -n "$UPLINK" ] || UPLINK="eth0"
fi

run() {
    if [ "$ACTION" = "apply" ] || [ "$ACTION" = "down" ]; then
        echo "+ $*" >&2
        "$@"
    else
        echo "$*"
    fi
}

if [ "$ACTION" = "down" ]; then
    run iptables -t nat -D POSTROUTING -s "$APPLE_IP/32" -o "$UPLINK" -j MASQUERADE
    run sysctl -w net.ipv4.ip_forward=0
    run ip link set "$IFACE" down
    run ip tuntap del dev "$IFACE" mode tun
    exit 0
fi

# 1. the TUN interface a2slipd -tun <iface> will open (it creates it if absent)
run ip tuntap add dev "$IFACE" mode tun
run ip addr add "$HOST_IP/$PREFIX" dev "$IFACE"
run ip link set "$IFACE" up
# 2. a route for the Apple, and forwarding so the host becomes its gateway
run ip route add "$APPLE_IP/32" dev "$IFACE" 2>/dev/null || true
run sysctl -w net.ipv4.ip_forward=1
# 3. NAT the Apple's traffic out of the uplink
run iptables -t nat -C POSTROUTING -s "$APPLE_IP/32" -o "$UPLINK" -j MASQUERADE 2>/dev/null || \
    run iptables -t nat -A POSTROUTING -s "$APPLE_IP/32" -o "$UPLINK" -j MASQUERADE

echo
echo "Now run:  a2slipd -listen 127.0.0.1:9000 -tun $IFACE"
echo "On the card: ifconfig sl0 $APPLE_IP netmask 255.255.255.0 ; route add default gw $HOST_IP"
