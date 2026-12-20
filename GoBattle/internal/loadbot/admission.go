// Lobby-approved handshake construction; credentials never enter result output.
package loadbot

import (
	"encoding/binary"
	"fmt"

	"hkframework/battle/protocol"
)

// admissionPayload はロビーから得た入場許可を Handshake 本文に符号化する。Nonce にはボット番号+1を使う。
func admissionPayload(index int, admission *Admission) ([]byte, error) {
	if admission == nil || admission.Ticket == [16]byte{} {
		return nil, fmt.Errorf("invalid admission ticket")
	}
	name := admission.Name
	payload := make([]byte, 28+len(name))
	binary.BigEndian.PutUint16(payload, protocol.QuantizedProtocolVersion)
	payload[2] = byte(len(name))
	copy(payload[3:], name)
	offset := 3 + len(name)
	copy(payload[offset:offset+16], admission.Ticket[:])
	payload[offset+16] = 1
	binary.BigEndian.PutUint64(payload[offset+17:], uint64(index+1))
	if _, err := protocol.DecodeJoin(payload); err != nil {
		return nil, fmt.Errorf("invalid admission name")
	}
	return payload, nil
}
