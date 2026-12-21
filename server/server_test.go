package main

import (
	"bytes"
	"encoding/binary"
	"fmt"
	"net"
	"os"
	"path/filepath"
	"testing"
	"time"
)

func start(t *testing.T, edit func(*Config)) *Server {
	cfg := DefaultConfig()
	cfg.Addr = "127.0.0.1:0"
	cfg.HandshakeTime = 2 * time.Second
	if edit != nil {
		edit(&cfg)
	}
	s := NewServer(cfg)
	if err := s.Listen(); err != nil {
		t.Fatal(err)
	}
	go s.Serve()
	t.Cleanup(s.Close)
	return s
}

func dial(t *testing.T, s *Server) *net.TCPConn {
	c, err := net.DialTCP("tcp", nil, s.Addr())
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { c.Close() })
	c.SetDeadline(time.Now().Add(5 * time.Second))
	return c
}

func header(proto uint16, room byte) []byte {
	h := make([]byte, headerSize)
	copy(h, "MHGS")
	binary.LittleEndian.PutUint16(h[4:], serverProto)
	binary.LittleEndian.PutUint16(h[6:], proto)
	for i := 8; i < 24; i++ {
		h[i] = room
	}
	return h
}

func testInfo(players byte) []byte {
	i := make([]byte, netInfoSize)
	i[niNetType] = 2
	i[niSSID] = 10
	i[niNodeMax] = 4
	i[niNodeCount] = players
	return i
}

func send(t *testing.T, c net.Conn, typ byte, p ...[]byte) {
	if _, err := c.Write(frame(typ, p...)); err != nil {
		t.Fatal(err)
	}
}

func expect(t *testing.T, c net.Conn, typ byte) []byte {
	t.Helper()
	got, p, err := readFrame(c, 1<<20)
	if err != nil {
		t.Fatal(err)
	}
	if got != typ {
		t.Fatalf("frame %d (%x), want %d", got, p, typ)
	}
	return p
}

func host(t *testing.T, s *Server, room byte, players byte) (*net.TCPConn, uint64) {
	c := dial(t, s)
	send(t, c, tHost, header(2, room), testInfo(players))
	return c, binary.LittleEndian.Uint64(expect(t, c, tHosted))
}

func list(t *testing.T, s *Server, proto uint16, room byte) map[uint64][]byte {
	c := dial(t, s)
	send(t, c, tList, header(proto, room))
	if proto >= protoSessions { // (HUBS4 / HUBS5: server_v4_test.go)
		out := map[uint64][]byte{}
		for _, h := range readHubsFor(t, c, proto) {
			out[h.id] = h.info
		}
		return out
	}
	p := expect(t, c, tHubs)
	n := binary.LittleEndian.Uint32(p)
	out := map[uint64][]byte{}
	for i := 0; i < int(n); i++ {
		e := p[4+i*(8+netInfoSize):]
		out[binary.LittleEndian.Uint64(e)] = e[8 : 8+netInfoSize]
	}
	return out
}

func TestKeysAndVersions(t *testing.T) {
	s := start(t, nil)
	_, public := host(t, s, 0, 1)
	_, friends := host(t, s, 7, 2)
	if l := list(t, s, 2, 0); len(l) != 1 || l[public] == nil {
		t.Fatalf("public list %v", l)
	}
	if l := list(t, s, 2, 7); len(l) != 1 || l[friends] == nil || l[friends][niNodeCount] != 2 {
		t.Fatalf("keyed list %v", l)
	}
	if l := list(t, s, 2, 8); len(l) != 0 {
		t.Fatal("another key sees the hub")
	}
	if l := list(t, s, 3, 0); len(l) != 0 {
		t.Fatal("another version sees the hub")
	}
	// a JOIN with the wrong key is told the hub doesn't exist
	c := dial(t, s)
	send(t, c, tJoin, header(2, 8), u64(friends))
	if code := binary.LittleEndian.Uint32(expect(t, c, tError)); code != errNotFound {
		t.Fatalf("error %d", code)
	}
}

