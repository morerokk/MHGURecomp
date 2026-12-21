package main

import (
	"bytes"
	"encoding/binary"
	"net"
	"testing"
	"time"
)

// Protocol 5: one pool with 3 and 4, the host's mod list in HOST and MODS, HUBS5, HOSTED's flags byte.

func modsField(m []byte) []byte {
	return append(binary.LittleEndian.AppendUint16(nil, uint16(len(m))), m...)
}

// hostMods: a protocol 5 hub with this mod list (nil: none sent) and its HOSTED answer.
func hostMods(t *testing.T, s *Server, info []byte, code string, mods []byte) (*net.TCPConn, []byte) {
	t.Helper()
	c := dial(t, s)
	cb := make([]byte, codeLen) // ("": zeros, no code)
	copy(cb, code)
	if mods != nil {
		send(t, c, tHost, header4(5, [16]byte{}), info, cb, modsField(mods))
	} else {
		send(t, c, tHost, header4(5, [16]byte{}), info, cb)
	}
	return c, expect(t, c, tHosted)
}

func hubsBy(t *testing.T, s *Server, proto uint16) map[uint64]hub4 {
	t.Helper()
	c := dial(t, s)
	send(t, c, tList, header4(proto, [16]byte{}))
	out := map[uint64]hub4{}
	for _, h := range readHubsFor(t, c, proto) {
		out[h.id] = h
	}
	return out
}

// HUBS5: a protocol 5 asker gets each host's mod list (none for an older game's hub); a protocol 4 asker gets HUBS4 with
// the protocol 5 hub in it. HOSTED tells a protocol 5 host that the server keeps lists, and nobody older.
func TestHubs5(t *testing.T) {
	s := start(t, nil)
	h5, hosted := hostMods(t, s, infoWith(1), "MMMM5555", []byte("mods of the host"))
	if len(hosted) != 9 || hosted[8] != hostedMods {
		t.Fatalf("HOSTED to protocol 5: % x", hosted)
	}
	id5 := binary.LittleEndian.Uint64(hosted)
	c4 := dial(t, s)
	send(t, c4, tHost, header4(4, [16]byte{}), infoWith(2), []byte("FFFF4444"), modsField([]byte("ignored")))
	if p := expect(t, c4, tHosted); len(p) != 8 {
		t.Fatalf("HOSTED to protocol 4: % x", p)
	}
	_, id3, _ := hostAs(t, s, 3, [16]byte{}, infoWith(3), "")

	got := hubsBy(t, s, 5)
	if len(got) != 3 {
		t.Fatalf("protocol 5 sees %d hubs", len(got))
	}
	if h := got[id5]; h.proto != 5 || h.code != "MMMM5555" || string(h.mods) != "mods of the host" || !bytes.Equal(h.info, infoWith(1)) {
		t.Fatalf("protocol 5 hub as %+v", h)
	}
	for id, h := range got {
		if id != id5 && len(h.mods) != 0 {
			t.Fatalf("an older game's hub with a mod list: %+v", h)
		}
	}
	if got[id3].proto != 3 {
		t.Fatalf("protocol 3 hub as %+v", got[id3])
	}
	if h, ok := hubsBy(t, s, 4)[id5]; !ok || h.proto != 5 || h.code != "MMMM5555" {
		t.Fatalf("protocol 4 sees the protocol 5 hub as %+v (%v)", h, ok)
	}
	f := dial(t, s)
	send(t, f, tFind, header4(5, [16]byte{}), []byte("MMMM5555"))
	if l := readHubsOf(t, f, tHubs5); len(l) != 1 || string(l[0].mods) != "mods of the host" {
		t.Fatalf("FIND under 5: %+v", l)
	}
	f = dial(t, s)
	send(t, f, tFind, header4(4, [16]byte{}), []byte("MMMM5555"))
	if l := readHubs4(t, f); len(l) != 1 || l[0].id != id5 {
		t.Fatalf("FIND under 4: %+v", l)
	}
	// a protocol 4 player joins the protocol 5 hub (and a protocol 5 player the protocol 3 one: TestPool34)
	j := dial(t, s)
	send(t, j, tJoin, header4(4, [16]byte{}), u64(id5))
	expect(t, h5, tIncoming)
}

// The mod list a HOST carries: none sent, zero bytes, cut short or longer than modsMax all list the hub without one;
// what follows the list is ignored.
func TestHostMods(t *testing.T) {
	s := start(t, func(c *Config) { c.MaxHubsPerIP = 16 })
	ids := map[string]uint64{}
	for i, m := range []struct {
		name string
		body []byte
	}{
		{"none", nil},
		{"empty", modsField(nil)},
		{"short", append(binary.LittleEndian.AppendUint16(nil, 10), "abc"...)},
		{"big", modsField(bytes.Repeat([]byte{'x'}, modsMax+1))},
		{"max", modsField(bytes.Repeat([]byte{'y'}, modsMax))},
		{"more", append(modsField([]byte("list")), "and more"...)},
	} {
		c := dial(t, s)
		code := []byte("HHHH000" + string(rune('0'+i)))
		send(t, c, tHost, header4(5, [16]byte{}), infoWith(byte(10+i)), code, m.body)
		ids[m.name] = binary.LittleEndian.Uint64(expect(t, c, tHosted))
	}
	got := hubsBy(t, s, 5)
	for name, want := range map[string]string{"none": "", "empty": "", "short": "", "big": "",
		"max": string(bytes.Repeat([]byte{'y'}, modsMax)), "more": "list"} {
		if h, ok := got[ids[name]]; !ok || string(h.mods) != want {
			t.Errorf("%s: listed %v with a mod list of %d bytes", name, ok, len(h.mods))
		}
	}
}

