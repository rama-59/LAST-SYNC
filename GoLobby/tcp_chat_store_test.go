// チャット記録の永続化、再読込と重複検出を検証するテスト。

// 実ファイルでチャット保存・重複判定・破損回復・排他を検証する。I/O障害だけを差し替えて失敗経路を再現する。
package lobby

import (
	"bytes"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"sync"
	"testing"
)

// TCPChatTestRecordは内容と時刻を固定し、番号だけから一意なMessageIDを作る比較用レコードを返す。
func TCPChatTestRecord(_index int) TCPChatRecord {
	return TCPChatRecord{
		MessageID:   fmt.Sprintf("%032x", _index),
		PlayerID:    "player-1",
		Name:        "参加者",
		Text:        "保存対象のチャット",
		UnixSeconds: 1792180800,
	}
}

// OpenTCPChatTestStoreは実アーカイブを開き、テスト終了時のハンドルとロックの解放を登録する。
func OpenTCPChatTestStore(_testing *testing.T, _path string) *TCPChatStore {
	_testing.Helper()
	store, openError := OpenTCPChatStore(_path)
	if openError != nil {
		_testing.Fatal(openError)
	}
	_testing.Cleanup(func() { _ = store.Close() })
	return store
}

// TCPChatTestLineは比較・破損注入に使う改行付きJSONLレコードを生成する。
func TCPChatTestLine(_testing *testing.T, _record TCPChatRecord) []byte {
	_testing.Helper()
	encoded, encodeError := json.Marshal(_record)
	if encodeError != nil {
		_testing.Fatal(encodeError)
	}
	return append(encoded, '\n')
}

// ReadTCPChatTestFileは保存済みバイト列を読み、再送や復旧が既存内容を変更していないか比較できるようにする。
func ReadTCPChatTestFile(_testing *testing.T, _path string) []byte {
	_testing.Helper()
	contents, readError := os.ReadFile(_path)
	if readError != nil {
		_testing.Fatal(readError)
	}
	return contents
}

// TestTCPChatStorePersistsAndDeduplicatesAfterReconnectAndRestartは投稿者ID・時刻が変わる再送でも再追記せず、再オープン後も同じ重複判定を維持することを確認する。
func TestTCPChatStorePersistsAndDeduplicatesAfterReconnectAndRestart(_testing *testing.T) {
	archivePath := filepath.Join(_testing.TempDir(), "nested", "chat.jsonl")
	store := OpenTCPChatTestStore(_testing, archivePath)
	record := TCPChatTestRecord(1)
	isDuplicate, appendError := store.Append(record)
	if appendError != nil {
		_testing.Fatal(appendError)
	}
	if isDuplicate {
		_testing.Fatal("first append was duplicate")
	}
	originalBytes := ReadTCPChatTestFile(_testing, archivePath)
	if !bytes.Equal(originalBytes, TCPChatTestLine(_testing, record)) {
		_testing.Fatal("persisted fields differ")
	}

	retry := record
	retry.PlayerID = "reconnected-player"
	retry.UnixSeconds++
	isDuplicate, appendError = store.Append(retry)
	if appendError != nil {
		_testing.Fatal(appendError)
	}
	if !isDuplicate {
		_testing.Fatal("retry appended a second record")
	}
	if !bytes.Equal(originalBytes, ReadTCPChatTestFile(_testing, archivePath)) {
		_testing.Fatal("retry changed original attribution/time")
	}

	if closeError := store.Close(); closeError != nil {
		_testing.Fatal(closeError)
	}
	reopened := OpenTCPChatTestStore(_testing, archivePath)
	isDuplicate, appendError = reopened.Append(retry)
	if appendError != nil {
		_testing.Fatal(appendError)
	}
	if !isDuplicate {
		_testing.Fatal("restart lost deduplication index")
	}
	if !bytes.Equal(originalBytes, ReadTCPChatTestFile(_testing, archivePath)) {
		_testing.Fatal("restart retry wrote duplicate")
	}
}