// MinProto: older games are refused for every request (errVersion); that version and newer ones are served.
func TestMinProto(t *testing.T) {
	s := start(t, func(c *Config) { c.MinProto = 3 })
	for _, r := range []struct {
		typ  byte
		body []byte
	}{{tList, nil}, {tHost, testInfo(1)}, {tJoin, u64(1)}, {tAttach, u64(1)}} {
		c := dial(t, s)
		send(t, c, r.typ, header(2, 0), r.body)
		if code := binary.LittleEndian.Uint32(expect(t, c, tError)); code != errVersion {
			t.Fatalf("request %d: error %d", r.typ, code)
		}
	}
	c := dial(t, s)
	send(t, c, tHost, header(3, 0), testInfo(1))
	id := binary.LittleEndian.Uint64(expect(t, c, tHosted))
	if l := list(t, s, 3, 0); len(l) != 1 || l[id] == nil {
		t.Fatalf("protocol 3 list %v", l)
	}
	if l := list(t, s, 4, 0); len(l) != 1 || l[id] == nil { // (4 plays with 3: TestPool34)
		t.Fatalf("protocol 4 list %v", l)
	}
	if l := list(t, s, 6, 0); len(l) != 0 { // (3 to 5 are the default pool)
		t.Fatal("protocol 6 sees a protocol 3 hub")
	}
}

// MaxProto: by default (100) a nonsensical protocol is refused for every request, MHGURecomp's
// protocols up to 100 are served, and 0 serves any. Lowering it while the server runs takes the newer hubs off.
func TestMaxProto(t *testing.T) {
	const rise = 0x5201
	s := start(t, nil)
	for _, r := range []struct {
		typ  byte
		body []byte
	}{{tList, nil}, {tHost, testInfo(1)}, {tJoin, u64(1)}, {tAttach, u64(1)}} {
		c := dial(t, s)
		send(t, c, r.typ, header(rise, 0), r.body)
		if code := binary.LittleEndian.Uint32(expect(t, c, tError)); code != errVersion {
			t.Fatalf("request %d: error %d", r.typ, code)
		}
	}
	for _, p := range []uint16{3, 100} {
		c := dial(t, s)
		send(t, c, tHost, header(p, 0), testInfo(1))
		id := binary.LittleEndian.Uint64(expect(t, c, tHosted))
		if l := list(t, s, p, 0); len(l) != 1 || l[id] == nil {
			t.Fatalf("protocol %d list %v", p, l)
		}
	}

	open := start(t, func(c *Config) { c.MaxProto = 0 })
	c := dial(t, open)
	send(t, c, tHost, header(rise, 0), testInfo(1))
	expect(t, c, tHosted)

	if n := s.Apply(Settings{MinProto: 0, MaxProto: 50, SeparatePhones: true}); n != 1 {
		t.Fatalf("max-proto 50 took off %d hub(s)", n)
	}
	if l := list(t, s, 3, 0); len(l) != 1 {
		t.Fatalf("protocol 3 hub gone too: %v", l)
	}
	c = dial(t, s)
	send(t, c, tList, header(100, 0))
	if code := binary.LittleEndian.Uint32(expect(t, c, tError)); code != errVersion {
		t.Fatalf("protocol 100 search after max-proto 50: error %d", code)
	}
}

// SeparatePhones: Android's public room (key "public-phone") is a room of its own by default; turned off, it is the
// public room for hosting, searching and joining alike, and keyed rooms stay apart.
func TestSeparatePhones(t *testing.T) {
	headerRoom := func(proto uint16, room [16]byte) []byte {
		h := header(proto, 0)
		copy(h[8:24], room[:])
		return h
	}
	hostIn := func(s *Server, room [16]byte) uint64 {
		c := dial(t, s)
		send(t, c, tHost, headerRoom(3, room), testInfo(1))
		return binary.LittleEndian.Uint64(expect(t, c, tHosted))
	}
	listIn := func(s *Server, room [16]byte) map[uint64]bool {
		c := dial(t, s)
		send(t, c, tList, headerRoom(3, room))
		p := expect(t, c, tHubs)
		out := map[uint64]bool{}
		for i := 0; i < int(binary.LittleEndian.Uint32(p)); i++ {
			out[binary.LittleEndian.Uint64(p[4+i*(8+netInfoSize):])] = true
		}
		return out
	}
	var keyed [16]byte
	keyed[0] = 7

	apart := start(t, nil)
	pc, ph := hostIn(apart, [16]byte{}), hostIn(apart, phoneRoom)
	if l := listIn(apart, [16]byte{}); len(l) != 1 || !l[pc] {
		t.Fatalf("separate: PCs see %v", l)
	}
	if l := listIn(apart, phoneRoom); len(l) != 1 || !l[ph] {
		t.Fatalf("separate: phones see %v", l)
	}

	one := start(t, func(c *Config) { c.SeparatePhones = false })
	pc, ph = hostIn(one, [16]byte{}), hostIn(one, phoneRoom)
	friends := hostIn(one, keyed)
	for _, r := range [][16]byte{{}, phoneRoom} {
		if l := listIn(one, r); len(l) != 2 || !l[pc] || !l[ph] {
			t.Fatalf("one room: %s sees %v", roomName(r), l)
		}
	}
	if l := listIn(one, keyed); len(l) != 1 || !l[friends] {
		t.Fatalf("one room: keyed room sees %v", l)
	}
	// a phone joins a PC's hub: the server asks the host (no "not found")
	c := dial(t, one)
	h := dial(t, one)
	send(t, h, tHost, headerRoom(3, [16]byte{}), testInfo(1))
	id := binary.LittleEndian.Uint64(expect(t, h, tHosted))
	send(t, c, tJoin, headerRoom(3, phoneRoom), u64(id))
	expect(t, h, tIncoming)
}

