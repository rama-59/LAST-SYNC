package protocol

import (
	"bytes"
	"reflect"
	"strings"
	"testing"
)

// 全件が正確に復元され、破損・接続不正・最大長超過を拒否することを確認する。
func TestPlayerIdentityRoundTripAndBounds(t *testing.T) {
	original := []PlayerIdentityRecord{{Slot: 1, Generation: 345, ClientID: 2, Name: "日本語 Player"}, {Slot: 127, Generation: 1, ClientID: 3, Name: "Bot 1"}}
	payload, err := EncodePlayerIdentities(77, 123, original)
	if err != nil {
		t.Fatal(err)
	}
	stream, tick, got, err := DecodePlayerIdentities(payload)
	if err != nil || stream != 77 || tick != 123 || !reflect.DeepEqual(got, original) {
		t.Fatal(stream, tick, got, err)
	}
	for cut := range payload {
		if _, _, _, err := DecodePlayerIdentities(payload[:cut]); err == nil {
			t.Fatalf("truncation %d accepted", cut)
		}
	}
	for _, broken := range [][]byte{append(bytes.Clone(payload), 0), append([]byte{2}, payload[1:]...), append([]byte{1, 0}, payload[2:]...)} {
		if _, _, _, err := DecodePlayerIdentities(broken); err == nil {
			t.Fatal("malformed accepted")
		}
	}
	for _, name := range []string{"", "\xff", "a\nb", strings.Repeat("x", 81)} {
		bad := original[0]
		bad.Name = name
		if _, err := EncodePlayerIdentities(77, 1, []PlayerIdentityRecord{bad}); err == nil {
			t.Fatal("bad name accepted", name)
		}
	}
	if _, err := EncodePlayerIdentities(0, 1, original); err == nil {
		t.Fatal("zero stream accepted")
	}
	if _, err := EncodePlayerIdentities(77, 1, []PlayerIdentityRecord{original[0], original[0]}); err == nil {
		t.Fatal("duplicate slot accepted")
	}
	page := make([]PlayerIdentityRecord, 12)
	for i := range page {
		page[i] = PlayerIdentityRecord{Slot: byte(i), Generation: ^uint32(0), ClientID: uint32(i + 2), Name: strings.Repeat("x", 80)}
	}
	payload, err = EncodePlayerIdentities(1, 1, page)
	if err != nil || len(payload) > QuantizedPayloadBudget {
		t.Fatal("max name page overflow", len(payload), err)
	}
}
