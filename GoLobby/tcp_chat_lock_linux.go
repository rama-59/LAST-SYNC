// Linux におけるチャット保存ファイルのロックとディレクトリ同期を担当するファイル。

//go:build linux

// Linux用の保存ファイル排他とディレクトリ同期。ファイルを閉じるまで他のwriterを排除する。
package lobby

import (
	"os"
	"path/filepath"
	"syscall"
)

// lockTCPChatFileはファイル全体の協調的な排他ロックを待機なしで取得し、複数writerによる同時追記を防ぐ。
func lockTCPChatFile(_archiveFile *os.File) error {
	// 同じファイルを使う別プロセス／別インスタンスがあれば、待たずに起動を失敗させる。
	return syscall.Flock(int(_archiveFile.Fd()), syscall.LOCK_EX|syscall.LOCK_NB)
}

// syncTCPChatDirectoryは保存先からルートまでディレクトリを同期し、新規作成されたファイルと親ディレクトリの名前を永続化する。
func syncTCPChatDirectory(_directoryPath string) error {
	directoryPath, pathError := filepath.Abs(_directoryPath)
	if pathError != nil {
		return pathError
	}

	for {
		// 新規ファイルだけでなく、MkdirAllが作った親ディレクトリの名前も永続化する。
		directoryFile, openError := os.Open(directoryPath)
		if openError != nil {
			return openError
		}
		syncError := directoryFile.Sync()
		closeError := directoryFile.Close()
		if syncError != nil {
			return syncError
		}
		if closeError != nil {
			return closeError
		}

		parentPath := filepath.Dir(directoryPath)
		if parentPath == directoryPath {
			return nil
		}
		directoryPath = parentPath
	}
}