// Apply, while the server runs: a higher MinProto refuses older games and takes their hubs off (the host's connection
// is closed) while a game already joined through the relay plays on; SeparatePhones regroups the hubs already listed.
func TestApply(t *testing.T) {
	s := start(t, nil)
	old, oldID := host(t, s, 0, 1) // protocol 2
	// a player in the old hub, through the relay
	pc := dial(t, s)
	send(t, pc, tJoin, header(2, 0), u64(oldID))
	ticket := expect(t, old, tIncoming)
	ac := dial(t, s)
	send(t, ac, tAttach, header(2, 0), ticket)
	expect(t, ac, tSpliced)
	expect(t, pc, tSpliced)
	hostIn := func(room [16]byte) uint64 {
		c := dial(t, s)
		h := header(3, 0)
		copy(h[8:24], room[:])
		send(t, c, tHost, h, testInfo(1))
		return binary.LittleEndian.Uint64(expect(t, c, tHosted))
	}
	pc3, phone3 := hostIn([16]byte{}), hostIn(phoneRoom)
	listIn := func(proto uint16, room [16]byte) map[uint64]bool {
		c := dial(t, s)
		h := header(proto, 0)
		copy(h[8:24], room[:])
		send(t, c, tList, h)
		p := expect(t, c, tHubs)
		out := map[uint64]bool{}
		for i := 0; i < int(binary.LittleEndian.Uint32(p)); i++ {
			out[binary.LittleEndian.Uint64(p[4+i*(8+netInfoSize):])] = true
		}
		return out
	}

	if n := s.Apply(Settings{MinProto: 3, SeparatePhones: true}); n != 1 {
		t.Fatalf("min-proto 3 took off %d hub(s)", n)
	}
	old.SetReadDeadline(time.Now().Add(2 * time.Second))
	for {
		if _, _, err := readFrame(old, maxFrame); err != nil {
			break // (a ping may come first)
		}
	}
	c := dial(t, s)
	send(t, c, tList, header(2, 0))
	if code := binary.LittleEndian.Uint32(expect(t, c, tError)); code != errVersion {
		t.Fatalf("protocol 2 search: error %d", code)
	}
	if l := listIn(3, [16]byte{}); len(l) != 1 || !l[pc3] {
		t.Fatalf("protocol 3 public room %v", l)
	}
	// the game in the old hub is still spliced
	ac.Write([]byte("still here"))
	b := make([]byte, 32)
	if n, _ := pc.Read(b); string(b[:n]) != "still here" {
		t.Fatalf("relayed game got %q", b[:n])
	}

	s.Apply(Settings{MinProto: 3, SeparatePhones: false})
	for _, r := range [][16]byte{{}, phoneRoom} {
		if l := listIn(3, r); len(l) != 2 || !l[pc3] || !l[phone3] {
			t.Fatalf("one room: %s sees %v", roomName(r), l)
		}
	}
	s.Apply(Settings{MinProto: 3, SeparatePhones: true})
	if l := listIn(3, phoneRoom); len(l) != 1 || !l[phone3] {
		t.Fatalf("apart again: phones see %v", l)
	}
	if got := s.Settings(); got != (Settings{MinProto: 3, SeparatePhones: true}) {
		t.Fatalf("Settings() = %+v", got)
	}
}

