// C:\Users\tuan\Desktop\AeroDes\web\fmp4_test.go
package main

import (
	"bytes"
	"encoding/binary"
	"testing"
)

func TestCryptoRoundTrip(t *testing.T) {
	salt := bytes.Repeat([]byte{0x42}, 32)
	sNonce := bytes.Repeat([]byte{0x11}, 32)
	cNonce := bytes.Repeat([]byte{0x22}, 32)
	master := pbkdf2Sha256("TestPass123", salt, 1000)
	c2s, s2c, _ := deriveSessionKeys(master, sNonce, cNonce)

	enc, err := newAesGcm(c2s)
	if err != nil {
		t.Fatalf("newAesGcm: %v", err)
	}
	dec, err := newAesGcm(c2s)
	if err != nil {
		t.Fatalf("newAesGcm dec: %v", err)
	}
	if constantTimeEq(c2s[:], s2c[:]) {
		t.Fatalf("c2s and s2c keys must differ")
	}

	nonce := makeNonce(0x12345678, 1)
	aad := []byte{1, 0, 0, 0, 0, 0, 0, 0}
	plain := []byte("hello aerodes")
	ct := enc.encrypt(nonce, aad, plain)
	got, err := dec.decrypt(nonce, aad, ct)
	if err != nil {
		t.Fatalf("decrypt failed: %v", err)
	}
	if !bytes.Equal(got, plain) {
		t.Fatalf("plaintext mismatch: got %q want %q", got, plain)
	}
}

func TestFmp4MuxerBoxes(t *testing.T) {
	// Synthetic Annex-B Access Unit: SPS + PPS + IDR
	au := []byte{
		0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0xe0, 0x28, 0xaa, 0xbb,
		0x00, 0x00, 0x00, 0x01, 0x68, 0xce, 0x38, 0x80,
		0x00, 0x00, 0x00, 0x01, 0x65, 0x88, 0x84, 0x00, 0x11, 0x22,
	}

	mux := NewH264Fmp4Muxer(1920, 1080, 30)
	initSeg, mediaSeg, isKey := mux.FeedAccessUnit(au)
	if !isKey {
		t.Fatalf("expected keyframe=true")
	}
	if mux.CodecString() != "avc1.42e028" {
		t.Fatalf("unexpected codec string: %s", mux.CodecString())
	}
	if len(initSeg) < 120 || string(initSeg[4:8]) != "ftyp" {
		t.Fatalf("invalid init segment header")
	}
	ftypSize := binary.BigEndian.Uint32(initSeg[0:4])
	if string(initSeg[ftypSize+4:ftypSize+8]) != "moov" {
		t.Fatalf("expected moov box after ftyp")
	}
	if len(mediaSeg) < 60 || string(mediaSeg[4:8]) != "moof" {
		t.Fatalf("invalid media segment header")
	}
	moofSize := binary.BigEndian.Uint32(mediaSeg[0:4])
	if string(mediaSeg[moofSize+4:moofSize+8]) != "mdat" {
		t.Fatalf("expected mdat box after moof")
	}
}