// TestTCPChatStoreRejectsConflictingPayloadは同一MessageIDで名前または本文を変えた投稿を拒否し、保存内容を変更しないことを確認する。
func TestTCPChatStoreRejectsConflictingPayload(_testing *testing.T) {
	archivePath := filepath.Join(_testing.TempDir(), "chat.jsonl")
	store := OpenTCPChatTestStore(_testing, archivePath)
	record := TCPChatTestRecord(1)
	if _, appendError := store.Append(record); appendError != nil {
		_testing.Fatal(appendError)
	}
	originalBytes := ReadTCPChatTestFile(_testing, archivePath)

	for _, changedField := range []string{"name", "text"} {
		changed := record
		if changedField == "name" {
			changed.Name = "different"
		} else {
			changed.Text = "different"
		}
		isDuplicate, appendError := store.Append(changed)
		if appendError == nil {
			_testing.Fatal("conflicting payload accepted")
		}
		if isDuplicate {
			_testing.Fatal("conflict reported as duplicate success")
		}
	}
	if !bytes.Equal(originalBytes, ReadTCPChatTestFile(_testing, archivePath)) {
		_testing.Fatal("conflict changed archive")
	}
}

// TestTCPChatStoreRecoversOnlyUnterminatedTailは改行のない末尾だけを切り捨て、完全な先頭レコードを保持した位置から追記できることを確認する。
func TestTCPChatStoreRecoversOnlyUnterminatedTail(_testing *testing.T) {
	for _, tail := range [][]byte{[]byte("{\"message_id\":"), bytes.Repeat([]byte("x"), 3*TCP_CHAT_MAX_RECORD_BYTES), bytes.TrimSuffix(TCPChatTestLine(_testing, TCPChatTestRecord(2)), []byte{'\n'})} {
		archivePath := filepath.Join(_testing.TempDir(), "chat.jsonl")
		validBytes := TCPChatTestLine(_testing, TCPChatTestRecord(1))
		contents := append(append([]byte(nil), validBytes...), tail...)
		if writeError := os.WriteFile(archivePath, contents, 0600); writeError != nil {
			_testing.Fatal(writeError)
		}

		store := OpenTCPChatTestStore(_testing, archivePath)
		if !bytes.Equal(ReadTCPChatTestFile(_testing, archivePath), validBytes) {
			_testing.Fatal("recovery changed complete prefix")
		}
		isDuplicate, appendError := store.Append(TCPChatTestRecord(2))
		if appendError != nil {
			_testing.Fatal(appendError)
		}
		if isDuplicate {
			_testing.Fatal("incomplete tail became a committed record")
		}
		expected := append(append([]byte(nil), validBytes...), TCPChatTestLine(_testing, TCPChatTestRecord(2))...)
		if !bytes.Equal(ReadTCPChatTestFile(_testing, archivePath), expected) {
			_testing.Fatal("append after recovery left a hole or tail")
		}
	}
}

// TestTCPChatStoreRejectsCorruptCompleteLinesWithoutTruncationは改行済みの破損行・不正項目・競合IDでは起動を拒否し、調査や修復用の元ファイルを保持することを確認する。
func TestTCPChatStoreRejectsCorruptCompleteLinesWithoutTruncation(_testing *testing.T) {
	first := TCPChatTestLine(_testing, TCPChatTestRecord(1))
	second := TCPChatTestLine(_testing, TCPChatTestRecord(2))
	conflict := TCPChatTestRecord(1)
	conflict.Text = "conflict"
	missingTimestamp := bytes.Replace(first, []byte(",\"unix_seconds\":1792180800"), nil, 1)
	unknownField := bytes.Replace(first, []byte("}\n"), []byte(",\"unexpected\":1}\n"), 1)
	invalidUTF8 := append([]byte{0xff}, '\n')
	cases := map[string][]byte{
		"malformed":          []byte("{bad}\n"),
		"empty_object":       []byte("{}\n"),
		"missing_timestamp":  missingTimestamp,
		"unknown_field":      unknownField,
		"invalid_utf8":       invalidUTF8,
		"oversized_complete": append(bytes.Repeat([]byte("x"), 2*TCP_CHAT_MAX_RECORD_BYTES), '\n'),
		"earlier_corruption": append(append(append([]byte(nil), first...), []byte("broken\n")...), second...),
		"conflicting_id":     append(append([]byte(nil), first...), TCPChatTestLine(_testing, conflict)...),
	}
	for caseName, contents := range cases {
		_testing.Run(caseName, func(_testing *testing.T) {
			archivePath := filepath.Join(_testing.TempDir(), "chat.jsonl")
			if writeError := os.WriteFile(archivePath, contents, 0600); writeError != nil {
				_testing.Fatal(writeError)
			}
			store, openError := OpenTCPChatStore(archivePath)
			if openError == nil {
				store.Close()
				_testing.Fatal("corrupt complete archive opened")
			}
			if !bytes.Equal(contents, ReadTCPChatTestFile(_testing, archivePath)) {
				_testing.Fatal("corrupt complete record was modified")
			}
			// 起動失敗時にもOSロックが解放され、修復後の正常な起動を妨げないことを確認する。
			if writeError := os.WriteFile(archivePath, first, 0600); writeError != nil {
				_testing.Fatal(writeError)
			}
			OpenTCPChatTestStore(_testing, archivePath)
		})
	}
}

