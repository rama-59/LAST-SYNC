// チャット記録の永続化、再読込と重複検出を担当するファイル。

// TCPロビーチャットの追記保存と管理者向けページ読取りを担当する。期限削除は行わない。
package lobby

import (
	"bufio"
	"bytes"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"io"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"unicode/utf8"
)

// TCP_CHAT_MAX_RECORD_BYTES は保存ファイル1行（チャット1件）の最大長（byte）。
const TCP_CHAT_MAX_RECORD_BYTES = 8192

// アーカイブは削除もローテーションもしない。ディスクを使い切らないよう、追記量に上限を設ける。
// 上限に達した後は保存できないため、チャットは停止する。運用者がファイルを退避して再起動する。
const TCP_CHAT_MAX_ARCHIVE_BYTES int64 = 256 * 1024 * 1024

// TCPChatRecordのMessageIDはクライアントが生成した128-bit乱数の小文字16進表現。
// PlayerIDとUnixSecondsはサーバー側で確定した投稿者ID・投稿時刻を保存する。
type TCPChatRecord struct {
	MessageID   string `json:"message_id"`   // メッセージID（128-bit 乱数の小文字16進）。
	PlayerID    string `json:"player_id"`    // 投稿者のプレイヤーID。
	Name        string `json:"name"`         // 投稿時の表示名。
	Text        string `json:"text"`         // 本文。
	UnixSeconds int64  `json:"unix_seconds"` // 投稿時刻（Unix 秒）。
}

// Appendの失敗試験に必要なI/Oだけを切り出す。読み出しは起動時の再生処理に限定する。
type tcpChatArchiveFile interface {
	Write([]byte) (int, error)
	Sync() error
	Close() error
}

// TCPChatStoreは追記ファイルとMessageIDの索引を所有する。mutexで重複確認からSyncまでを直列化する。
// isQuarantinedはI/O結果が不確定になった状態で、再オープンによる回復まで追加保存を止める。
type TCPChatStore struct {
	mutex         sync.Mutex                 // 以下の状態を保護し、重複確認から Sync までを直列化する。
	archiveFile   tcpChatArchiveFile         // 追記先の保存ファイル。
	recordDigests map[string]chatRecordIndex // MessageID→記録の索引（重複照合とページ位置）。
	reader        io.ReaderAt                // 履歴ページの読み出しに使う保存ファイル。
	isClosed      bool                       // Close 済みなら true。
	isQuarantined bool                       // I/O 結果が不確定になり、追記を止めているなら true。
	// 現在のファイル長と追記量の上限。mutexで保護する。
	archiveByteCount    int64
	maximumArchiveBytes int64 // 保存ファイルの上限サイズ（byte）。
}

// chatRecordIndexは重複照合と次ページ位置だけを保持し、発言本文はメモリに蓄積しない。
type chatRecordIndex struct {
	Digest     [sha256.Size]byte // 記録内容の SHA-256。同じ MessageID で内容が違う投稿を検出する。
	NextOffset int64             // この記録の直後のファイル位置（次ページの読み出し開始位置）。
}

// OpenTCPChatStoreはOSの排他ロックを取得してから、JSONLを逐次再生する。
// 内容の壊れた完全行は保存したままエラーにし、改行のない最終部分だけを切り捨てる。
func OpenTCPChatStore(_path string) (*TCPChatStore, error) {
	if strings.TrimSpace(_path) == "" {
		// 保存先がない状態を、保存成功として扱わない。
		return nil, errors.New("chat archive path is required")
	}

	directoryPath := filepath.Dir(_path)
	if directoryError := os.MkdirAll(directoryPath, 0700); directoryError != nil {
		return nil, errors.New("chat archive directory could not be created")
	}
	archiveFile, openError := os.OpenFile(_path, os.O_CREATE|os.O_RDWR, 0600)
	if openError != nil {
		return nil, errors.New("chat archive could not be opened")
	}

	// 以後の初期化失敗は必ずハンドルを閉じ、OSロックも解放する。
	isInitialized := false
	defer func() {
		if !isInitialized {
			_ = archiveFile.Close()
		}
	}()
	if lockError := lockTCPChatFile(archiveFile); lockError != nil {
		return nil, errors.New("chat archive is unavailable for exclusive access")
	}

	recordDigests, replayError := replayTCPChatArchive(archiveFile)
	if replayError != nil {
		return nil, replayError
	}

	// Windowsの追記専用ハンドルではTruncateできないため、読み書きハンドルを使う。
	// OSロックとmutexでwriterを一つに限定し、回復後の末尾位置から順次追記する。
	archiveByteCount, seekError := archiveFile.Seek(0, io.SeekEnd)
	if seekError != nil {
		return nil, errors.New("chat archive append position could not be established")
	}

	// 前回Syncに失敗した完全行も、再起動時に同期できてから重複判定へ利用する。
	if syncError := archiveFile.Sync(); syncError != nil {
		return nil, errors.New("chat archive recovery could not be synchronized")
	}
	if directoryError := syncTCPChatDirectory(directoryPath); directoryError != nil {
		return nil, errors.New("chat archive directory could not be synchronized")
	}

	isInitialized = true
	return &TCPChatStore{
		archiveFile:         archiveFile,
		reader:              archiveFile,
		recordDigests:       recordDigests,
		archiveByteCount:    archiveByteCount,
		maximumArchiveBytes: TCP_CHAT_MAX_ARCHIVE_BYTES,
	}, nil
}

