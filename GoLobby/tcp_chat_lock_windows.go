// Windows におけるチャット保存ファイルのロックとディレクトリ同期を担当するファイル。

//go:build windows

// Windows用の保存ファイル排他。全writerが共通の位置をLockFileExでロックする。
package lobby

import (
	"os"
	"runtime"
	"syscall"
	"unsafe"
)

// lockTCPChatFileは共通のロック位置を排他的に確保し、同じアーカイブを開いた別writerとの競合を検出する。
func lockTCPChatFile(_archiveFile *os.File) error {
	const LOCKFILE_FAIL_IMMEDIATELY = 1
	const LOCKFILE_EXCLUSIVE_LOCK = 2
	lockProcedure := syscall.NewLazyDLL("kernel32.dll").NewProc("LockFileEx")

	// データ領域の外の1バイトを全インスタンス共通のロック位置にする。
	// 別ハンドルからの読み取りを妨げず、同じ保存先を使うwriterを排他する。
	overlap := syscall.Overlapped{Offset: 0xffffffff, OffsetHigh: 0x7fffffff}
	result, _, lockError := lockProcedure.Call(
		_archiveFile.Fd(), LOCKFILE_FAIL_IMMEDIATELY|LOCKFILE_EXCLUSIVE_LOCK,
		0, 1, 0, uintptr(unsafe.Pointer(&overlap)),
	)
	runtime.KeepAlive(&overlap)
	if result == 0 {
		return lockError
	}
	return nil // Close／プロセス終了でOSがロックを解放する。
}

// syncTCPChatDirectoryはWindowsではディレクトリ同期を行わない。保存データの同期は呼び出し元のarchiveFile.Syncが担当する。
func syncTCPChatDirectory(_directoryPath string) error {
	// Windowsではディレクトリfsyncが利用できない。ファイルのFlushFileBuffersを使用する。
	return nil
}
