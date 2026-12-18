// C:\Users\tuan\Desktop\AeroDes\web\host_client.go
package main

import (
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"net"
	"sync"
	"time"
)

const (
	protoMagic    uint32 = 0x44524541 // "AERD"
	protoVersion  uint16 = 1
	maxPacketSize uint32 = 8 * 1024 * 1024

	msgHelloChallenge  byte = 1
	msgAuthResponse    byte = 2
	msgAuthResult      byte = 3
	msgMouseMove       byte = 10
	msgMouseButton     byte = 11
	msgMouseWheel      byte = 12
	msgKeyEvent        byte = 13
	msgClipboardText   byte = 14
	msgRequestKeyframe byte = 15
	msgQualityControl  byte = 16
	msgPing            byte = 17
	msgPong            byte = 18
	msgVideoFrameTcp   byte = 19
	msgDisplayChanged  byte = 20
	msgDisconnect      byte = 21
	msgReleaseKeys     byte = 22

	presetCustom   byte = 0
	presetStrong   byte = 1 // 1080p 60fps 8000kbps
	presetWeak     byte = 2 // 480p 30fps 1500kbps
	presetGameplay byte = 3 // 720p 60fps 4500kbps

	transportTcpOnly byte = 1
	videoFlagKey     byte = 0x01
)

type VideoFrame struct {
	FrameID     uint32
	TimestampUs uint64
	Keyframe    bool
	Data        []byte
}

type HostSession struct {
	conn       net.Conn
	sendMu     sync.Mutex
	sendCipher *aesGcm
	recvCipher *aesGcm
	sendPrefix uint32
	recvPrefix uint32
	sendSeq    uint64
	recvSeq    uint64

	Width     uint32
	Height    uint32
	SessionID uint32
}

func DialHost(addr, password string, fps, bitrateKbps, maxHeight uint16, presetID uint8) (*HostSession, error) {
	conn, err := net.DialTimeout("tcp", addr, 6*time.Second)
	if err != nil {
		return nil, fmt.Errorf("cannot connect to AeroDesHost (%s): %w", addr, err)
	}
	if tc, ok := conn.(*net.TCPConn); ok {
		_ = tc.SetNoDelay(true)
		_ = tc.SetKeepAlive(true)
		_ = tc.SetReadBuffer(4 * 1024 * 1024)
		_ = tc.SetWriteBuffer(2 * 1024 * 1024)
	}

	s := &HostSession{
		conn:    conn,
		sendSeq: 1,
		recvSeq: 1,
	}

	// 1. Read HelloChallenge (84 bytes)
	_ = conn.SetReadDeadline(time.Now().Add(8 * time.Second))
	mtype, payload, err := s.recvPlain()
	if err != nil || mtype != msgHelloChallenge || len(payload) < 84 {
		conn.Close()
		return nil, errors.New("invalid HelloChallenge from AeroDesHost")
	}

	magic := binary.LittleEndian.Uint32(payload[0:4])
	ver := binary.LittleEndian.Uint16(payload[4:6])
	if magic != protoMagic || ver != protoVersion {
		conn.Close()
		return nil, errors.New("AeroDes protocol mismatch")
	}
	salt := payload[8:40]
	serverNonce := payload[40:72]

	// 2. Compute PBKDF2-HMAC-SHA256 + client proof
	masterKey := pbkdf2Sha256(password, salt, pbkdf2Iterations)
	clientNonce, err := randomBytes(32)
	if err != nil {
		conn.Close()
		return nil, err
	}

	proofIn := make([]byte, 0, 70)
	proofIn = append(proofIn, serverNonce...)
	proofIn = append(proofIn, clientNonce...)
	proofIn = append(proofIn, []byte("client")...)
	clientProof := hmacSha256(masterKey[:], proofIn)

	// AuthResponseMsg: 32 + 32 + 2 + 2 + 1 + 2 + 1 = 72 bytes
	authReq := make([]byte, 72)
	copy(authReq[0:32], clientNonce)
	copy(authReq[32:64], clientProof[:])
	binary.LittleEndian.PutUint16(authReq[64:66], fps)
	binary.LittleEndian.PutUint16(authReq[66:68], bitrateKbps)
	authReq[68] = transportTcpOnly
	binary.LittleEndian.PutUint16(authReq[69:71], maxHeight)
	authReq[71] = presetID

	if err := s.sendPlain(msgAuthResponse, authReq); err != nil {
		conn.Close()
		return nil, err
	}

	// 3. Read AuthResult (48 bytes)
	mtype, payload, err = s.recvPlain()
	if err != nil || mtype != msgAuthResult || len(payload) < 48 {
		conn.Close()
		return nil, errors.New("failed to read AuthResult")
	}
	if payload[0] == 0 {
		conn.Close()
		return nil, errors.New("wrong password")
	}

	sProofIn := make([]byte, 0, 70)
	sProofIn = append(sProofIn, clientNonce...)
	sProofIn = append(sProofIn, serverNonce...)
	sProofIn = append(sProofIn, []byte("server")...)
	expectedSProof := hmacSha256(masterKey[:], sProofIn)
	if !constantTimeEq(expectedSProof[:], payload[16:48]) {
		conn.Close()
		return nil, errors.New("server proof mismatch")
	}

	s.SessionID = binary.LittleEndian.Uint32(payload[4:8])
	s.Width = binary.LittleEndian.Uint32(payload[8:12])
	s.Height = binary.LittleEndian.Uint32(payload[12:16])

	c2sKey, s2cKey, _ := deriveSessionKeys(masterKey, serverNonce, clientNonce)
	s.sendCipher, err = newAesGcm(c2sKey)
	if err != nil {
		conn.Close()
		return nil, err
	}
	s.recvCipher, err = newAesGcm(s2cKey)
	if err != nil {
		conn.Close()
		return nil, err
	}
	s.sendPrefix = s.SessionID ^ 0x43325302
	s.recvPrefix = s.SessionID ^ 0x53324301

	_ = conn.SetReadDeadline(time.Time{})
	return s, nil
}

