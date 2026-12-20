// チャット文字列の入力検証を検証するテスト。

package protocol

import (
	"encoding/binary"
	"strings"
	"testing"
)

func TestAuthoritativeChatTextValidation(t *testing.T) {
	for _, text := range []string{"", " \u3000 ", "line\nline", "a\t", "\u0085", "a\x00b", string([]byte{0xff}), string([]byte{0xc3}), strings.Repeat("a", 513)} {
		packet := make([]byte, 6+len(text))
		binary.BigEndian.PutUint16(packet[4:], uint16(len(text)))
		copy(packet[6:], text)
		if _, err := AuthoritativeChat(packet, 2); err == nil {
			t.Errorf("accepted invalid text %q", text)
		}
	}
	for _, text := range []string{" 日本語 ", strings.Repeat("a", 512)} {
		packet := make([]byte, 6+len(text))
		binary.BigEndian.PutUint16(packet[4:], uint16(len(text)))
		copy(packet[6:], text)
		got, err := AuthoritativeChat(packet, 2)
		if err != nil {
			t.Fatalf("valid text changed: %v", err)
		}
		if binary.BigEndian.Uint32(got) != 2 {
			t.Fatal("sender was not replaced")
		}
		if string(got[6:]) != text {
			t.Fatal("valid text changed")
		}
	}
}