// TestTCPChatStoreExclusiveLockAndReleaseは同一プロセスと別プロセスの二重writerを拒否し、Close後に再取得できることを確認する。
func TestTCPChatStoreExclusiveLockAndRelease(_testing *testing.T) {
	archivePath := filepath.Join(_testing.TempDir(), "chat.jsonl")
	first := OpenTCPChatTestStore(_testing, archivePath)
	second, openError := OpenTCPChatStore(archivePath)
	if openError == nil {
		second.Close()
		_testing.Fatal("second writer acquired archive")
	}

	command := exec.Command(os.Args[0], "-test.run=^TestTCPChatStoreLockProcess$")
	command.Env = append(os.Environ(), "TCP_CHAT_LOCK_TEST_PATH="+archivePath)
	if processError := command.Run(); processError != nil {
		_testing.Fatalf("other process did not observe lock: %v", processError)
	}

	if closeError := first.Close(); closeError != nil {
		_testing.Fatal(closeError)
	}
	OpenTCPChatTestStore(_testing, archivePath)
}

// TestTCPChatStoreLockProcessは親テストが取得したロックを別プロセスから検査する専用入口。通常の単独実行ではスキップする。
func TestTCPChatStoreLockProcess(_testing *testing.T) {
	archivePath := os.Getenv("TCP_CHAT_LOCK_TEST_PATH")
	if archivePath == "" {
		_testing.Skip("subprocess-only lock check")
	}
	store, openError := OpenTCPChatStore(archivePath)
	if openError == nil {
		store.Close()
		_testing.Fatal("another process acquired a locked archive")
	}
}

// 実ファイルを使い、部分書き込みとSync失敗だけを置き換える。
// Closeは実ハンドルへ転送するので、再Open時のOSロック／再生も検証できる。
type tcpChatFaultFile struct {
	syncStarted  chan struct{}
	releaseSync  <-chan struct{}
	original     tcpChatArchiveFile
	maximumWrite int
	writeFailure error
	syncFailure  error
	writeCalls   int
	syncCalls    int
}

// Writeは実ファイルへ書き込みつつ、部分書き込みや書き込み後のエラーを注入する。
func (_file *tcpChatFaultFile) Write(_bytes []byte) (int, error) {
	_file.writeCalls++
	if _file.maximumWrite >= 0 {
		if len(_bytes) > _file.maximumWrite {
			_bytes = _bytes[:_file.maximumWrite]
		}
	}
	writtenByteCount, writeError := _file.original.Write(_bytes)
	if writeError != nil {
		return writtenByteCount, writeError
	}
	if _file.writeFailure != nil {
		return writtenByteCount, _file.writeFailure
	}
	return writtenByteCount, nil
}

// Syncは同期完了をチャネルで遅らせるかエラーに置き換え、永続化の成否が未確定な状態を再現する。
func (_file *tcpChatFaultFile) Sync() error {
	_file.syncCalls++
	if _file.syncStarted != nil {
		close(_file.syncStarted)
		<-_file.releaseSync
	}
	if _file.syncFailure != nil {
		return _file.syncFailure
	}
	return _file.original.Sync()
}
func (_file *tcpChatFaultFile) Close() error { return _file.original.Close() }