func TestReadSettings(t *testing.T) {
	dir := t.TempDir()
	write := func(text string) string {
		p := filepath.Join(dir, "settings")
		if err := os.WriteFile(p, []byte(text), 0o644); err != nil {
			t.Fatal(err)
		}
		return p
	}
	flags := Settings{MinProto: 2, SeparatePhones: true}
	st, err := readSettings(write("# comment\n\nmin-proto = 3   # from Sunday\r\nSeparate-Phones=Off\n"), flags)
	if err != nil || st != (Settings{MinProto: 3}) {
		t.Fatalf("%+v, %v", st, err)
	}
	if st, err = readSettings(write("separate-phones = on\n"), Settings{MinProto: 4, MaxProto: 100, LinkPoolLow: 3, LinkPoolHigh: 4}); err != nil ||
		st != (Settings{MinProto: 4, MaxProto: 100, LinkPoolLow: 3, LinkPoolHigh: 4, SeparatePhones: true}) {
		t.Fatalf("a key left out keeps the flag's value: %+v, %v", st, err)
	}
	if st, err = readSettings(write("max-proto = 50\nmin-proto = 3\n"), Settings{MaxProto: 100, SeparatePhones: true}); err != nil ||
		st != (Settings{MinProto: 3, MaxProto: 50, SeparatePhones: true}) {
		t.Fatalf("max-proto: %+v, %v", st, err)
	}
	if st, err = readSettings(write("max-proto = 0\n"), Settings{MinProto: 3, MaxProto: 100, SeparatePhones: true}); err != nil ||
		st != (Settings{MinProto: 3, SeparatePhones: true}) {
		t.Fatalf("max-proto 0: %+v, %v", st, err)
	}
	pooled := Settings{MinProto: 3, LinkPoolLow: 3, LinkPoolHigh: 4}
	if st, err = readSettings(write("link-pool = 4-5\n"), pooled); err != nil || st.LinkPoolLow != 4 || st.LinkPoolHigh != 5 {
		t.Fatalf("link-pool 4-5: %+v, %v", st, err)
	}
	if st, err = readSettings(write("link-pool = off\n"), pooled); err != nil || st.LinkPoolLow != 0 || st.LinkPoolHigh != 0 {
		t.Fatalf("link-pool off: %+v, %v", st, err)
	}
	for _, bad := range []string{"min-proto = three\n", "min-proto = 70000\n", "separate-phones = maybe\n", "min-proto\n", "port = 1\n",
		"max-proto = -1\n", "max-proto = 70000\n", "max-proto = 1\n" /* below the flags' min-proto 2 */, "min-proto = 5\nmax-proto = 4\n",
		"link-pool = 4\n", "link-pool = 5-4\n", "link-pool = 0-4\n", "link-pool = a-b\n", "link-pool\n"} {
		if st, err := readSettings(write(bad), flags); err == nil || st != flags {
			t.Errorf("%q: %+v, %v (want an error and the flags' values)", bad, st, err)
		}
	}
	if _, err := readSettings(filepath.Join(dir, "missing"), flags); err == nil {
		t.Error("a missing file is no error")
	}
}

// The log's room names: the public room, Android's public room (the same hash as the game's), any other key.
func TestRoomName(t *testing.T) {
	var keyed [16]byte
	keyed[0], keyed[3] = 0xab, 0x01
	for _, c := range []struct {
		room [16]byte
		want string
	}{{[16]byte{}, "public"}, {phoneRoom, "phone"}, {keyed, "key ab000001000000000000000000000000"}} {
		if got := roomName(c.room); got != c.want {
			t.Errorf("roomName(%x) = %q, want %q", c.room, got, c.want)
		}
	}
	// runtime/net/ldn.c: the first 16 bytes of SHA-256("MHGURecomp matchmaking key:public-phone")
	if got := fmt.Sprintf("%x", phoneRoom[:4]); got != "4efa8642" {
		t.Errorf("phone room %s", got)
	}
}

// More hubs than ListMax: each answer is a random choice of hubs with a free place (full ones only when those run
// out), sorted (the fullest first), and repeated searches see more than ListMax of them.
func TestListRandomChoice(t *testing.T) {
	s := start(t, func(c *Config) {
		c.ListMax, c.MaxHubsPerIP, c.MaxConnsPerIP, c.ReqRate, c.ReqBurst = 4, 20, 100, 1000, 1000
	})
	full := map[uint64]bool{}
	for i := 0; i < 8; i++ {
		host(t, s, 0, byte(1+i%3))
	}
	for i := 0; i < 3; i++ {
		_, id := host(t, s, 0, 4)
		full[id] = true
	}
	seen := map[uint64]bool{}
	for n := 0; n < 30; n++ {
		c := dial(t, s)
		send(t, c, tList, header(2, 0))
		p := expect(t, c, tHubs)
		c.Close()
		if k := binary.LittleEndian.Uint32(p); k != 4 {
			t.Fatalf("%d hubs in an answer, want 4", k)
		}
		last := byte(255)
		for i := 0; i < 4; i++ {
			e := p[4+i*(8+netInfoSize):]
			id, players := binary.LittleEndian.Uint64(e), e[8+niNodeCount]
			if full[id] {
				t.Fatal("a full hub was listed while hubs with a free place were left out")
			}
			if players > last {
				t.Fatalf("answer not sorted: %d players after %d", players, last)
			}
			last = players
			seen[id] = true
		}
	}
	if len(seen) <= 4 {
		t.Fatalf("30 searches saw only %d hubs", len(seen))
	}
}

