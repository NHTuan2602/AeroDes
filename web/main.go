// C:\Users\tuan\Desktop\AeroDes\web\main.go
package main

import (
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/tls"
	"crypto/x509"
	"crypto/x509/pkix"
	"embed"
	"encoding/binary"
	"encoding/json"
	"flag"
	"fmt"
	"io/fs"
	"log"
	"math/big"
	"net"
	"net/http"
	"strings"
	"sync"
	"time"
)

//go:embed static/*
var embeddedStatic embed.FS

type wsClientMsg struct {
	Type      string `json:"type"`
	Password  string `json:"password,omitempty"`
	FPS       uint16 `json:"fps,omitempty"`
	Bitrate   uint16 `json:"bitrate,omitempty"`
	MaxHeight uint16 `json:"maxHeight,omitempty"`
	Preset    string `json:"preset,omitempty"` // "strong", "weak", "game", "custom"
	Mode      string `json:"mode,omitempty"`   // "webcodecs" or "fmp4"

	X      uint16 `json:"x,omitempty"`
	Y      uint16 `json:"y,omitempty"`
	Button uint8  `json:"b,omitempty"`
	Down   bool   `json:"d,omitempty"`
	DeltaY int16  `json:"dy,omitempty"`
	DeltaX int16  `json:"dx,omitempty"`

	Scan  uint16 `json:"scan,omitempty"`
	Flags uint16 `json:"flags,omitempty"`
	VK    uint16 `json:"vk,omitempty"`

	Text string `json:"text,omitempty"`
	T    uint64 `json:"t,omitempty"`
}

func generateSelfSignedTLS() (tls.Certificate, error) {
	priv, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		return tls.Certificate{}, err
	}
	serialLimit := new(big.Int).Lsh(big.NewInt(1), 128)
	serial, err := rand.Int(rand.Reader, serialLimit)
	if err != nil {
		return tls.Certificate{}, err
	}

	var ips []net.IP
	ips = append(ips, net.ParseIP("127.0.0.1"), net.ParseIP("::1"))
	if ifaces, err := net.InterfaceAddrs(); err == nil {
		for _, addr := range ifaces {
			if ipNet, ok := addr.(*net.IPNet); ok && ipNet.IP.To4() != nil {
				ips = append(ips, ipNet.IP.To4())
			}
		}
	}

	tmpl := x509.Certificate{
		SerialNumber: serial,
		Subject: pkix.Name{
			CommonName:   "AeroDes Local Gateway",
			Organization: []string{"AeroDes"},
		},
		NotBefore:             time.Now().Add(-1 * time.Hour),
		NotAfter:              time.Now().Add(365 * 24 * time.Hour),
		KeyUsage:              x509.KeyUsageKeyEncipherment | x509.KeyUsageDigitalSignature,
		ExtKeyUsage:           []x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth},
		BasicConstraintsValid: true,
		DNSNames:              []string{"localhost"},
		IPAddresses:           ips,
	}

	derBytes, err := x509.CreateCertificate(rand.Reader, &tmpl, &tmpl, &priv.PublicKey, priv)
	if err != nil {
		return tls.Certificate{}, err
	}

	return tls.Certificate{
		Certificate: [][]byte{derBytes},
		PrivateKey:  priv,
	}, nil
}

func printGatewayURLs(httpPort, httpsPort int) {
	ifaces, err := net.InterfaceAddrs()
	if err != nil {
		return
	}
	fmt.Println("Open on iPhone (Safari) or Android (Chrome):")
	for _, addr := range ifaces {
		ipNet, ok := addr.(*net.IPNet)
		if !ok || ipNet.IP.IsLoopback() {
			continue
		}
		v4 := ipNet.IP.To4()
		if v4 == nil {
			continue
		}
		s := v4.String()
		tag := ""
		if strings.HasPrefix(s, "100.") {
			tag = "  [Tailscale - works over 4G/5G/any Wi-Fi]"
		} else if strings.HasPrefix(s, "192.168.") || strings.HasPrefix(s, "10.") {
			tag = "  [LAN]"
		}
		fmt.Printf("  - http://%s:%d%s\n", s, httpPort, tag)
		if httpsPort > 0 {
			fmt.Printf("  - https://%s:%d  [WebCodecs 60fps low-latency]\n", s, httpsPort)
		}
	}
	fmt.Printf("  Tip: for zero-warning HTTPS on Tailscale, run: tailscale serve %d\n", httpPort)
}

func resolveWebPreset(name string, inFps, inBitrate, inMaxHeight uint16) (fps, bitrate, maxHeight uint16, presetID uint8) {
	switch strings.ToLower(strings.TrimSpace(name)) {
	case "strong", "1", "fullhd":
		fps, bitrate, maxHeight, presetID = 60, 8000, 1080, presetStrong
	case "weak", "2", "low":
		fps, bitrate, maxHeight, presetID = 30, 1500, 480, presetWeak
	case "game", "gameplay", "3", "mid":
		fps, bitrate, maxHeight, presetID = 60, 4500, 720, presetGameplay
	default:
		fps, bitrate, maxHeight, presetID = inFps, inBitrate, inMaxHeight, presetCustom
	}
	if inFps >= 10 && inFps <= 60 && presetID == presetCustom {
		fps = inFps
	}
	if inBitrate >= 500 && inBitrate <= 20000 && presetID == presetCustom {
		bitrate = inBitrate
	}
	if fps < 10 || fps > 60 {
		fps = 30
	}
	if bitrate < 500 || bitrate > 20000 {
		bitrate = 3000
	}
	return
}

