// 信頼配送の送信待ち、再送と受信確認を検証するテスト。

package protocol

import (
	"bytes"
	"testing"
)

func TestCPPReliableFixture(t *testing.T) {
	expected := []ReliableEntry{{1, RuntimeSettings, []byte{0, 0, 0, 1}}, {2, Ping, []byte{1, 2, 3, 4, 5, 6, 7, 8}}}
	data := fixture(t, "reliable-bundle.bin")
	encoded, err := EncodeReliable(expected)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(encoded, data) {
		t.Fatal("C++ reliable bytes differ")
	}
	entries, err := DecodeReliable(data)
	if err != nil {
		t.Fatal(err)
	}
	if len(entries) != 2 {
		t.Fatal(entries)
	}
	for index, entry := range entries {
		if entry.Sequence != expected[index].Sequence {
			t.Fatal(entry)
		}
		if entry.Type != expected[index].Type {
			t.Fatal(entry)
		}
		if !bytes.Equal(entry.Payload, expected[index].Payload) {
			t.Fatal(entry)
		}
	}
	for length := 0; length < len(data); length++ {
		if _, err := DecodeReliable(data[:length]); err == nil {
			t.Fatal("truncation accepted", length)
		}
	}
	if _, err := DecodeReliable(append(data, 0)); err == nil {
		t.Fatal("trailing byte accepted")
	}
	if _, err := EncodeReliable([]ReliableEntry{{1, Reliable, nil}}); err == nil {
		t.Fatal("nested bundle accepted")
	}
}

func TestReliableLossOrderAndAck(t *testing.T) {
	var sender, receiver ReliableChannel
	input := []byte{7}
	if err := sender.Queue(RuntimeSettings, input); err != nil {
		t.Fatal(err)
	}
	input[0] = 9
	if err := sender.Queue(Ping, []byte{8}); err != nil {
		t.Fatal(err)
	}
	// 先頭が欠けた通知は適用せず、再送が来るまで ACK を進めない。
	later, _ := EncodeReliable([]ReliableEntry{{2, Ping, []byte{8}}})
	accepted, err := receiver.Receive(later)
	if err != nil {
		t.Fatal(err)
	}
	if len(accepted) != 0 {
		t.Fatal("out of order delivered")
	}
	if receiver.Ack() != 0 {
		t.Fatal("ACK advanced over gap")
	}
	bundle, err := sender.Bundle()
	if err != nil {
		t.Fatal(err)
	}
	retry, _ := sender.Bundle()
	if !bytes.Equal(bundle, retry) {
		t.Fatal("retransmission changed")
	}
	accepted, err = receiver.Receive(retry)
	if err != nil {
		t.Fatal(err)
	}
	if len(accepted) != 2 {
		t.Fatal(accepted)
	}
	if accepted[0].Payload[0] != 7 {
		t.Fatal("queued data aliases caller")
	}
	accepted, _ = receiver.Receive(bundle)
	if len(accepted) != 0 {
		t.Fatal("duplicate delivered")
	}
	sender.OnAck(1)
	if sender.Pending() != 1 {
		t.Fatal("cumulative ACK removed wrong entries")
	}
	sender.OnAck(receiver.Ack())
	if sender.Pending() != 0 {
		t.Fatal("acknowledged entries remain")
	}
}

func TestReliableWrapCapacityAndAtomicRead(t *testing.T) {
	sender := ReliableChannel{nextSend: 65535, hasSent: true}
	receiver := ReliableChannel{lastReceived: 65534, hasReceived: true}
	for index := 0; index < 2; index++ {
		if err := sender.Queue(Ping, []byte{1}); err != nil {
			t.Fatal(err)
		}
	}
	data, _ := sender.Bundle()
	if _, err := receiver.Receive(data[:len(data)-1]); err == nil {
		t.Fatal("invalid bundle accepted")
	}
	if receiver.Ack() != 65534 {
		t.Fatal("partial invalid bundle applied")
	}
	entries, err := receiver.Receive(data)
	if err != nil {
		t.Fatal(err)
	}
	if len(entries) != 2 {
		t.Fatal(entries)
	}
	if receiver.Ack() != 0 {
		t.Fatal("receive sequence did not wrap")
	}
	sender.OnAck(0)
	if sender.Pending() != 0 {
		t.Fatal("wrapped ACK failed")
	}
	var full ReliableChannel
	for index := 0; index < MaxReliableBacklog; index++ {
		if err := full.Queue(Ping, nil); err != nil {
			t.Fatal(err)
		}
	}
	if err := full.Queue(Ping, nil); err != ErrBacklog {
		t.Fatal("overflow did not fail", err)
	}
	if _, err := full.Bundle(); err != ErrBacklog {
		t.Fatal("failed channel still sends")
	}
	var oversized ReliableChannel
	if err := oversized.Queue(Ping, make([]byte, 1195)); err == nil {
		t.Fatal("untransmittable entry accepted")
	}
	if oversized.Pending() != 0 {
		t.Fatal("invalid queue changed backlog")
	}
}