// TestTCPChatStoreQuarantinesPartialWritesUntilReopenは部分書き込み後は既知の重複も含めて保存を止め、再オープンで未完了行を除去してから再開することを確認する。
func TestTCPChatStoreQuarantinesPartialWritesUntilReopen(_testing *testing.T) {
	for _, isErrorReturned := range []bool{false, true} {
		_testing.Run(fmt.Sprint(isErrorReturned), func(_testing *testing.T) {
			archivePath := filepath.Join(_testing.TempDir(), "chat.jsonl")
			store := OpenTCPChatTestStore(_testing, archivePath)
			if _, appendError := store.Append(TCPChatTestRecord(1)); appendError != nil {
				_testing.Fatal(appendError)
			}
			fault := &tcpChatFaultFile{original: store.archiveFile, maximumWrite: 17}
			if isErrorReturned {
				fault.writeFailure = errors.New("private content must not appear in errors")
			}
			store.archiveFile = fault

			isDuplicate, appendError := store.Append(TCPChatTestRecord(2))
			if appendError == nil {
				_testing.Fatal("partial write reported success")
			}
			if isDuplicate {
				_testing.Fatal("partial write reported duplicate success")
			}
			if strings.Contains(appendError.Error(), "private content") {
				_testing.Fatal("I/O detail leaked")
			}
			if fault.syncCalls != 0 {
				_testing.Fatal("partial write proceeded as a complete record")
			}
			if _, retryError := store.Append(TCPChatTestRecord(1)); retryError == nil {
				_testing.Fatal("quarantined store accepted even a known duplicate")
			}
			if fault.writeCalls != 1 {
				_testing.Fatal("quarantine allowed more writes")
			}

			store.Close()
			reopened := OpenTCPChatTestStore(_testing, archivePath)
			if !bytes.Equal(ReadTCPChatTestFile(_testing, archivePath), TCPChatTestLine(_testing, TCPChatTestRecord(1))) {
				_testing.Fatal("partial record survived recovery")
			}
			isDuplicate, appendError = reopened.Append(TCPChatTestRecord(2))
			if appendError != nil {
				_testing.Fatal(appendError)
			}
			if isDuplicate {
				_testing.Fatal("failed append entered deduplication index")
			}
		})
	}
}

// TestTCPChatStoreSyncFailureRetainsUncertainRecordUntilReopenは同期失敗では成功や索引更新をせず、再オープン時に残った完全行を再保存せず回復することを確認する。
func TestTCPChatStoreSyncFailureRetainsUncertainRecordUntilReopen(_testing *testing.T) {
	archivePath := filepath.Join(_testing.TempDir(), "chat.jsonl")
	store := OpenTCPChatTestStore(_testing, archivePath)
	fault := &tcpChatFaultFile{original: store.archiveFile, maximumWrite: -1, syncFailure: io.ErrUnexpectedEOF}
	store.archiveFile = fault
	record := TCPChatTestRecord(1)
	isDuplicate, appendError := store.Append(record)
	if appendError == nil {
		_testing.Fatal("Sync failure reported success")
	}
	if isDuplicate {
		_testing.Fatal("Sync failure reported duplicate success")
	}
	if fault.syncCalls != 1 {
		_testing.Fatal("append did not reach Sync")
	}
	if len(store.recordDigests) != 0 {
		_testing.Fatal("unsynchronized record published to index")
	}
	if _, retryError := store.Append(record); retryError == nil {
		_testing.Fatal("uncertain store accepted retry")
	}
	store.Close()

	reopened := OpenTCPChatTestStore(_testing, archivePath)
	isDuplicate, appendError = reopened.Append(record)
	if appendError != nil {
		_testing.Fatal(appendError)
	}
	if !isDuplicate {
		_testing.Fatal("complete recovered record appended twice")
	}
	if !bytes.Equal(ReadTCPChatTestFile(_testing, archivePath), TCPChatTestLine(_testing, record)) {
		_testing.Fatal("uncertain record duplicated")
	}
}

// TestTCPChatStoreConcurrentDuplicateAndClosedStateは同じ投稿の同時保存を1回の追記にまとめ、終了の重複呼び出しと終了後の追記拒否も確認する。
func TestTCPChatStoreConcurrentDuplicateAndClosedState(_testing *testing.T) {
	archivePath := filepath.Join(_testing.TempDir(), "chat.jsonl")
	store := OpenTCPChatTestStore(_testing, archivePath)
	var workers sync.WaitGroup
	results := make(chan bool, 32)
	failures := make(chan error, 32)
	for index := 0; index < 32; index++ {
		workers.Add(1)
		go func(_index int) {
			defer workers.Done()
			record := TCPChatTestRecord(1)
			record.PlayerID = fmt.Sprint(_index)
			isDuplicate, appendError := store.Append(record)
			results <- isDuplicate
			failures <- appendError
		}(index)
	}
	workers.Wait()
	close(results)
	close(failures)
	firstWrites := 0
	for isDuplicate := range results {
		if !isDuplicate {
			firstWrites++
		}
	}
	for appendError := range failures {
		if appendError != nil {
			_testing.Fatal(appendError)
		}
	}
	if firstWrites != 1 {
		_testing.Fatalf("wanted one append, got %d", firstWrites)
	}
	if bytes.Count(ReadTCPChatTestFile(_testing, archivePath), []byte{'\n'}) != 1 {
		_testing.Fatal("concurrent duplicate appended multiple lines")
	}

	if closeError := store.Close(); closeError != nil {
		_testing.Fatal(closeError)
	}
	if closeError := store.Close(); closeError != nil {
		_testing.Fatal("Close is not idempotent")
	}
	if _, appendError := store.Append(TCPChatTestRecord(2)); appendError == nil {
		_testing.Fatal("closed store accepted append")
	}
}