func (s *HostSession) Close() {
	_ = s.SendEncrypted(msgDisconnect, nil)
	_ = s.conn.Close()
}

func (s *HostSession) sendPlain(mtype byte, payload []byte) error {
	hdr := make([]byte, 5)
	hdr[0] = mtype
	binary.LittleEndian.PutUint32(hdr[1:5], uint32(len(payload)))
	if _, err := s.conn.Write(hdr); err != nil {
		return err
	}
	if len(payload) > 0 {
		_, err := s.conn.Write(payload)
		return err
	}
	return nil
}

func (s *HostSession) recvPlain() (byte, []byte, error) {
	var hdr [5]byte
	if _, err := io.ReadFull(s.conn, hdr[:]); err != nil {
		return 0, nil, err
	}
	n := binary.LittleEndian.Uint32(hdr[1:5])
	if n > maxPacketSize {
		return 0, nil, errors.New("packet too large")
	}
	buf := make([]byte, n)
	if n > 0 {
		if _, err := io.ReadFull(s.conn, buf); err != nil {
			return 0, nil, err
		}
	}
	return hdr[0], buf, nil
}

func (s *HostSession) SendEncrypted(mtype byte, payload []byte) error {
	s.sendMu.Lock()
	defer s.sendMu.Unlock()

	if s.sendCipher == nil {
		return errors.New("cipher not ready")
	}

	plain := make([]byte, 1+len(payload))
	plain[0] = mtype
	copy(plain[1:], payload)

	seq := s.sendSeq
	s.sendSeq++

	var aad [8]byte
	binary.LittleEndian.PutUint64(aad[:], seq)
	nonce := makeNonce(s.sendPrefix, seq)
	cipherText := s.sendCipher.encrypt(nonce, aad[:], plain)

	var hdr [12]byte
	binary.LittleEndian.PutUint32(hdr[0:4], uint32(len(cipherText)))
	binary.LittleEndian.PutUint64(hdr[4:12], seq)

	_ = s.conn.SetWriteDeadline(time.Now().Add(10 * time.Second))
	if _, err := s.conn.Write(hdr[:]); err != nil {
		return err
	}
	_, err := s.conn.Write(cipherText)
	return err
}

