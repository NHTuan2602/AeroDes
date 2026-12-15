// C:\Users\tuan\Desktop\AeroDes\web\crypto.go
package main

import (
	"crypto/aes"
	"crypto/cipher"
	"crypto/hmac"
	"crypto/rand"
	"crypto/sha256"
	"crypto/subtle"
	"encoding/binary"
	"errors"
)

const pbkdf2Iterations = 100000

// pbkdf2Sha256 implements RFC 2898 PBKDF2-HMAC-SHA256 (32-byte output) using only stdlib.
func pbkdf2Sha256(password string, salt []byte, iter int) [32]byte {
	var out [32]byte
	mac := hmac.New(sha256.New, []byte(password))
	mac.Write(salt)
	var blockIdx [4]byte
	binary.BigEndian.PutUint32(blockIdx[:], 1)
	mac.Write(blockIdx[:])
	u := mac.Sum(nil)
	copy(out[:], u)

	for i := 1; i < iter; i++ {
		mac.Reset()
		mac.Write(u)
		u = mac.Sum(u[:0])
		for j := 0; j < 32; j++ {
			out[j] ^= u[j]
		}
	}
	return out
}

func hmacSha256(key, data []byte) [32]byte {
	mac := hmac.New(sha256.New, key)
	mac.Write(data)
	var out [32]byte
	copy(out[:], mac.Sum(nil))
	return out
}

func constantTimeEq(a, b []byte) bool {
	return subtle.ConstantTimeCompare(a, b) == 1
}

func randomBytes(n int) ([]byte, error) {
	b := make([]byte, n)
	_, err := rand.Read(b)
	return b, err
}

func deriveSessionKeys(masterKey [32]byte, serverNonce, clientNonce []byte) (c2s, s2c, udp [32]byte) {
	deriveOne := func(label string) [32]byte {
		buf := make([]byte, 0, 64+len(label))
		buf = append(buf, serverNonce...)
		buf = append(buf, clientNonce...)
		buf = append(buf, []byte(label)...)
		return hmacSha256(masterKey[:], buf)
	}
	return deriveOne("aerodes-c2s-v1"), deriveOne("aerodes-s2c-v1"), deriveOne("aerodes-udp-v1")
}

type aesGcm struct {
	aead cipher.AEAD
}

func newAesGcm(key [32]byte) (*aesGcm, error) {
	blk, err := aes.NewCipher(key[:])
	if err != nil {
		return nil, err
	}
	aead, err := cipher.NewGCM(blk)
	if err != nil {
		return nil, err
	}
	return &aesGcm{aead: aead}, nil
}

func makeNonce(prefix uint32, counter uint64) [12]byte {
	var n [12]byte
	binary.LittleEndian.PutUint32(n[0:4], prefix)
	binary.LittleEndian.PutUint64(n[4:12], counter)
	return n
}

func (g *aesGcm) encrypt(nonce [12]byte, aad, plain []byte) []byte {
	return g.aead.Seal(nil, nonce[:], plain, aad)
}

func (g *aesGcm) decrypt(nonce [12]byte, aad, cipherWithTag []byte) ([]byte, error) {
	if len(cipherWithTag) < 16 {
		return nil, errors.New("ciphertext too short")
	}
	return g.aead.Open(nil, nonce[:], cipherWithTag, aad)
}
