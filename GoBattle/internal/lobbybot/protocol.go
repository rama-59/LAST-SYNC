// Package lobbybot performs the normal persistent-TCP lobby admission before
// reusing loadbot's UDP client. Credentials stay in memory only.
package lobbybot

import (
	"encoding/binary"
	"encoding/hex"
	"errors"
	"io"
	"net"
	"strconv"
	"strings"
	"unicode"
	"unicode/utf8"
)

const (
	opJoin        byte = 1  // 入室要求。
	opSnapshot    byte = 2  // ロビー状態の通知。
	opReady       byte = 3  // 準備完了の要求。
	opPing        byte = 4  // 往復時間計測の要求。
	opPong        byte = 5  // 往復時間計測の応答。
	opLatency     byte = 6  // 計測した遅延の通知。
	opReadyResult byte = 7  // 準備完了要求の結果。
	opChat        byte = 9  // チャットの受信通知。
	opMatch       byte = 10 // マッチ成立（バトルサーバーの割り当て）。
	opFailed      byte = 11 // バトルサーバーへの入場失敗の報告。
	opError       byte = 12 // エラー通知。
	opSucceeded   byte = 13 // バトルサーバーへの入場成功の報告。
	opLeave       byte = 14 // 退室。
	opReadyMatch  byte = 22
	opReadyMode   byte = 23
	maxFrame           = 4096 // 1フレームの最大長（byte）。
)

// errProtocol はロビーからの応答が不正なときに返す。
var errProtocol = errors.New("invalid lobby response")

// frame はロビー TCP プロトコルの1フレーム。
type frame struct {
	opcode  byte   // 命令の種類（op* 定数）。
	request uint32 // 要求ID（応答との対応付け用、通知では 0）。
	payload []byte // 本文。
}

// readFrame は長さ付きフレーム（長さ4B＋命令1B＋要求ID4B＋本文）を1つ読む。
func readFrame(reader io.Reader) (frame, error) {
	var header [4]byte
	if _, err := io.ReadFull(reader, header[:]); err != nil {
		return frame{}, errors.New("lobby connection closed or timed out")
	}
	length := binary.BigEndian.Uint32(header[:])
	if length < 5 || length > maxFrame {
		return frame{}, errProtocol
	}
	body := make([]byte, int(length))
	if _, err := io.ReadFull(reader, body); err != nil {
		return frame{}, errors.New("incomplete lobby frame")
	}
	return frame{body[0], binary.BigEndian.Uint32(body[1:]), body[5:]}, nil
}

// writeFrame はフレームを1つ書き込む。部分書き込みでも全体を送り切る。
func writeFrame(writer io.Writer, f frame) error {
	if len(f.payload) > maxFrame-5 {
		return errProtocol
	}
	data := make([]byte, 9+len(f.payload))
	binary.BigEndian.PutUint32(data, uint32(5+len(f.payload)))
	data[4] = f.opcode
	binary.BigEndian.PutUint32(data[5:], f.request)
	copy(data[9:], f.payload)
	for len(data) > 0 {
		n, err := writer.Write(data)
		if err != nil {
			return errors.New("lobby write failed")
		}
		if n <= 0 || n > len(data) {
			return errors.New("lobby short write")
		}
		data = data[n:]
	}
	return nil
}

// wireString は文字列を長さ2B付きの通信形式にする。
func wireString(value string) []byte {
	result := make([]byte, 2+len(value))
	binary.BigEndian.PutUint16(result, uint16(len(value)))
	copy(result[2:], value)
	return result
}

// decoder はフレーム本文を先頭から読む。不足したら invalid を立てる。
type decoder struct {
	data    []byte // 未読の残り。
	invalid bool   // 読み取りに失敗したなら true。
}

// take は先頭から n byte を取り出す。足りなければ invalid を立てて nil を返す。
func (d *decoder) take(n int) []byte {
	if n < 0 || n > len(d.data) {
		d.invalid = true
		return nil
	}
	value := d.data[:n]
	d.data = d.data[n:]
	return value
}

// number は 4byte の整数（ビッグエンディアン）を読む。
func (d *decoder) number() uint32 {
	b := d.take(4)
	if len(b) != 4 {
		return 0
	}
	return binary.BigEndian.Uint32(b)
}

// text は長さ2B付きの UTF-8 文字列を読む。
func (d *decoder) text() string {
	prefix := d.take(2)
	if len(prefix) != 2 {
		return ""
	}
	value := d.take(int(binary.BigEndian.Uint16(prefix)))
	if !utf8.Valid(value) {
		d.invalid = true
	}
	return string(value)
}

// done はエラーなく本文を最後まで読み切ったかを返す。
func (d *decoder) done() bool { return !d.invalid && len(d.data) == 0 }