// testInfoCode: a NetworkInfo with MHGU's 200 bytes of advertise data, passcode field code (0xFFFF: none).
func testInfoCode(players byte, code uint16) []byte {
	i := testInfo(players)
	binary.LittleEndian.PutUint16(i[niAdvSize:], 200)
	binary.LittleEndian.PutUint16(i[niAdv+advPasscode:], code)
	return i
}

// testPairInfo: a NetworkInfo for 2 players with MHGU's advertise data, byte 0x1C = kind (0xFF: Hunter Search
// network, 1: hub), as the game sends them (0x14: the host's account id, here the one every game had before
// protocol 4).
func testPairInfo(kind byte) []byte {
	i := testInfoCode(1, 0xFFFF)
	i[niNodeMax] = 2
	binary.LittleEndian.PutUint32(i[niAdv+0x14:], 0x90abcdef)
	binary.LittleEndian.PutUint32(i[niAdv+0x18:], 0x12345678)
	i[niAdv+advHuntSearch] = kind
	return i
}

// What counts as a Hunter Search network: room for 2, 0xFF at 0x1C, whatever the host's account id at 0x14.
func TestHuntSearch(t *testing.T) {
	otherID := testPairInfo(0xFF) // (protocol 4: each install's own account id)
	binary.LittleEndian.PutUint64(otherID[niAdv+0x14:], 0x8123456789abcdef)
	four := testPairInfo(0xFF)
	four[niNodeMax] = 4
	short := testPairInfo(0xFF)
	binary.LittleEndian.PutUint16(short[niAdvSize:], advHuntSearch)
	for _, c := range []struct {
		name string
		info []byte
		want bool
	}{{"Hunter Search", testPairInfo(0xFF), true}, {"2-player hub", testPairInfo(1), false},
		{"another account id", otherID, true}, {"room for 4", four, false}, {"short advertise data", short, false},
		{"plain hub", testInfo(1), false}} {
		if got := huntSearch(c.info); got != c.want {
			t.Errorf("%s: huntSearch = %v, want %v", c.name, got, c.want)
		}
	}
}

// Hunter Search networks get places of their own after the hubs: never one of the ListMax hubs, at most
// ListSearchMax of them; a 2-player hub (1 at byte 0x1C) is a hub.
func TestListHunterSearchApart(t *testing.T) {
	s := start(t, func(c *Config) {
		c.ListMax, c.ListSearchMax, c.MaxHubsPerIP, c.MaxConnsPerIP, c.ReqRate, c.ReqBurst = 4, 2, 20, 100, 1000, 1000
	})
	hostInfo := func(info []byte) uint64 {
		c := dial(t, s)
		send(t, c, tHost, header(2, 0), info)
		return binary.LittleEndian.Uint64(expect(t, c, tHosted))
	}
	searches := map[uint64]bool{}
	for i := 0; i < 4; i++ {
		searches[hostInfo(testPairInfo(0xFF))] = true
	}
	otherID := testPairInfo(0xFF) // (protocol 4: the host's own account id at 0x14: still a Hunter Search network)
	binary.LittleEndian.PutUint64(otherID[niAdv+0x14:], 0x8123456789abcdef)
	searches[hostInfo(otherID)] = true
	hubs := map[uint64]bool{hostInfo(testPairInfo(1)): true}
	for i := 0; i < 5; i++ {
		hubs[hostInfo(testInfo(byte(1+i%3)))] = true
	}
	for n := 0; n < 20; n++ {
		c := dial(t, s)
		send(t, c, tList, header(2, 0))
		p := expect(t, c, tHubs)
		c.Close()
		if k := binary.LittleEndian.Uint32(p); k != 6 {
			t.Fatalf("%d entries in an answer, want 4 hubs + 2 Hunter Search", k)
		}
		for i := 0; i < 6; i++ {
			id := binary.LittleEndian.Uint64(p[4+i*(8+netInfoSize):])
			if i < 4 && !hubs[id] {
				t.Fatalf("entry %d is not a hub", i)
			}
			if i >= 4 && !searches[id] {
				t.Fatalf("entry %d is not a Hunter Search network", i)
			}
		}
	}
}

