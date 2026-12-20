package server

import (
	"crypto/rand"
	"encoding/hex"
	"fmt"
	"net"
	"time"

	"hkframework/battle/protocol"
)

const DefaultPublicMaxRTT = 500 * time.Millisecond
const admissionProbeLifetime = 10 * time.Second // クライアントの接続試行期限。
const admissionProbeRetry = time.Second
const admissionRTTSamples = 3
const rejectHighLatency = 4

type admissionChallenge struct {
	token [8]byte
	sent  time.Time
}

type admissionProbe struct {
	join      protocol.Join
	expires   time.Time
	pending   []admissionChallenge
	lastReply time.Time
	samples   int
	slow      int
}

// SetPublicMaxRTT は起動時に設定する。0ならロビー管理試合でも事前計測を省く。
func (server *Server) SetPublicMaxRTT(limit time.Duration) error {
	if limit < 0 {
		return fmt.Errorf("public-max-rtt must be nonnegative")
	}
	server.publicMaxRTT = limit
	return nil
}

// 同じ端末の再送では集計を保持する。複数アドレスを試す場合も経路ごとに測る。
func (server *Server) probeAdmission(address *net.UDPAddr, join protocol.Join, now time.Time) error {
	key := address.String()
	probes := server.admission.probes
	if probes == nil {
		probes = make(map[string]*admissionProbe)
		server.admission.probes = probes
	}
	probe := probes[key]
	if probe == nil || probe.join != join || !now.Before(probe.expires) {
		routes := 0
		for route, other := range probes {
			if !now.Before(other.expires) {
				delete(probes, route)
				continue
			}
			if route != key && other.join.UserID == join.UserID {
				routes++
			}
		}
		if routes >= 8 || len(probes) >= 8*server.maxPlayers && probes[key] == nil {
			return nil
		}
		probe = &admissionProbe{join: join, expires: now.Add(admissionProbeLifetime)}
		probes[key] = probe
	}
	if now.Sub(probe.lastReply) < admissionProbeRetry {
		return nil
	}
	if probe.samples == admissionRTTSamples {
		probe.lastReply = now
		return server.sendHandshakeRejection(address, rejectHighLatency)
	}
	return server.sendAdmissionChallenge(address, probe, now)
}

func (server *Server) sendAdmissionChallenge(address *net.UDPAddr, probe *admissionProbe, now time.Time) error {
	challenge := admissionChallenge{sent: now}
	if _, err := rand.Read(challenge.token[:]); err != nil {
		return err
	}
	// 再送にも別の値を発行する。遅着した応答も元の送信時刻と照合できる。
	probe.pending = append(probe.pending, challenge)
	probe.lastReply = now
	return server.sendHandshakePacket(address, protocol.Ping, challenge.token[:])
}

func (server *Server) receiveAdmissionPong(address *net.UDPAddr, payload []byte, now time.Time) error {
	if len(payload) != 8 {
		return nil
	}
	key := address.String()
	probe := server.admission.probes[key]
	if probe == nil || !now.Before(probe.expires) {
		delete(server.admission.probes, key)
		return nil
	}
	for _, challenge := range probe.pending {
		if challenge.token != [8]byte(payload) {
			continue
		}
		// 計測中に失効・試合開始・満員が起きても、期限切れの権利で入場させない。
		member := server.admission.authorize(hex.EncodeToString(probe.join.UserID[:]))
		if member == nil || member.joined {
			delete(server.admission.probes, key)
			return nil
		}
		probe.pending = nil
		probe.samples++
		if now.Sub(challenge.sent) > server.publicMaxRTT {
			probe.slow++
		}
		if probe.samples < admissionRTTSamples {
			return server.sendAdmissionChallenge(address, probe, now)
		}
		if probe.slow > admissionRTTSamples/2 {
			probe.lastReply = now
			return server.sendHandshakeRejection(address, rejectHighLatency)
		}
		delete(server.admission.probes, key)
		return server.completeHandshake(address, probe.join, member, now)
	}
	return nil
}