// MODS on a protocol 5 hub's connection replaces its list (one that isn't fit: none, and the hub stays); a protocol 4
// host's MODS is a frame it doesn't know, which ends its listing as before.
func TestModsUpdate(t *testing.T) {
	s := start(t, func(c *Config) { c.UpdateEvery = 10 * time.Millisecond }) // (TestUpdateEvery: the held ones)
	h, hosted := hostMods(t, s, infoWith(1), "QQQQ5555", []byte("first"))
	id := binary.LittleEndian.Uint64(hosted)
	modsNow := func() string {
		t.Helper()
		time.Sleep(50 * time.Millisecond)
		hb, ok := hubsBy(t, s, 5)[id]
		if !ok {
			t.Fatal("the hub is gone")
		}
		return string(hb.mods)
	}
	send(t, h, tMods, modsField([]byte("second")))
	if m := modsNow(); m != "second" {
		t.Fatalf("after MODS: %q", m)
	}
	send(t, h, tMods, modsField(bytes.Repeat([]byte{'z'}, modsMax+1)))
	if m := modsNow(); m != "" {
		t.Fatalf("after a MODS too big: %q", m)
	}
	send(t, h, tMods, modsField([]byte("third")))
	send(t, h, tUpdate, infoWith(1))
	if m := modsNow(); m != "third" {
		t.Fatalf("after MODS and UPDATE: %q", m)
	}
	send(t, h, tMods, nil)
	if m := modsNow(); m != "" {
		t.Fatalf("after an empty MODS: %q", m)
	}

	c4, id4, _ := hostAs(t, s, 4, [16]byte{}, infoWith(2), "VVVV4444")
	send(t, c4, tMods, modsField([]byte("from 4")))
	if !closedByServer(c4) {
		t.Fatal("a protocol 4 host's MODS was taken")
	}
	time.Sleep(50 * time.Millisecond)
	if _, ok := hubsBy(t, s, 5)[id4]; ok {
		t.Fatal("the protocol 4 hub stays listed")
	}
}

// UPDATE and MODS are applied at most once per UpdateEvery each: the first at once, then the latest of the ones sent
// sooner when its turn comes (none lost: each is the whole state); a hub that goes down drops what it held.
func TestUpdateEvery(t *testing.T) {
	s := start(t, func(c *Config) { c.UpdateEvery = 400 * time.Millisecond })
	h, hosted := hostMods(t, s, infoWith(1), "WWWW5555", []byte("first"))
	id := binary.LittleEndian.Uint64(hosted)
	now := func() (string, byte) {
		t.Helper()
		hb, ok := hubsBy(t, s, 5)[id]
		if !ok {
			t.Fatal("the hub is gone")
		}
		return string(hb.mods), hb.info[niNodeCount]
	}
	players := func(n byte) []byte {
		i := infoWith(1)
		i[niNodeCount] = n
		return i
	}
	send(t, h, tMods, modsField([]byte("a")))
	send(t, h, tUpdate, players(2))
	for _, m := range []string{"b", "c", "d"} { // (sooner than UpdateEvery: held, each replacing the last)
		send(t, h, tMods, modsField([]byte(m)))
	}
	send(t, h, tUpdate, players(3))
	send(t, h, tUpdate, players(4))
	time.Sleep(100 * time.Millisecond)
	if m, n := now(); m != "a" || n != 2 {
		t.Fatalf("before UpdateEvery: mods %q, %d players; want the first ones (a, 2)", m, n)
	}
	time.Sleep(500 * time.Millisecond)
	if m, n := now(); m != "d" || n != 4 {
		t.Fatalf("after UpdateEvery: mods %q, %d players; want the latest (d, 4)", m, n)
	}
	// a bad UPDATE still ends the listing at once, held frames or not
	send(t, h, tMods, modsField([]byte("e")))
	send(t, h, tUpdate, infoWith(9))
	if !closedByServer(h) {
		t.Fatal("an UPDATE to another network was taken")
	}
	time.Sleep(500 * time.Millisecond)
	if _, ok := hubsBy(t, s, 5)[id]; ok {
		t.Fatal("the hub stays listed")
	}
}

// A full HUBS5 (ListMax + ListSearchMax hubs, each with a list of modsMax bytes) fits the game's 64 KB frames
// (runtime/net/ldn.c MAX_FRAME, 0x10000 + 64).
func TestHubs5Size(t *testing.T) {
	cfg := DefaultConfig()
	s := start(t, func(c *Config) { c.MaxHubsPerIP, c.MaxConnsPerIP = 64, 128 })
	big := bytes.Repeat([]byte{'m'}, modsMax)
	for i := 0; i < cfg.ListMax; i++ {
		hostMods(t, s, infoWith(byte(i+1)), "", big)
	}
	for i := 0; i < cfg.ListSearchMax; i++ {
		info := testPairInfo(0xFF)
		info[niSessionID], info[niBSSID] = byte(100+i), byte(100+i)
		hostMods(t, s, info, "", big)
	}
	c := dial(t, s)
	send(t, c, tList, header4(5, [16]byte{}))
	typ, p, err := readFrame(c, 1<<20)
	if err != nil || typ != tHubs5 {
		t.Fatalf("frame %d, %v", typ, err)
	}
	if n := binary.LittleEndian.Uint32(p); n != uint32(cfg.ListMax+cfg.ListSearchMax) {
		t.Fatalf("%d hubs", n)
	}
	if size := 1 + len(p); size > 0x10000+64 {
		t.Fatalf("a full HUBS5 is %d bytes", size)
	}
}