// TestTCPChatStoreRejectsInvalidInputWithoutWritingは不正入力を索引へ追加せず、入力エラーだけでは保存先を隔離せず次の正常投稿を受け付けることを確認する。
func TestTCPChatStoreRejectsInvalidInputWithoutWriting(_testing *testing.T) {
	store := OpenTCPChatTestStore(_testing, filepath.Join(_testing.TempDir(), "chat.jsonl"))
	valid := TCPChatTestRecord(1)
	records := []TCPChatRecord{}
	invalid := valid
	invalid.MessageID = "short"
	records = append(records, invalid)
	invalid = valid
	invalid.MessageID = strings.Repeat("A", 32)
	records = append(records, invalid)
	invalid = valid
	invalid.MessageID = strings.Repeat("z", 32)
	records = append(records, invalid)
	invalid = valid
	invalid.PlayerID = ""
	records = append(records, invalid)
	invalid = valid
	invalid.Name = "\n"
	records = append(records, invalid)
	invalid = valid
	invalid.Text = strings.Repeat("x", 513)
	records = append(records, invalid)
	invalid = valid
	invalid.Text = string([]byte{0xff})
	records = append(records, invalid)
	invalid = valid
	invalid.UnixSeconds = -1
	records = append(records, invalid)
	for _, record := range records {
		if _, appendError := store.Append(record); appendError == nil {
			_testing.Fatal("invalid record accepted")
		}
	}
	if len(store.recordDigests) != 0 {
		_testing.Fatal("invalid record entered index")
	}
	if _, appendError := store.Append(valid); appendError != nil {
		_testing.Fatal("validation failure incorrectly quarantined store")
	}
}

// TestTCPChatStoreDoesNotSucceedBeforeSyncCompletesは書き込み済みでもSync待ちの間はAppendが成功を返さないことを確認する。
func TestTCPChatStoreDoesNotSucceedBeforeSyncCompletes(_testing *testing.T) {
	store := OpenTCPChatTestStore(_testing, filepath.Join(_testing.TempDir(), "chat.jsonl"))
	releaseSync := make(chan struct{})
	syncStarted := make(chan struct{})
	store.archiveFile = &tcpChatFaultFile{original: store.archiveFile, maximumWrite: -1, syncStarted: syncStarted, releaseSync: releaseSync}
	results := make(chan error, 1)
	go func() {
		_, appendError := store.Append(TCPChatTestRecord(1))
		results <- appendError
	}()
	<-syncStarted

	// ファイルに全量を書き終えていても、Sync待ちの間は呼び出し元へ成功を返さない。
	isPrematureResult := false
	select {
	case <-results:
		isPrematureResult = true
	default:
	}
	close(releaseSync)
	if isPrematureResult {
		_testing.Fatal("Append returned before durable synchronization")
	}
	if appendError := <-results; appendError != nil {
		_testing.Fatal(appendError)
	}
}

// TestTCPChatStoreCompleteWriteErrorIsUncertainUntilReopenは全量書き込みと同時にエラーが返る場合も結果未確定として隔離し、再オープン後の二重追記を防ぐことを確認する。
func TestTCPChatStoreCompleteWriteErrorIsUncertainUntilReopen(_testing *testing.T) {
	archivePath := filepath.Join(_testing.TempDir(), "chat.jsonl")
	store := OpenTCPChatTestStore(_testing, archivePath)
	store.archiveFile = &tcpChatFaultFile{original: store.archiveFile, maximumWrite: -1, writeFailure: io.ErrUnexpectedEOF}
	record := TCPChatTestRecord(1)
	if _, appendError := store.Append(record); appendError == nil {
		_testing.Fatal("write error reported success")
	}
	if len(store.recordDigests) != 0 {
		_testing.Fatal("uncertain write entered index")
	}
	if _, appendError := store.Append(record); appendError == nil {
		_testing.Fatal("uncertain write did not quarantine store")
	}
	store.Close()

	reopened := OpenTCPChatTestStore(_testing, archivePath)
	isDuplicate, appendError := reopened.Append(record)
	if appendError != nil {
		_testing.Fatal(appendError)
	}
	if !isDuplicate {
		_testing.Fatal("complete recovered write was duplicated")
	}
}
