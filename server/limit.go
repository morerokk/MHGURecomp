package main

import (
	"sync"
	"time"
)

// bucket is a token bucket: rate tokens a second, at most burst saved up.
type bucket struct {
	mu          sync.Mutex
	rate, burst float64
	tokens      float64
	last        time.Time
}

func newBucket(rate, burst float64) *bucket {
	return &bucket{rate: rate, burst: burst, tokens: burst, last: time.Now()}
}

func (b *bucket) refill(now time.Time) {
	b.tokens += now.Sub(b.last).Seconds() * b.rate
	if b.tokens > b.burst {
		b.tokens = b.burst
	}
	b.last = now
}

// take spends n tokens if there are that many.
func (b *bucket) take(n float64) bool {
	b.mu.Lock()
	defer b.mu.Unlock()
	b.refill(time.Now())
	if b.tokens < n {
		return false
	}
	b.tokens -= n
	return true
}

// wait spends n tokens and returns how long to wait before they are really there (a debt is paid by waiting).
func (b *bucket) wait(n float64) time.Duration {
	b.mu.Lock()
	defer b.mu.Unlock()
	b.refill(time.Now())
	b.tokens -= n
	if b.tokens >= 0 {
		return 0
	}
	return time.Duration(-b.tokens / b.rate * float64(time.Second))
}

// latest applies frames that each carry a whole state (a hub's NetworkInfo, its mod list) at most once per every: one
// that comes sooner is held until its turn, and a newer one replaces the one held. So the last one sent is always
// applied, at most every late, and a sender can't make apply run more often than that, however many it sends.
type latest struct {
	every time.Duration
	apply func(p []byte) // (called with mu held)

	mu      sync.Mutex
	next    time.Time // when the next may be applied at once
	held    []byte
	holding bool
	stopped bool
}

func (l *latest) put(p []byte) {
	l.mu.Lock()
	defer l.mu.Unlock()
	if l.stopped {
		return
	}
	now := time.Now()
	if !l.holding && !now.Before(l.next) {
		l.next = now.Add(l.every)
		l.apply(p)
		return
	}
	l.held = p
	if !l.holding {
		l.holding = true
		time.AfterFunc(l.next.Sub(now), l.flush)
	}
}

func (l *latest) flush() {
	l.mu.Lock()
	defer l.mu.Unlock()
	if !l.holding || l.stopped {
		return
	}
	l.next = time.Now().Add(l.every)
	l.apply(l.held)
	l.held, l.holding = nil, false
}

// stop: nothing is applied once it returns (a held frame is dropped).
func (l *latest) stop() {
	l.mu.Lock()
	l.stopped, l.held = true, nil
	l.mu.Unlock()
}