func handleWebSocket(hostAddr string, w http.ResponseWriter, r *http.Request) {
	ws, err := UpgradeWebSocket(w, r)
	if err != nil {
		return
	}
	defer ws.Close()

	sendJSON := func(v any) {
		b, err := json.Marshal(v)
		if err == nil {
			_ = ws.WriteText(b)
		}
	}

	// Wait for initial auth message from browser
	op, raw, err := ws.ReadMessage()
	if err != nil || op != wsOpText {
		return
	}
	var auth wsClientMsg
	if err := json.Unmarshal(raw, &auth); err != nil || auth.Type != "auth" {
		sendJSON(map[string]any{"type": "error", "message": "expected auth packet"})
		return
	}

	fps, bitrate, maxHeight, presetID := resolveWebPreset(auth.Preset, auth.FPS, auth.Bitrate, auth.MaxHeight)
	mode := auth.Mode
	if mode != "webcodecs" && mode != "fmp4" {
		mode = "fmp4"
	}

	log.Printf("[WEB] Connecting mobile client %s -> Host %s (mode=%s, preset=%d, maxH=%d, %dfps, %dkbps)",
		r.RemoteAddr, hostAddr, mode, presetID, maxHeight, fps, bitrate)
	session, err := DialHost(hostAddr, auth.Password, fps, bitrate, maxHeight, presetID)
	if err != nil {
		log.Printf("[WEB] Auth/connect failed for %s: %v", r.RemoteAddr, err)
		sendJSON(map[string]any{"type": "error", "message": err.Error()})
		return
	}
	defer session.Close()

	sendJSON(map[string]any{
		"type":   "ready",
		"width":  session.Width,
		"height": session.Height,
		"mode":   mode,
	})
	_ = session.SendRequestKeyframe()

	var wg sync.WaitGroup
	done := make(chan struct{})
	closeDone := sync.OnceFunc(func() { close(done) })
	var curFpsMu sync.Mutex
	curFps := uint32(fps)

	// Goroutine 1: Host -> Mobile browser (video + display changes + pong)
	wg.Add(1)
	go func() {
		defer wg.Done()
		defer closeDone()

		muxer := NewH264Fmp4Muxer(session.Width, session.Height, uint32(fps))
		lastCodec := ""

		for {
			mtype, payload, err := session.RecvEncrypted()
			if err != nil {
				return
			}

			switch mtype {
			case msgVideoFrameTcp:
				vf, ok := parseVideoFramePayload(payload)
				if !ok || len(vf.Data) == 0 {
					continue
				}

				if mode == "webcodecs" {
					// Detect SPS codec string so browser configures exact AVC profile/level
					for _, nal := range SplitAnnexB(vf.Data) {
						if len(nal) >= 4 && (nal[0]&0x1F) == 7 {
							c := fmt.Sprintf("avc1.%02x%02x%02x", nal[1], nal[2], nal[3])
							if c != lastCodec {
								lastCodec = c
								sendJSON(map[string]any{
									"type":   "codec",
									"codec":  c,
									"width":  session.Width,
									"height": session.Height,
								})
							}
							break
						}
					}
					pkt := make([]byte, 10+len(vf.Data))
					pkt[0] = 0x01 // WebCodecs H.264 Annex-B chunk
					if vf.Keyframe {
						pkt[1] = 1
					}
					binary.LittleEndian.PutUint64(pkt[2:10], vf.TimestampUs)
					copy(pkt[10:], vf.Data)
					if err := ws.WriteBinary(pkt); err != nil {
						return
					}
				} else {
					initSeg, mediaSeg, _ := muxer.FeedAccessUnit(vf.Data)
					if len(initSeg) > 0 {
						c := muxer.CodecString()
						if c != lastCodec {
							lastCodec = c
							sendJSON(map[string]any{
								"type":   "codec",
								"codec":  c,
								"width":  session.Width,
								"height": session.Height,
							})
						}
						pkt := make([]byte, 1+len(initSeg))
						pkt[0] = 0x02 // fMP4 init segment
						copy(pkt[1:], initSeg)
						if err := ws.WriteBinary(pkt); err != nil {
							return
						}
					}
					if len(mediaSeg) > 0 {
						pkt := make([]byte, 1+len(mediaSeg))
						pkt[0] = 0x03 // fMP4 media segment
						copy(pkt[1:], mediaSeg)
						if err := ws.WriteBinary(pkt); err != nil {
							return
						}
					}
				}

			case msgDisplayChanged:
				if len(payload) >= 8 {
					w := binary.LittleEndian.Uint32(payload[0:4])
					h := binary.LittleEndian.Uint32(payload[4:8])
					session.Width = w
					session.Height = h
					curFpsMu.Lock()
					f := curFps
					curFpsMu.Unlock()
					muxer.Reset(w, h, f)
					lastCodec = ""
					sendJSON(map[string]any{"type": "display", "width": w, "height": h})
					_ = session.SendRequestKeyframe()
				}

			case msgPong:
				if len(payload) >= 8 {
					ts := binary.LittleEndian.Uint64(payload[0:8])
					sendJSON(map[string]any{"type": "pong", "t": ts})
				}

			case msgDisconnect:
				return
			}
		}
	}()

	// Goroutine 2: Keepalive ping to Host every 3s so Host TCP socket never times out
	wg.Add(1)
	go func() {
		defer wg.Done()
		ticker := time.NewTicker(3 * time.Second)
		defer ticker.Stop()
		for {
			select {
			case <-done:
				return
			case <-ticker.C:
				if err := session.SendPing(uint64(time.Now().UnixMicro())); err != nil {
					closeDone()
					return
				}
			}
		}
	}()

	// Main loop: Mobile browser -> Host input/control
	for {
		op, msgBytes, err := ws.ReadMessage()
		if err != nil {
			break
		}
		if op != wsOpText {
			continue
		}
		var m wsClientMsg
		if err := json.Unmarshal(msgBytes, &m); err != nil {
			continue
		}
		switch m.Type {
		case "mm":
			_ = session.SendMouseMove(m.X, m.Y)
		case "mb":
			_ = session.SendMouseButton(m.Button, m.Down, m.X, m.Y)
		case "mw":
			if m.DeltaY != 0 {
				_ = session.SendMouseWheel(m.DeltaY, false, m.X, m.Y)
			}
			if m.DeltaX != 0 {
				_ = session.SendMouseWheel(m.DeltaX, true, m.X, m.Y)
			}
		case "key":
			_ = session.SendKeyEvent(m.Scan, m.Flags, m.VK)
		case "clip":
			_ = session.SendClipboard(m.Text)
		case "keyframe":
			_ = session.SendRequestKeyframe()
		case "quality":
			nfps, nbr, nmaxH, npid := resolveWebPreset(m.Preset, m.FPS, m.Bitrate, m.MaxHeight)
			curFpsMu.Lock()
			curFps = uint32(nfps)
			curFpsMu.Unlock()
			_ = session.SendQuality(nfps, nbr, nmaxH, npid)
		case "release":
			_ = session.SendReleaseKeys()
		case "ping":
			sendJSON(map[string]any{"type": "pong", "t": m.T})
		}
	}

	closeDone()
	session.Close()
	wg.Wait()
	log.Printf("[WEB] Mobile client %s disconnected.", r.RemoteAddr)
}

