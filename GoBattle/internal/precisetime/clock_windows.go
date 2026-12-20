// Windows の高精度カウンターによる時刻取得を担当するファイル。

//go:build windows

package precisetime

import (
	"fmt"
	"syscall"
	"time"
	"unsafe"
)

var (
	kernel32       = syscall.NewLazyDLL("kernel32.dll")            // QueryPerformanceCounter などを持つ Windows の DLL。
	queryCounter   = kernel32.NewProc("QueryPerformanceCounter")   // 現在のカウンター値を取得する API。
	queryFrequency = kernel32.NewProc("QueryPerformanceFrequency") // カウンター周波数を取得する API。
	clockFrequency int64                                           // 起動時に取得したカウンター周波数（Hz）。
	clockOrigin    time.Time                                       // カウンター起点に対応する壁時計時刻。
	counterOrigin  int64                                           // 起点となるカウンター値。Now はここからの差分を clockOrigin に足す。
)

// init は高精度カウンターの周波数と起点を取得する。使えなければ panic する。
func init() {
	// DLL 解決と周波数取得は tick 開始前に済ませる。失敗を高精度計測として報告しない。
	if err := queryCounter.Find(); err != nil {
		panic(fmt.Sprintf("precisetime: QueryPerformanceCounter unavailable: %v", err))
	}
	result, _, callErr := queryFrequency.Call(uintptr(unsafe.Pointer(&clockFrequency)))
	if result == 0 {
		panic(fmt.Sprintf("precisetime: QueryPerformanceFrequency failed: %v", callErr))
	}
	if clockFrequency <= 0 {
		panic("precisetime: invalid QueryPerformanceFrequency")
	}

	// 壁時計を挟む QPC の中点を起点にし、取得順による時刻のずれを小さくする。
	before := readCounter()
	clockOrigin = time.Now()
	after := readCounter()
	counterOrigin = before + (after-before)/2
}

// readCounter は高精度カウンターの現在値を返す。
func readCounter() int64 {
	var counter int64
	result, _, callErr := queryCounter.Call(uintptr(unsafe.Pointer(&counter)))
	if result == 0 {
		panic(fmt.Sprintf("precisetime: QueryPerformanceCounter failed: %v", callErr))
	}
	return counter
}

// Now は QPC 差分を固定の壁時計起点へ加え、時刻表示と単調な経過時間を両立する。
func Now() time.Time {
	return clockOrigin.Add(counterDuration(readCounter()-counterOrigin, clockFrequency))
}

// Info は使っている時計（高精度カウンター）の情報と周波数を返す。
func Info() Metadata {
	return Metadata{
		Backend:            "windows-query-performance-counter",
		CounterFrequencyHz: clockFrequency,
		CounterPeriodNS:    float64(time.Second) / float64(clockFrequency),
		ElapsedUnit:        "nanoseconds",
	}
}