// assignment はマッチ成立時にロビーが割り当てたバトルサーバー情報。
type assignment struct {
	address string   // バトルサーバーのアドレス。
	name    string   // バトルで使う表示名。
	ticket  [16]byte // 入場チケット。
	match   string   // 試合ID。
}

// event はロビーから受信したフレームを解釈した結果。
type event struct {
	opcode              byte        // フレームの命令の種類。
	request             uint32      // 対応する要求ID。
	player, name, state string      // プレイヤーID、表示名、ロビー上の状態（idle・playing など）。
	accepted            bool        // 要求が受理されたなら true。
	assignment          *assignment // マッチ成立時の割り当て。
}

// validText は表示名などが 1〜maximum byte の正しい UTF-8 で、空白だけでも制御文字入りでもないかを返す。
func validText(value string, maximum int) bool {
	if len(value) < 1 || len(value) > maximum || !utf8.ValidString(value) || strings.TrimSpace(value) == "" {
		return false // 空・長すぎる・壊れた UTF-8・空白だけの文字列は使えない。
	}
	for _, r := range value {
		if unicode.IsControl(r) {
			return false // 制御文字は表示を崩すため使えない。
		}
	}
	return true
}

// parseState はロビー状態の文字列を解釈する。assigned・playing の場合はバトルサーバーの割り当ても取り出す。
func parseState(value string) (string, *assignment, error) {
	fields := strings.Fields(value)
	if len(fields) == 1 {
		switch fields[0] {
		case "idle", "queued", "preparing", "result":
			return fields[0], nil, nil
		}
	}
	if len(fields) > 0 && fields[0] == "result" {
		return "result", nil, nil
	}
	if len(fields) != 5 || (fields[0] != "assigned" && fields[0] != "playing") {
		return "", nil, errProtocol
	}
	if fields[1] == "" || strings.ContainsAny(fields[1], "\x00/\\@?#[]") {
		return "", nil, errProtocol
	}
	// Require an address without whitespace, a numeric port, and the server's
	// lowercase 16-byte ticket. Never include the received state in errors.
	port, err := strconv.Atoi(fields[2])
	if err != nil || port < 1 || port > 65535 {
		return "", nil, errProtocol
	}
	if len(fields[3]) != 32 || strings.ToLower(fields[3]) != fields[3] {
		return "", nil, errProtocol
	}
	ticket, err := hex.DecodeString(fields[3])
	if err != nil {
		return "", nil, errProtocol
	}
	if len(fields[4]) < 1 || len(fields[4]) > 64 {
		return "", nil, errProtocol
	}
	for _, c := range fields[4] {
		if !(c >= 'a' && c <= 'z' || c >= 'A' && c <= 'Z' || c >= '0' && c <= '9' || c == '-') {
			return "", nil, errProtocol
		}
	}
	result := &assignment{address: net.JoinHostPort(fields[1], strconv.Itoa(port)), match: fields[4]}
	copy(result.ticket[:], ticket)
	if result.ticket == [16]byte{} {
		return "", nil, errProtocol
	}
	return fields[0], result, nil
}

// parseEvent は受信したフレームを種類ごとに解釈して event にする。
func parseEvent(f frame) (event, error) {
	e := event{opcode: f.opcode, request: f.request}
	d := decoder{data: f.payload}
	switch f.opcode {
	case opSnapshot:
		e.player = d.text()
		e.name = d.text()
		d.number()
		d.number()
		e.state = d.text()
		message := d.text()
		if !validText(e.player, 64) || !validText(e.name, 48) {
			return e, errProtocol
		}
		phase, a, err := parseState(e.state)
		if err != nil {
			return e, err
		}
		e.state = phase
		e.assignment = a
		if message != "" {
			return e, errors.New("lobby reported a state failure")
		}
	case opReadyResult:
		b := d.take(1)
		if len(b) != 1 || b[0] > 1 {
			return e, errProtocol
		}
		e.accepted = b[0] == 1
		state := d.text()
		reason := d.text()
		phase, a, err := parseState(state)
		if err != nil {
			return e, err
		}
		e.state = phase
		e.assignment = a
		if !e.accepted || reason != "" {
			return e, errors.New("lobby rejected Ready")
		}
	case opMatch:
		state := d.text()
		phase, a, err := parseState(state)
		if err != nil || phase != "assigned" {
			return e, errProtocol
		}
		e.state = phase
		e.assignment = a
	case opPing, opLatency:
		d.number()
	case opChat:
		d.number()
		name := d.text()
		text := d.text()
		if !validText(name, 48) || !validText(text, 512) {
			return e, errProtocol
		}
	case opError:
		d.text()
		if !d.done() {
			return e, errProtocol
		}
		return e, errors.New("lobby rejected the request")
	default:
		return e, errProtocol
	}
	if !d.done() {
		return e, errProtocol
	}
	return e, nil
}
