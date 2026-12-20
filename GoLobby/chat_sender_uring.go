//go:build linux && cgo && liburing

package lobby

/*
#cgo LDFLAGS: -luring
#include <liburing.h>
#include <stdlib.h>
#include <errno.h>
#include <sys/socket.h>

enum { batch_max = 128, frame_max = 640 };
typedef struct {
 struct io_uring ring;
 int fd[batch_max], result[batch_max];
 unsigned len[batch_max];
 unsigned char data[batch_max][frame_max];
} chat_ring;

// カーネルへ渡す領域はリングごとにC側で確保し、Goのポインタを保持しない。
static int chat_open(chat_ring *q) {
 return io_uring_queue_init(batch_max, &q->ring, 0);
}

// 送信側に空きがない接続では待機しない。完了は提出順とは限らないので添字で対応させる。
static int chat_send(chat_ring *q, unsigned n) {
 for (unsigned i=0;i<n;i++) {
  struct io_uring_sqe *sqe=io_uring_get_sqe(&q->ring);
  if (!sqe) return -ENOSPC;
  io_uring_prep_send(sqe,q->fd[i],q->data[i],q->len[i],MSG_DONTWAIT|MSG_NOSIGNAL);
  io_uring_sqe_set_data64(sqe,i);
 }
 unsigned submitted=0;
 while (submitted<n) {
  int r=io_uring_submit(&q->ring);
  if (r==-EINTR) continue;
  if (r<=0) return r ? r : -EIO;
  submitted+=r;
 }
 for (unsigned i=0;i<n;i++) {
  struct io_uring_cqe *cqe;
  struct __kernel_timespec limit={.tv_sec=1};
  int r;
  do {
   r=io_uring_wait_cqe_timeout(&q->ring,&cqe,&limit);
  } while (r==-EINTR);
  if (r<0) return r;
  uint64_t slot=io_uring_cqe_get_data64(cqe);
  if (slot>=n) return -EIO;
  q->result[slot]=cqe->res;
  io_uring_cqe_seen(&q->ring,cqe);
 }
 return 0;
}

// キュー自体の障害時だけは未完了の送信領域を再利用せず、プロセス終了時に回収する。
static void chat_destroy(chat_ring *q, int failed) {
 io_uring_queue_exit(&q->ring);
 if (!failed) free(q);
}
*/
import "C"

import (
	"fmt"
	"net"
	"sync"
	"sync/atomic"
	"syscall"
	"unsafe"
)

// 各接続のWriteLoopは完了を受け取るまで次のフレームを渡さない。
type chatRequest struct {
	fd     uintptr
	packet []byte
	reply  chan int
}
type chatRing struct {
	queue                         chan *chatRequest
	native                        *C.chat_ring
	batches, sends, short, errors uint64
}
type ringSender struct {
	rings  []*chatRing
	next   atomic.Uint64
	bypass atomic.Uint64
	stop   sync.Once
	done   sync.WaitGroup
	logf   func(string, ...any)
}

// newChatSender は全リングが確保できた場合に限り受付を開始する。
func newChatSender(n int, logf func(string, ...any)) (chatSender, error) {
	s := &ringSender{logf: logf}
	for i := 0; i < n; i++ {
		q := (*C.chat_ring)(C.calloc(1, C.sizeof_chat_ring))
		if q == nil {
			s.close()
			return nil, syscall.ENOMEM
		}
		if rc := C.chat_open(q); rc != 0 {
			C.free(unsafe.Pointer(q))
			s.close()
			return nil, fmt.Errorf("chat io_uring setup: %w", syscall.Errno(-rc))
		}
		r := &chatRing{queue: make(chan *chatRequest, 2048), native: q}
		s.rings = append(s.rings, r)
		s.done.Add(1)
		go func() { defer s.done.Done(); r.run() }()
	}
	return s, nil
}

// writer はRawConn.Controlの中で完了を待ち、同時切断によるFD番号の再利用を防ぐ。
func (s *ringSender) writer(conn *net.TCPConn) func([]byte) (int, error) {
	raw, err := conn.SyscallConn()
	if err != nil {
		return func([]byte) (int, error) { return 0, err }
	}
	r := s.rings[(s.next.Add(1)-1)%uint64(len(s.rings))]
	req := &chatRequest{reply: make(chan int, 1)}
	var result int
	submit := func(fd uintptr) {
		req.fd = fd
		select {
		case r.queue <- req:
			result = <-req.reply
		default:
			s.bypass.Add(1)
			result = 0
		}
	}
	return func(packet []byte) (int, error) {
		if len(packet) > C.frame_max {
			s.bypass.Add(1)
			return 0, nil
		}
		req.packet = packet
		err := raw.Control(submit)
		req.packet = nil
		if err != nil {
			return 0, err
		}
		if result < 0 {
			errno := syscall.Errno(-result)
			if errno == syscall.EAGAIN || errno == syscall.EINTR {
				return 0, nil
			}
			return 0, errno
		}
		return result, nil
	}
}

// run は待っている送信をまとめる。追加の投稿を待つタイマーは設けない。
func (r *chatRing) run() {
	q := r.native
	var batch [C.batch_max]*chatRequest
	failed := C.int(0)
	defer func() { C.chat_destroy(q, failed) }()
	for first := range r.queue {
		if failed != 0 {
			// 障害後に届いた未提出のフレームは、通常のWriteに戻せる。
			r.short++
			first.reply <- 0
			continue
		}
		batch[0] = first
		n := 1
	gather:
		for n < len(batch) {
			select {
			case req, open := <-r.queue:
				if !open {
					break gather
				}
				batch[n] = req
				n++
			default:
				break gather
			}
		}
		for i, req := range batch[:n] {
			q.fd[i] = C.int(req.fd)
			q.len[i] = C.uint(len(req.packet))
			copy((*[C.frame_max]byte)(unsafe.Pointer(&q.data[i][0]))[:], req.packet)
		}
		rc := C.chat_send(q, C.uint(n))
		if rc != 0 {
			failed = 1
		}
		r.batches++
		r.sends += uint64(n)
		for i, req := range batch[:n] {
			result := int(q.result[i])
			if failed != 0 {
				result = -int(syscall.EIO)
			}
			if result < 0 && result != -int(syscall.EAGAIN) && result != -int(syscall.EINTR) {
				r.errors++
			} else if result != len(req.packet) {
				r.short++
			}
			req.reply <- result
			batch[i] = nil
		}
	}
}

// close は全WriteLoopの終了後に呼び、送信方式の実績を本文なしで残す。
func (s *ringSender) close() {
	s.stop.Do(func() {
		for _, r := range s.rings {
			close(r.queue)
		}
		s.done.Wait()
		var totals chatRing
		for _, r := range s.rings {
			totals.batches += r.batches
			totals.sends += r.sends
			totals.short += r.short
			totals.errors += r.errors
		}
		if s.logf != nil {
			s.logf("[ChatUring] rings=%d batches=%d sends=%d partial_or_retry=%d bypass=%d errors=%d", len(s.rings), totals.batches, totals.sends, totals.short, s.bypass.Load(), totals.errors)
		}
	})
}