// Passcoded hubs come after open ones with room: left out while those fill the answer, listed after them otherwise.
func TestListPasscodedLast(t *testing.T) {
	s := start(t, func(c *Config) {
		c.ListMax, c.MaxHubsPerIP, c.MaxConnsPerIP, c.ReqRate, c.ReqBurst = 4, 20, 100, 1000, 1000
	})
	hostInfo := func(room byte, info []byte) uint64 {
		c := dial(t, s)
		send(t, c, tHost, header(2, room), info)
		return binary.LittleEndian.Uint64(expect(t, c, tHosted))
	}
	ids := func(room byte) []uint64 {
		c := dial(t, s)
		defer c.Close()
		send(t, c, tList, header(2, room))
		p := expect(t, c, tHubs)
		var out []uint64
		for i := 0; i < int(binary.LittleEndian.Uint32(p)); i++ {
			out = append(out, binary.LittleEndian.Uint64(p[4+i*(8+netInfoSize):]))
		}
		return out
	}

	// room 1: 5 open hubs with room (one with the field 0xFFFF, one without advertise data) and 2 passcoded
	coded := map[uint64]bool{}
	hostInfo(1, testInfoCode(1, 0xFFFF))
	for i := 0; i < 4; i++ {
		hostInfo(1, testInfo(byte(1+i%3)))
	}
	coded[hostInfo(1, testInfoCode(3, 0x84D2))] = true // 1234, everyone
	coded[hostInfo(1, testInfoCode(3, 0x0000))] = true // 0000, everyone but friends
	for n := 0; n < 30; n++ {
		for _, id := range ids(1) {
			if coded[id] {
				t.Fatal("a passcoded hub was listed while open hubs with room were left out")
			}
		}
	}

	// room 2: fewer hubs than ListMax: all listed, open with room, passcoded with room, then full
	full := hostInfo(2, testInfo(4))
	pass := hostInfo(2, testInfoCode(3, 0x84D2))
	open1 := hostInfo(2, testInfo(1))
	open2 := hostInfo(2, testInfoCode(2, 0xFFFF))
	got := ids(2)
	want := []uint64{open2, open1, pass, full}
	if len(got) != len(want) {
		t.Fatalf("%d hubs listed, want %d", len(got), len(want))
	}
	for i := range want {
		if got[i] != want[i] {
			t.Fatalf("order %x, want %x", got, want)
		}
	}
}

func TestUpdateAndClose(t *testing.T) {
	s := start(t, nil)
	hc, id := host(t, s, 0, 1)
	send(t, hc, tUpdate, testInfo(3))
	time.Sleep(100 * time.Millisecond)
	if l := list(t, s, 2, 0); l[id] == nil || l[id][niNodeCount] != 3 {
		t.Fatal("update not listed")
	}
	bad := testInfo(1)
	bad[niNodeCount] = 9
	send(t, hc, tUpdate, bad) // (the server drops the hub)
	time.Sleep(100 * time.Millisecond)
	if l := list(t, s, 2, 0); len(l) != 0 {
		t.Fatal("hub with a bad NetworkInfo still listed")
	}
}

func TestBadRequests(t *testing.T) {
	s := start(t, nil)
	c := dial(t, s)
	send(t, c, tHost, header(2, 0), testInfo(5)) // more players than the maximum
	expect(t, c, tError)
	c = dial(t, s)
	c.Write([]byte{0xff, 0xff, 0xff, 0x7f, 1}) // huge frame
	if _, _, err := readFrame(c, 100); err == nil {
		t.Fatal("connection still open")
	}
}