func main() {
	hostAddr := flag.String("host", "127.0.0.1:48100", "AeroDesHost TCP address")
	httpPort := flag.Int("port", 48180, "HTTP listen port (works with Tailscale IP & tailscale serve)")
	httpsPort := flag.Int("https-port", 48443, "HTTPS listen port with auto self-signed TLS (0 to disable)")
	flag.Parse()

	staticFS, err := fs.Sub(embeddedStatic, "static")
	if err != nil {
		log.Fatalf("embedded static fs error: %v", err)
	}

	mux := http.NewServeMux()
	fileServer := http.FileServer(http.FS(staticFS))
	mux.HandleFunc("/", func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Cache-Control", "no-cache")
		fileServer.ServeHTTP(w, r)
	})
	mux.HandleFunc("/ws", func(w http.ResponseWriter, r *http.Request) {
		handleWebSocket(*hostAddr, w, r)
	})

	fmt.Println("===================================================")
	fmt.Println("  AeroDesWeb Mobile Gateway (Android + iOS PWA)")
	fmt.Println("===================================================")
	fmt.Printf("Upstream AeroDesHost: %s\n", *hostAddr)
	printGatewayURLs(*httpPort, *httpsPort)
	fmt.Println()

	if *httpsPort > 0 {
		cert, err := generateSelfSignedTLS()
		if err != nil {
			log.Printf("[WARN] Self-signed TLS generation failed: %v", err)
		} else {
			tlsSrv := &http.Server{
				Addr:      fmt.Sprintf(":%d", *httpsPort),
				Handler:   mux,
				TLSConfig: &tls.Config{Certificates: []tls.Certificate{cert}},
			}
			go func() {
				log.Printf("[HTTPS] Listening on :%d", *httpsPort)
				if err := tlsSrv.ListenAndServeTLS("", ""); err != nil {
					log.Printf("[HTTPS] Stopped: %v", err)
				}
			}()
		}
	}

	log.Printf("[HTTP] Listening on :%d", *httpPort)
	if err := http.ListenAndServe(fmt.Sprintf(":%d", *httpPort), mux); err != nil {
		log.Fatalf("[HTTP] Listen failed: %v", err)
	}
}
