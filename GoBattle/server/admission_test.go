// 試合の参加権、参加者と開始待機状態の管理を検証するテスト。

package server

import (
	"strings"
	"testing"
)

func prepared(t *testing.T, capacity int) admission {
	t.Helper()
	match := admission{}
	if !match.prepare("test", 2, capacity, 60000, 30000, 15000) {
		t.Fatal("prepare")
	}
	if !match.admit("one", strings.Repeat("a", 32), -1) {
		t.Fatal("admit one")
	}
	if !match.admit("two", strings.Repeat("b", 32), -1) {
		t.Fatal("admit two")
	}
	return match
}

func TestAdmissionCountdownExtensionAndRejoin(t *testing.T) {
	a, b, c := strings.Repeat("a", 32), strings.Repeat("b", 32), strings.Repeat("c", 32)
	match := prepared(t, 3)
	if match.authorize(c) != nil {
		t.Fatal("unknown ticket")
	}
	if match.admit("bad", strings.Repeat("0", 32), -1) {
		t.Fatal("zero ticket")
	}
	match.joined(match.authorize(a), 2, 1000)
	match.joined(match.authorize(b), 3, 10000)
	if match.update(60999) != 0 {
		t.Fatal("early countdown")
	}
	match.update(61000)
	if match.countdownRemaining(61000) != 10000 {
		t.Fatal("full ten second countdown")
	}
	if match.update(70999) != 0 {
		t.Fatal("early start")
	}
	if match.update(71000) != 1 {
		t.Fatal("start missing")
	}
	if match.admit("three", c, -1) {
		t.Fatal("new player after start")
	}
	match.left(match.findClient(2))
	if match.authorize(a) == nil {
		t.Fatal("original rejoin denied")
	}
	match.joined(match.authorize(a), 2, 72000)
	if match.findClient(2).clientID != 2 {
		t.Fatal("identity changed")
	}
	match = prepared(t, 3)
	match.joined(match.authorize(a), 2, 1000)
	match.joined(match.authorize(b), 3, 10000)
	match.left(match.findClient(2))
	match.joined(match.authorize(a), 2, 10000)
	if !match.extended {
		t.Fatal("same-poll drop/recovery must extend")
	}
	match.update(91000)
	if match.countdownRemaining(91000) != 10000 {
		t.Fatal("90s extended wait")
	}
	if match.update(100999) != 0 {
		t.Fatal("extended early start")
	}
	if match.update(101000) != 1 {
		t.Fatal("extended start")
	}
}

func TestAdmissionZeroClockLatePollAndEmptyGrace(t *testing.T) {
	a, b := strings.Repeat("a", 32), strings.Repeat("b", 32)
	match := prepared(t, 2)
	match.joined(match.authorize(a), 2, 0)
	match.joined(match.authorize(b), 3, 0)
	match.update(0)
	if match.countdownRemaining(0) != 10000 {
		t.Fatal("zero clock countdown")
	}
	match.left(match.findClient(2))
	match.left(match.findClient(3))
	if match.update(10000) != 2 {
		t.Fatal("empty cancels at exact deadline")
	}
	match = prepared(t, 3)
	match.joined(match.authorize(a), 2, 1000)
	if match.update(100000) != 0 {
		t.Fatal("late poll skipped countdown")
	}
	if match.countdownRemaining(100000) != 10000 {
		t.Fatal("late poll full countdown")
	}
	if match.update(110000) != 1 {
		t.Fatal("late start")
	}
	if match.authorize(b) != nil {
		t.Fatal("unjoined original member after start")
	}
	match.left(match.findClient(2))
	if match.update(120000) != 0 {
		t.Fatal("no disconnect grace")
	}
	if match.update(179999) != 0 {
		t.Fatal("grace too short")
	}
	if match.update(180000) != 2 {
		t.Fatal("empty match not cancelled")
	}
}