// validateTCPChatRecordは保存前と起動時の再生で共通の項目検証を行い、不正なID・文字列・時刻を拒否する。
func validateTCPChatRecord(_record TCPChatRecord) error {
	if len(_record.MessageID) != 32 {
		return errors.New("invalid chat message identifier")
	}
	if strings.ToLower(_record.MessageID) != _record.MessageID {
		return errors.New("invalid chat message identifier")
	}
	if _, decodeError := hex.DecodeString(_record.MessageID); decodeError != nil {
		return errors.New("invalid chat message identifier")
	}
	if !ValidTCPText(_record.PlayerID, 64) {
		return errors.New("invalid chat player identifier")
	}
	if !ValidTCPText(_record.Name, TCP_MAX_NAME) {
		return errors.New("invalid chat display name")
	}
	if !ValidTCPText(_record.Text, TCP_MAX_CHAT) {
		return errors.New("invalid chat text")
	}
	if _record.UnixSeconds < 0 {
		return errors.New("invalid chat timestamp")
	}
	return nil
}

// tcpChatPayloadDigestは同一MessageIDの再送が同じ名前・本文かを比較するためのハッシュを作る。
func tcpChatPayloadDigest(_record TCPChatRecord) [sha256.Size]byte {
	// Name/Textでは制御文字を拒否済みなので、NUL区切りはデータと衝突しない。
	// 再接続で変わるPlayerIDと、再送で変わる時刻は重複判定から除外する。
	return sha256.Sum256([]byte(_record.Name + "\x00" + _record.Text))
}

// decodeTCPChatRecordはJSONLの完全な1行を厳密に読み、未知の項目・必須値の欠落・余分なJSONを拒否する。
func decodeTCPChatRecord(_line []byte) (TCPChatRecord, error) {
	if !utf8.Valid(_line) {
		// encoding/jsonは不正UTF-8を置換するため、デコード前に拒否する。
		return TCPChatRecord{}, errors.New("invalid complete chat archive record")
	}

	// ポインタで時刻の欠落を区別する。UnixSeconds=0自体は正当な値として扱う。
	var storedRecord struct {
		MessageID   string `json:"message_id"`
		PlayerID    string `json:"player_id"`
		Name        string `json:"name"`
		Text        string `json:"text"`
		UnixSeconds *int64 `json:"unix_seconds"`
	}
	decoder := json.NewDecoder(bytes.NewReader(_line))
	decoder.DisallowUnknownFields()
	if decodeError := decoder.Decode(&storedRecord); decodeError != nil {
		// エラー本文には保存内容が含まれ得るため、固定メッセージだけを返す。
		return TCPChatRecord{}, errors.New("invalid complete chat archive record")
	}
	var trailingValue any
	if trailingError := decoder.Decode(&trailingValue); trailingError != io.EOF {
		return TCPChatRecord{}, errors.New("invalid complete chat archive record")
	}
	if storedRecord.UnixSeconds == nil {
		return TCPChatRecord{}, errors.New("invalid complete chat archive record")
	}

	record := TCPChatRecord{
		MessageID:   storedRecord.MessageID,
		PlayerID:    storedRecord.PlayerID,
		Name:        storedRecord.Name,
		Text:        storedRecord.Text,
		UnixSeconds: *storedRecord.UnixSeconds,
	}
	if validationError := validateTCPChatRecord(record); validationError != nil {
		return TCPChatRecord{}, errors.New("invalid complete chat archive record")
	}
	return record, nil
}