func TestJoinSpliceRelay(t *testing.T) {
	s := start(t, nil)
	hc, id := host(t, s, 0, 1)
	pc := dial(t, s)
	send(t, pc, tJoin, header(2, 0), u64(id))
	ticket := expect(t, hc, tIncoming)
	ac := dial(t, s)
	send(t, ac, tAttach, header(2, 0), ticket)
	hs := expect(t, ac, tSpliced)
	ps := expect(t, pc, tSpliced)
	if !bytes.Equal(hs[:4], ps[:4]) || bytes.Equal(hs[4:], ps[4:]) {
		t.Fatal("pair ids differ or secrets are the same")
	}
	// the link: bytes both ways, untouched
	ac.Write([]byte("from host"))
	pc.Write([]byte("from player"))
	b := make([]byte, 64)
	if n, _ := pc.Read(b); string(b[:n]) != "from host" {
		t.Fatalf("player got %q", b[:n])
	}
	if n, _ := ac.Read(b); string(b[:n]) != "from player" {
		t.Fatalf("host got %q", b[:n])
	}
	// UDP: the host announces itself, the player's datagram reaches it without the prefix
	ua := &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1), Port: s.Addr().Port}
	hu, _ := net.DialUDP("udp", nil, ua)
	pu, _ := net.DialUDP("udp", nil, ua)
	defer hu.Close()
	defer pu.Close()
	dgram := func(sec []byte, payload string) []byte {
		return append(append(append([]byte(udpMagic), ps[:4]...), sec...), payload...)
	}
	hu.Write(dgram(hs[4:12], ""))
	time.Sleep(50 * time.Millisecond)
	pu.Write(dgram(ps[4:12], "MHGDhello"))
	pu.Write(dgram(make([]byte, 8), "forged")) // wrong secret: dropped
	hu.SetReadDeadline(time.Now().Add(2 * time.Second))
	if n, _ := hu.Read(b); string(b[:n]) != "MHGDhello" {
		t.Fatalf("host got %q by UDP", b[:n])
	}
	hu.Write(dgram(hs[4:12], "MHGDack"))
	pu.SetReadDeadline(time.Now().Add(2 * time.Second))
	if n, _ := pu.Read(b); string(b[:n]) != "MHGDack" {
		t.Fatalf("player got %q by UDP", b[:n])
	}
	hu.SetReadDeadline(time.Now().Add(200 * time.Millisecond))
	if n, err := hu.Read(b); err == nil {
		t.Fatalf("forged datagram relayed: %q", b[:n])
	}
	// the player leaves: the host's side of the link closes
	pc.Close()
	ac.SetReadDeadline(time.Now().Add(2 * time.Second))
	if _, err := ac.Read(b); err == nil {
		t.Fatal("host's link still open")
	}
}

// Direct UDP: each end learns the other's address only after both asked; queries are never relayed.
func TestPeerAddress(t *testing.T) {
	s := start(t, nil)
	hc, id := host(t, s, 0, 1)
	pc := dial(t, s)
	send(t, pc, tJoin, header(2, 0), u64(id))
	ticket := expect(t, hc, tIncoming)
	ac := dial(t, s)
	send(t, ac, tAttach, header(2, 0), ticket)
	hs := expect(t, ac, tSpliced)
	ps := expect(t, pc, tSpliced)
	ua := &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1), Port: s.Addr().Port}
	hu, _ := net.DialUDP("udp", nil, ua)
	pu, _ := net.DialUDP("udp", nil, ua)
	defer hu.Close()
	defer pu.Close()
	query := func(sec []byte) []byte {
		return append(append(append([]byte(udpMagic), ps[:4]...), sec...), "MHGQ\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00"...)
	}
	b := make([]byte, 64)
	nothing := func(c *net.UDPConn, what string) {
		t.Helper()
		c.SetReadDeadline(time.Now().Add(200 * time.Millisecond))
		if n, err := c.Read(b); err == nil {
			t.Fatalf("%s: got %q", what, b[:n])
		}
	}
	answer := func(c *net.UDPConn, sec []byte, other *net.UDPConn) []byte {
		t.Helper()
		c.SetReadDeadline(time.Now().Add(2 * time.Second))
		n, err := c.Read(b)
		if err != nil || n != udpQuerySize || string(b[:4]) != peerAnswer || !bytes.Equal(b[4:8], ps[:4]) ||
			!bytes.Equal(b[8:16], sec) {
			t.Fatalf("answer %q, %v", b[:n], err)
		}
		want := other.LocalAddr().(*net.UDPAddr)
		if !net.IP(b[16:20]).Equal(want.IP) || int(binary.BigEndian.Uint16(b[20:])) != want.Port {
			t.Fatalf("address %v:%d, want %v", net.IP(b[16:20]), binary.BigEndian.Uint16(b[20:]), want)
		}
		return append([]byte(nil), b[24:32]...) // the direct key
	}
	hu.Write(query(hs[4:12])) // the host asks, the player has not: no answer, nothing relayed
	time.Sleep(50 * time.Millisecond)
	nothing(hu, "host's answer before the player asked")
	pu.Write(append(append(append([]byte(udpMagic), ps[:4]...), ps[4:12]...), ""...)) // the player only says where it is
	nothing(hu, "relayed query")
	pu.Write(query(make([]byte, 8))) // wrong secret
	nothing(pu, "answer to a forged query")
	pu.Write(query(ps[4:12]))
	pk := answer(pu, ps[4:12], hu)
	nothing(hu, "relayed query")
	hu.Write(query(hs[4:12]))
	if hk := answer(hu, hs[4:12], pu); !bytes.Equal(hk, pk) || bytes.Equal(hk, make([]byte, 8)) ||
		bytes.Equal(hk, hs[4:12]) || bytes.Equal(hk, ps[4:12]) {
		t.Fatalf("direct keys %x / %x: not one shared key of its own", hk, pk)
	}
	nothing(pu, "relayed query")
	short := append(append(append([]byte(udpMagic), ps[:4]...), ps[4:12]...), "MHGQ\x00\x00\x00\x00"...)
	pu.Write(short) // the old 24-byte query: no answer (and it is passed on as data, as an older server would)
	pu.SetReadDeadline(time.Now().Add(200 * time.Millisecond))
	if n, err := pu.Read(b); err == nil {
		t.Fatalf("answer to a short query: %q", b[:n])
	}
}

