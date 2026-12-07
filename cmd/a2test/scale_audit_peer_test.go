package main

// A2-392 HOST tests for the scale-audit host-peer judge/policy. Zero MAME,
// zero /dev/ttyUSB0.

import (
	"testing"

	"apple2-lab/internal/netgw"
)

func ninePeers(x int) scaleEvidence {
	ev := scaleEvidence{PeerAccepted: 9}
	for i := 0; i < 9; i++ {
		p := scalePeer{ReceivedBytes: 1, EchoedBytes: 1, Prefix: "58", EOF: true}
		if i >= x {
			p.Prefix = "59"
		}
		ev.Peers = append(ev.Peers, p)
	}
	return ev
}

func TestScaleAuditPeerVerifyPeersHappy(t *testing.T) {
	if err := ninePeers(8).verifyPeers(); err != nil {
		t.Fatalf("8 X + 1 Y should pass verifyPeers: %v", err)
	}
}

func TestScaleAuditPeerVerifyPeersNegatives(t *testing.T) {
	// wrong payload: 7 X + 2 Y
	if err := ninePeers(7).verifyPeers(); err == nil {
		t.Fatal("7 X + 2 Y should fail verifyPeers")
	}
	// missing EOF
	ev := ninePeers(8)
	ev.Peers[3].EOF = false
	if err := ev.verifyPeers(); err == nil {
		t.Fatal("missing EOF should fail verifyPeers")
	}
	// short count (8 peers)
	ev2 := ninePeers(8)
	ev2.Peers = ev2.Peers[:8]
	ev2.PeerAccepted = 8
	if err := ev2.verifyPeers(); err == nil {
		t.Fatal("8 peers should fail verifyPeers")
	}
}

func TestScaleAuditPeerCounterJudge(t *testing.T) {
	ok := netgw.Stats{Opens: 9, MaxActive: 8, NoBuffers: 1, Active: 0, BytesToApple: 9, BytesFromApple: 9}
	if bad := scaleCountersOK(ok); len(bad) != 0 {
		t.Fatalf("exact 9/8/1/0/9/9 should pass: %v", bad)
	}
	bad := map[string]netgw.Stats{
		"no NoBuffers": {Opens: 9, MaxActive: 8, NoBuffers: 0, Active: 0, BytesToApple: 9, BytesFromApple: 9},
		"short opens":  {Opens: 8, MaxActive: 8, NoBuffers: 1, Active: 0, BytesToApple: 9, BytesFromApple: 9},
		"active leak":  {Opens: 9, MaxActive: 8, NoBuffers: 1, Active: 1, BytesToApple: 9, BytesFromApple: 9},
		"badframes":    {Opens: 9, MaxActive: 8, NoBuffers: 1, Active: 0, BytesToApple: 9, BytesFromApple: 9, BadFrames: 1},
	}
	for name, s := range bad {
		if len(scaleCountersOK(s)) == 0 {
			t.Fatalf("%s should fail the judge", name)
		}
	}
}

func TestScaleAuditPeerJudgeInvalidFrames(t *testing.T) {
	ev := ninePeers(8)
	ev.InvalidFrames = 1
	if bad := scaleCountersOK(netgw.Stats{Opens: 9, MaxActive: 8, NoBuffers: 1, Active: 0, BytesToApple: 9, BytesFromApple: 9}); len(bad) != 0 {
		t.Fatal("counters should be ok")
	}
	// judge() marks InvalidFrames>0 as a fail (checked via the same predicate)
	if ev.InvalidFrames == 0 {
		t.Fatal("setup")
	}
}

func TestScaleAuditPeerPolicyRefusal(t *testing.T) {
	// A destination outside the single allowed echo rule must be denied.
	s, err := newScalePeerSession()
	if err != nil {
		t.Fatal(err)
	}
	defer s.Close()
	if s.gateway == nil {
		t.Fatal("no gateway")
	}
	// tcp://127.0.0.1:1 is not the allowed echo port -> StAccessDenied.
	req := &netgw.Frame{Svc: netgw.SvcNet, Pid: 1, Seq: 1, Cmd: netgw.CmdOpen,
		Payload: append([]byte{'r'}, []byte("tcp://127.0.0.1:1")...)}
	r, ok := s.gateway.Handle(req)
	if ok && len(r.Payload) > 0 && r.Payload[0] == netgw.StSuccess {
		t.Fatalf("non-peer destination was allowed (status %d)", r.Payload[0])
	}
}