// replayTCPChatArchiveは保存済みIDと内容ハッシュの索引を復元する。完全行の破損は拒否し、未完了の末尾だけを回復対象にする。
func replayTCPChatArchive(_archiveFile *os.File) (map[string]chatRecordIndex, error) {
	recordDigests := make(map[string]chatRecordIndex)
	reader := bufio.NewReaderSize(_archiveFile, TCP_CHAT_MAX_RECORD_BYTES+1)
	var completeByteCount int64
	isOversizedLine := false

	for {
		line, readError := reader.ReadSlice('\n')
		if readError == bufio.ErrBufferFull {
			// 巨大な壊れた末尾でもメモリを増やさない。改行またはEOFまで固定バッファで進める。
			isOversizedLine = true
			continue
		}
		if readError == io.EOF {
			if isOversizedLine {
				if truncateError := _archiveFile.Truncate(completeByteCount); truncateError != nil {
					return nil, errors.New("incomplete chat archive tail could not be recovered")
				}
			} else if len(line) != 0 {
				// 改行はコミット対象レコードの境界。JSONとして読めても改行なしなら未完了扱い。
				if truncateError := _archiveFile.Truncate(completeByteCount); truncateError != nil {
					return nil, errors.New("incomplete chat archive tail could not be recovered")
				}
			}
			return recordDigests, nil
		}
		if readError != nil {
			return nil, errors.New("chat archive could not be read")
		}
		if isOversizedLine {
			// 改行済みの壊れたレコードは消さず、アーカイブ全体の利用を拒否する。
			return nil, errors.New("complete chat archive record exceeds limit")
		}
		if len(line) > TCP_CHAT_MAX_RECORD_BYTES {
			return nil, errors.New("complete chat archive record exceeds limit")
		}

		record, decodeError := decodeTCPChatRecord(line)
		if decodeError != nil {
			return nil, decodeError
		}
		payloadDigest := tcpChatPayloadDigest(record)
		if previousDigest, isExisting := recordDigests[record.MessageID]; isExisting {
			if previousDigest.Digest != payloadDigest {
				return nil, errors.New("conflicting chat message identifier in archive")
			}
		} else {
			recordDigests[record.MessageID] = chatRecordIndex{payloadDigest, completeByteCount + int64(len(line))}
		}
		completeByteCount += int64(len(line))
	}
}

// AppendはJSONLへの全量書き込みとSyncが両方成功した場合だけ成功を返す。
// 呼び出し側は成功後に配信／ACKし、isDuplicateの場合は二重配信を避ける。
func (_store *TCPChatStore) Append(_record TCPChatRecord) (bool, error) {
	_store.mutex.Lock()
	defer _store.mutex.Unlock()

	if _store.isClosed {
		return false, errors.New("chat archive is closed")
	}
	if _store.isQuarantined {
		// 部分書き込み・同期失敗後は結果が不確定。再起動による再生まで追加を許可しない。
		return false, errors.New("chat archive requires reopening after I/O failure")
	}
	if validationError := validateTCPChatRecord(_record); validationError != nil {
		return false, validationError
	}

	payloadDigest := tcpChatPayloadDigest(_record)
	if previousDigest, isExisting := _store.recordDigests[_record.MessageID]; isExisting {
		if previousDigest.Digest != payloadDigest {
			return false, errors.New("chat message identifier conflicts with stored payload")
		}
		// 以前の保存済み投稿に対する再送。PlayerID/時刻の変化だけでは再追記しない。
		return true, nil
	}

	encodedRecord, encodeError := json.Marshal(_record)
	if encodeError != nil {
		return false, errors.New("chat record could not be encoded")
	}
	encodedRecord = append(encodedRecord, '\n')
	if len(encodedRecord) > TCP_CHAT_MAX_RECORD_BYTES {
		return false, errors.New("chat record exceeds archive limit")
	}

	// 追記量の上限を超える場合は書き込まない。何も書いていないため、隔離はしない。
	nextByteCount := _store.archiveByteCount + int64(len(encodedRecord))
	if nextByteCount > _store.maximumArchiveBytes {
		return false, errors.New("chat archive is full")
	}

	writtenByteCount, writeError := _store.archiveFile.Write(encodedRecord)
	if writeError != nil {
		// ロールバックも失敗し得るため、内容を推測して書き続けない。
		_store.isQuarantined = true
		return false, errors.New("chat archive write failed; commit status is uncertain")
	}
	if writtenByteCount != len(encodedRecord) {
		_store.isQuarantined = true
		return false, errors.New("chat archive write was incomplete; reopening is required")
	}
	if syncError := _store.archiveFile.Sync(); syncError != nil {
		_store.isQuarantined = true
		return false, errors.New("chat archive synchronization failed; commit status is uncertain")
	}

	// 同期完了前に索引へ追加すると、未保存の投稿を重複成功として返してしまう。
	_store.recordDigests[_record.MessageID] = chatRecordIndex{payloadDigest, nextByteCount}
	_store.archiveByteCount = nextByteCount
	return false, nil
}

// Closeは追記と排他しながら保存ハンドルとOSロックを解放する。再度呼ばれた場合も安全に終了する。
func (_store *TCPChatStore) Close() error {
	_store.mutex.Lock()
	defer _store.mutex.Unlock()

	if _store.isClosed {
		return nil
	}
	_store.isClosed = true
	if closeError := _store.archiveFile.Close(); closeError != nil {
		return errors.New("chat archive could not be closed")
	}
	return nil
}
