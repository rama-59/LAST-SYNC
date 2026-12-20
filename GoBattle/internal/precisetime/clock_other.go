// Windows 以外の時刻取得を担当するファイル。

//go:build !windows

package precisetime

import "time"

// Now は現在時刻を返す（Windows 以外では Go 標準の時計をそのまま使う）。
func Now() time.Time {
	return time.Now()
}

// Info は使っている時計の情報を返す。
func Info() Metadata {
	// Go 標準の単調時計の実周波数は公開されないため、推測値を出力しない。
	return Metadata{Backend: "go-monotonic", ElapsedUnit: "nanoseconds"}
}