func TestHostDoesNotAnswer(t *testing.T) {
	s := start(t, func(c *Config) { c.HandshakeTime = 300 * time.Millisecond })
	hc, id := host(t, s, 0, 1)
	pc := dial(t, s)
	send(t, pc, tJoin, header(2, 0), u64(id))
	ticket := expect(t, hc, tIncoming)
	if code := binary.LittleEndian.Uint32(expect(t, pc, tError)); code != errNoAnswer {
		t.Fatalf("error %d", code)
	}
	ac := dial(t, s) // too late: the ticket is gone
	send(t, ac, tAttach, header(2, 0), ticket)
	expect(t, ac, tError)
}

func TestRateLimit(t *testing.T) {
	s := start(t, func(c *Config) { c.ReqRate, c.ReqBurst = 0.1, 3 })
	for i := 0; i < 3; i++ {
		list(t, s, 2, 0)
	}
	c := dial(t, s)
	send(t, c, tList, header(2, 0))
	if code := binary.LittleEndian.Uint32(expect(t, c, tError)); code != errBusy {
		t.Fatalf("error %d", code)
	}
}

// One address has at most maxUnconfirmed joins of a hub waiting for its host; one the host took (ATTACH) frees its
// place.
func TestUnconfirmedJoinsPerAddress(t *testing.T) {
	s := start(t, nil)
	hc, id := host(t, s, 0, 1)
	var waiting []*net.TCPConn
	var tickets [][]byte
	for i := 0; i < maxUnconfirmed; i++ {
		pc := dial(t, s)
		send(t, pc, tJoin, header(2, 0), u64(id))
		tickets = append(tickets, expect(t, hc, tIncoming))
		waiting = append(waiting, pc)
	}
	extra := func() *net.TCPConn {
		pc := dial(t, s)
		send(t, pc, tJoin, header(2, 0), u64(id))
		return pc
	}
	pc := extra()
	begun := time.Now()
	if code := binary.LittleEndian.Uint32(expect(t, pc, tError)); code != errBusy || time.Since(begun) > time.Second {
		t.Fatalf("join over the address's share: error %d after %v, want busy at once", code, time.Since(begun))
	}
	ac := dial(t, s) // the host takes the first: a place is free again
	send(t, ac, tAttach, header(2, 0), tickets[0])
	expect(t, ac, tSpliced)
	expect(t, waiting[0], tSpliced)
	extra()
	expect(t, hc, tIncoming)
}

// The per-address limits count an IPv6 address by its /64 (IPv4, mapped or not, as it is).
func TestIPKey(t *testing.T) {
	key := func(a string) string { return ipKey(net.ParseIP(a)) }
	if k := key("192.0.2.7"); k != "192.0.2.7" || key("::ffff:192.0.2.7") != k || key("192.0.2.8") == k {
		t.Fatalf("IPv4 keys: %q", k)
	}
	k := key("2001:db8:1:2:aaaa::1")
	if k != "2001:db8:1:2::/64" || key("2001:db8:1:2:ffff:ffff:ffff:ffff") != k || key("2001:db8:1:3::1") == k {
		t.Fatalf("IPv6 keys: %q", k)
	}
	cfg := DefaultConfig()
	cfg.MaxConnsPerIP = 2
	s := NewServer(cfg)
	if !s.admit(key("2001:db8:1:2::1")) || !s.admit(key("2001:db8:1:2::2")) {
		t.Fatal("first connections refused")
	}
	if s.admit(key("2001:db8:1:2:abcd::3")) {
		t.Fatal("a third address of the same /64 got past MaxConnsPerIP")
	}
	if !s.admit(key("2001:db8:1:3::1")) {
		t.Fatal("another /64 refused")
	}
}

func TestHubLimitPerIP(t *testing.T) {
	s := start(t, func(c *Config) { c.MaxHubsPerIP = 2 })
	host(t, s, 0, 1)
	host(t, s, 0, 1)
	c := dial(t, s)
	send(t, c, tHost, header(2, 0), testInfo(1))
	expect(t, c, tError)
}