func (s *HostSession) RecvEncrypted() (byte, []byte, error) {
	var hdr [12]byte
	_ = s.conn.SetReadDeadline(time.Now().Add(20 * time.Second))
	if _, err := io.ReadFull(s.conn, hdr[:]); err != nil {
		return 0, nil, err
	}

	wireLen := binary.LittleEndian.Uint32(hdr[0:4])
	seq := binary.LittleEndian.Uint64(hdr[4:12])
	if wireLen < 17 || wireLen > maxPacketSize+64 {
		return 0, nil, errors.New("invalid encrypted frame size")
	}
	if seq != s.recvSeq {
		return 0, nil, errors.New("encrypted sequence mismatch")
	}
	s.recvSeq++

	cipherBuf := make([]byte, wireLen)
	if _, err := io.ReadFull(s.conn, cipherBuf); err != nil {
		return 0, nil, err
	}

	var aad [8]byte
	binary.LittleEndian.PutUint64(aad[:], seq)
	nonce := makeNonce(s.recvPrefix, seq)
	plain, err := s.recvCipher.decrypt(nonce, aad[:], cipherBuf)
	if err != nil || len(plain) == 0 {
		return 0, nil, errors.New("GCM decrypt failed")
	}
	return plain[0], plain[1:], nil
}

func (s *HostSession) SendMouseMove(normX, normY uint16) error {
	var b [4]byte
	binary.LittleEndian.PutUint16(b[0:2], normX)
	binary.LittleEndian.PutUint16(b[2:4], normY)
	return s.SendEncrypted(msgMouseMove, b[:])
}

func (s *HostSession) SendMouseButton(button uint8, down bool, normX, normY uint16) error {
	var b [6]byte
	b[0] = button
	if down {
		b[1] = 1
	}
	binary.LittleEndian.PutUint16(b[2:4], normX)
	binary.LittleEndian.PutUint16(b[4:6], normY)
	return s.SendEncrypted(msgMouseButton, b[:])
}

func (s *HostSession) SendMouseWheel(delta int16, horiz bool, normX, normY uint16) error {
	var b [8]byte
	binary.LittleEndian.PutUint16(b[0:2], uint16(delta))
	if horiz {
		b[2] = 1
	}
	binary.LittleEndian.PutUint16(b[4:6], normX)
	binary.LittleEndian.PutUint16(b[6:8], normY)
	return s.SendEncrypted(msgMouseWheel, b[:])
}

func (s *HostSession) SendKeyEvent(scanCode, flags, vkCode uint16) error {
	var b [8]byte
	binary.LittleEndian.PutUint16(b[0:2], scanCode)
	binary.LittleEndian.PutUint16(b[2:4], flags)
	binary.LittleEndian.PutUint16(b[4:6], vkCode)
	return s.SendEncrypted(msgKeyEvent, b[:])
}

func (s *HostSession) SendClipboard(text string) error {
	if len(text) == 0 || len(text) > 1024*1024 {
		return nil
	}
	return s.SendEncrypted(msgClipboardText, []byte(text))
}

func (s *HostSession) SendRequestKeyframe() error {
	return s.SendEncrypted(msgRequestKeyframe, nil)
}

func (s *HostSession) SendQuality(fps, bitrateKbps, maxHeight uint16, presetID uint8) error {
	var b [8]byte
	binary.LittleEndian.PutUint16(b[0:2], fps)
	binary.LittleEndian.PutUint16(b[2:4], bitrateKbps)
	b[4] = transportTcpOnly
	binary.LittleEndian.PutUint16(b[5:7], maxHeight)
	b[7] = presetID
	return s.SendEncrypted(msgQualityControl, b[:])
}

func (s *HostSession) SendReleaseKeys() error {
	return s.SendEncrypted(msgReleaseKeys, nil)
}

func (s *HostSession) SendPing(tsUs uint64) error {
	var b [8]byte
	binary.LittleEndian.PutUint64(b[:], tsUs)
	return s.SendEncrypted(msgPing, b[:])
}

func parseVideoFramePayload(data []byte) (VideoFrame, bool) {
	if len(data) <= 16 {
		return VideoFrame{}, false
	}
	return VideoFrame{
		FrameID:     binary.LittleEndian.Uint32(data[0:4]),
		TimestampUs: binary.LittleEndian.Uint64(data[4:12]),
		Keyframe:    (data[12] & videoFlagKey) != 0,
		Data:        data[16:],
	}, true
}
