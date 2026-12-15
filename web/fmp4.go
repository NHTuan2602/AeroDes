// C:\Users\tuan\Desktop\AeroDes\web\fmp4.go
package main

import (
	"bytes"
	"encoding/binary"
	"fmt"
)

// H264Fmp4Muxer converts an H.264 Annex-B Access Unit stream into
// fragmented MP4 (ISOBMFF) segments playable by MediaSource (Android Chrome/Desktop)
// and ManagedMediaSource (Safari iOS 17.1+) even over plain HTTP.
type H264Fmp4Muxer struct {
	width     uint32
	height    uint32
	timescale uint32
	fps       uint32

	sps      []byte
	pps      []byte
	initSent bool
	seqNum   uint32
	baseTime uint64
}

func NewH264Fmp4Muxer(width, height, fps uint32) *H264Fmp4Muxer {
	if fps == 0 {
		fps = 30
	}
	return &H264Fmp4Muxer{
		width:     width,
		height:    height,
		timescale: 90000,
		fps:       fps,
		seqNum:    1,
	}
}

func (m *H264Fmp4Muxer) Reset(width, height, fps uint32) {
	if width > 0 {
		m.width = width
	}
	if height > 0 {
		m.height = height
	}
	if fps > 0 {
		m.fps = fps
	}
	m.sps = nil
	m.pps = nil
	m.initSent = false
	m.seqNum = 1
	m.baseTime = 0
}

func (m *H264Fmp4Muxer) CodecString() string {
	if len(m.sps) >= 4 {
		return fmt.Sprintf("avc1.%02x%02x%02x", m.sps[1], m.sps[2], m.sps[3])
	}
	return "avc1.42e01f"
}

// SplitAnnexB extracts raw NAL units (without start codes) from an Annex-B buffer.
func SplitAnnexB(data []byte) [][]byte {
	var nals [][]byte
	n := len(data)
	i := 0
	start := -1

	for i < n {
		scLen := 0
		if i+3 <= n && data[i] == 0 && data[i+1] == 0 && data[i+2] == 1 {
			scLen = 3
		} else if i+4 <= n && data[i] == 0 && data[i+1] == 0 && data[i+2] == 0 && data[i+3] == 1 {
			scLen = 4
		}
		if scLen > 0 {
			if start >= 0 && i > start {
				nals = append(nals, data[start:i])
			}
			i += scLen
			start = i
		} else {
			i++
		}
	}
	if start >= 0 && start < n {
		nals = append(nals, data[start:n])
	}
	return nals
}

// FeedAccessUnit processes one Annex-B Access Unit.
// Returns optional initSeg (ftyp+moov when SPS+PPS first arrive or change) and mediaSeg (moof+mdat).
func (m *H264Fmp4Muxer) FeedAccessUnit(annexB []byte) (initSeg []byte, mediaSeg []byte, isKey bool) {
	nals := SplitAnnexB(annexB)
	if len(nals) == 0 {
		return nil, nil, false
	}

	var avccBuf bytes.Buffer
	spsChanged := false
	hasVcl := false

	for _, nal := range nals {
		if len(nal) == 0 {
			continue
		}
		nalType := nal[0] & 0x1F
		switch nalType {
		case 7: // SPS
			if !bytes.Equal(m.sps, nal) {
				m.sps = append([]byte(nil), nal...)
				spsChanged = true
			}
		case 8: // PPS
			if !bytes.Equal(m.pps, nal) {
				m.pps = append([]byte(nil), nal...)
				spsChanged = true
			}
		case 5: // IDR slice
			isKey = true
			hasVcl = true
			writeAvccNal(&avccBuf, nal)
		case 1: // non-IDR slice
			hasVcl = true
			writeAvccNal(&avccBuf, nal)
		case 6: // SEI — keep if present
			writeAvccNal(&avccBuf, nal)
		}
	}

	if len(m.sps) < 4 || len(m.pps) < 1 {
		return nil, nil, false
	}

	if !m.initSent || spsChanged {
		initSeg = m.buildInitSegment()
		m.initSent = true
		m.seqNum = 1
		m.baseTime = 0
	}

	if !hasVcl || avccBuf.Len() == 0 {
		return initSeg, nil, isKey
	}

	duration := m.timescale / m.fps
	if duration == 0 {
		duration = 3000
	}
	mediaSeg = m.buildMediaSegment(avccBuf.Bytes(), duration, isKey)
	m.seqNum++
	m.baseTime += uint64(duration)
	return initSeg, mediaSeg, isKey
}

func writeAvccNal(buf *bytes.Buffer, nal []byte) {
	var lenBe [4]byte
	binary.BigEndian.PutUint32(lenBe[:], uint32(len(nal)))
	buf.Write(lenBe[:])
	buf.Write(nal)
}

func mp4Box(boxType string, payload []byte) []byte {
	out := make([]byte, 8+len(payload))
	binary.BigEndian.PutUint32(out[0:4], uint32(len(out)))
	copy(out[4:8], boxType)
	copy(out[8:], payload)
	return out
}

func mp4FullBox(boxType string, version byte, flags uint32, payload []byte) []byte {
	body := make([]byte, 4+len(payload))
	body[0] = version
	body[1] = byte((flags >> 16) & 0xFF)
	body[2] = byte((flags >> 8) & 0xFF)
	body[3] = byte(flags & 0xFF)
	copy(body[4:], payload)
	return mp4Box(boxType, body)
}

func (m *H264Fmp4Muxer) buildInitSegment() []byte {
	// ftyp
	var ftypBody bytes.Buffer
	ftypBody.WriteString("isom")
	_ = binary.Write(&ftypBody, binary.BigEndian, uint32(0x00000200))
	ftypBody.WriteString("isomiso2avc1mp41")
	ftyp := mp4Box("ftyp", ftypBody.Bytes())

	// mvhd (version 0)
	var mvhdBody bytes.Buffer
	_ = binary.Write(&mvhdBody, binary.BigEndian, uint32(0)) // creation
	_ = binary.Write(&mvhdBody, binary.BigEndian, uint32(0)) // modification
	_ = binary.Write(&mvhdBody, binary.BigEndian, m.timescale)
	_ = binary.Write(&mvhdBody, binary.BigEndian, uint32(0))          // duration
	_ = binary.Write(&mvhdBody, binary.BigEndian, uint32(0x00010000)) // rate 1.0
	_ = binary.Write(&mvhdBody, binary.BigEndian, uint16(0x0100))     // volume 1.0
	mvhdBody.Write(make([]byte, 10))                                  // reserved
	writeIdentityMatrix(&mvhdBody)
	mvhdBody.Write(make([]byte, 24))                         // pre_defined
	_ = binary.Write(&mvhdBody, binary.BigEndian, uint32(2)) // next_track_ID
	mvhd := mp4FullBox("mvhd", 0, 0, mvhdBody.Bytes())

	// tkhd (flags=3: enabled + in movie)
	var tkhdBody bytes.Buffer
	_ = binary.Write(&tkhdBody, binary.BigEndian, uint32(0))
	_ = binary.Write(&tkhdBody, binary.BigEndian, uint32(0))
	_ = binary.Write(&tkhdBody, binary.BigEndian, uint32(1)) // track_ID = 1
	_ = binary.Write(&tkhdBody, binary.BigEndian, uint32(0))
	_ = binary.Write(&tkhdBody, binary.BigEndian, uint32(0))
	tkhdBody.Write(make([]byte, 8))
	_ = binary.Write(&tkhdBody, binary.BigEndian, uint16(0)) // layer
	_ = binary.Write(&tkhdBody, binary.BigEndian, uint16(0)) // alt_group
	_ = binary.Write(&tkhdBody, binary.BigEndian, uint16(0)) // volume
	_ = binary.Write(&tkhdBody, binary.BigEndian, uint16(0))
	writeIdentityMatrix(&tkhdBody)
	_ = binary.Write(&tkhdBody, binary.BigEndian, m.width<<16)
	_ = binary.Write(&tkhdBody, binary.BigEndian, m.height<<16)
	tkhd := mp4FullBox("tkhd", 0, 0x000003, tkhdBody.Bytes())

	// mdhd
	var mdhdBody bytes.Buffer
	_ = binary.Write(&mdhdBody, binary.BigEndian, uint32(0))
	_ = binary.Write(&mdhdBody, binary.BigEndian, uint32(0))
	_ = binary.Write(&mdhdBody, binary.BigEndian, m.timescale)
	_ = binary.Write(&mdhdBody, binary.BigEndian, uint32(0))
	_ = binary.Write(&mdhdBody, binary.BigEndian, uint16(0x55C4)) // und
	_ = binary.Write(&mdhdBody, binary.BigEndian, uint16(0))
	mdhd := mp4FullBox("mdhd", 0, 0, mdhdBody.Bytes())

	// hdlr
	var hdlrBody bytes.Buffer
	_ = binary.Write(&hdlrBody, binary.BigEndian, uint32(0))
	hdlrBody.WriteString("vide")
	hdlrBody.Write(make([]byte, 12))
	hdlrBody.WriteString("AeroDes Video\x00")
	hdlr := mp4FullBox("hdlr", 0, 0, hdlrBody.Bytes())

	// vmhd
	vmhd := mp4FullBox("vmhd", 0, 0x000001, make([]byte, 8))

	// dinf -> dref -> url
	urlBox := mp4FullBox("url ", 0, 0x000001, nil)
	var drefBody bytes.Buffer
	_ = binary.Write(&drefBody, binary.BigEndian, uint32(1))
	drefBody.Write(urlBox)
	dinf := mp4Box("dinf", mp4FullBox("dref", 0, 0, drefBody.Bytes()))

	// avcC
	var avcc bytes.Buffer
	avcc.WriteByte(1)        // configurationVersion
	avcc.WriteByte(m.sps[1]) // AVCProfileIndication
	avcc.WriteByte(m.sps[2]) // profile_compatibility
	avcc.WriteByte(m.sps[3]) // AVCLevelIndication
	avcc.WriteByte(0xFF)     // lengthSizeMinusOne = 3 (4-byte NAL length)
	avcc.WriteByte(0xE1)     // numOfSequenceParameterSets = 1
	_ = binary.Write(&avcc, binary.BigEndian, uint16(len(m.sps)))
	avcc.Write(m.sps)
	avcc.WriteByte(1) // numOfPictureParameterSets = 1
	_ = binary.Write(&avcc, binary.BigEndian, uint16(len(m.pps)))
	avcc.Write(m.pps)
	avccBox := mp4Box("avcC", avcc.Bytes())

	// avc1
	var avc1 bytes.Buffer
	avc1.Write(make([]byte, 6))
	_ = binary.Write(&avc1, binary.BigEndian, uint16(1)) // data_reference_index
	avc1.Write(make([]byte, 16))
	_ = binary.Write(&avc1, binary.BigEndian, uint16(m.width))
	_ = binary.Write(&avc1, binary.BigEndian, uint16(m.height))
	_ = binary.Write(&avc1, binary.BigEndian, uint32(0x00480000)) // 72 dpi
	_ = binary.Write(&avc1, binary.BigEndian, uint32(0x00480000))
	_ = binary.Write(&avc1, binary.BigEndian, uint32(0))
	_ = binary.Write(&avc1, binary.BigEndian, uint16(1)) // frame_count
	avc1.Write(make([]byte, 32))                         // compressorname
	_ = binary.Write(&avc1, binary.BigEndian, uint16(0x0018))
	_ = binary.Write(&avc1, binary.BigEndian, uint16(0xFFFF))
	avc1.Write(avccBox)
	avc1Box := mp4Box("avc1", avc1.Bytes())

	// stsd + empty stts/stsc/stsz/stco
	var stsdBody bytes.Buffer
	_ = binary.Write(&stsdBody, binary.BigEndian, uint32(1))
	stsdBody.Write(avc1Box)
	stsd := mp4FullBox("stsd", 0, 0, stsdBody.Bytes())
	stts := mp4FullBox("stts", 0, 0, make([]byte, 4))
	stsc := mp4FullBox("stsc", 0, 0, make([]byte, 4))
	stsz := mp4FullBox("stsz", 0, 0, make([]byte, 8))
	stco := mp4FullBox("stco", 0, 0, make([]byte, 4))

	var stblBody bytes.Buffer
	stblBody.Write(stsd)
	stblBody.Write(stts)
	stblBody.Write(stsc)
	stblBody.Write(stsz)
	stblBody.Write(stco)
	stbl := mp4Box("stbl", stblBody.Bytes())

	var minfBody bytes.Buffer
	minfBody.Write(vmhd)
	minfBody.Write(dinf)
	minfBody.Write(stbl)
	minf := mp4Box("minf", minfBody.Bytes())

	var mdiaBody bytes.Buffer
	mdiaBody.Write(mdhd)
	mdiaBody.Write(hdlr)
	mdiaBody.Write(minf)
	mdia := mp4Box("mdia", mdiaBody.Bytes())

	var trakBody bytes.Buffer
	trakBody.Write(tkhd)
	trakBody.Write(mdia)
	trak := mp4Box("trak", trakBody.Bytes())

	// mvex -> trex
	var trexBody bytes.Buffer
	_ = binary.Write(&trexBody, binary.BigEndian, uint32(1)) // track_ID
	_ = binary.Write(&trexBody, binary.BigEndian, uint32(1)) // default_sample_description_index
	_ = binary.Write(&trexBody, binary.BigEndian, uint32(m.timescale/m.fps))
	_ = binary.Write(&trexBody, binary.BigEndian, uint32(0))
	_ = binary.Write(&trexBody, binary.BigEndian, uint32(0))
	mvex := mp4Box("mvex", mp4FullBox("trex", 0, 0, trexBody.Bytes()))

	var moovBody bytes.Buffer
	moovBody.Write(mvhd)
	moovBody.Write(trak)
	moovBody.Write(mvex)
	moov := mp4Box("moov", moovBody.Bytes())

	out := make([]byte, 0, len(ftyp)+len(moov))
	out = append(out, ftyp...)
	out = append(out, moov...)
	return out
}

func (m *H264Fmp4Muxer) buildMediaSegment(avccSample []byte, duration uint32, isKey bool) []byte {
	// mfhd
	var mfhdBody [4]byte
	binary.BigEndian.PutUint32(mfhdBody[:], m.seqNum)
	mfhd := mp4FullBox("mfhd", 0, 0, mfhdBody[:])

	// tfhd (flags = 0x020000: default-base-is-moof)
	var tfhdBody [4]byte
	binary.BigEndian.PutUint32(tfhdBody[:], 1) // track_ID
	tfhd := mp4FullBox("tfhd", 0, 0x020000, tfhdBody[:])

	// tfdt (version 1: 64-bit baseMediaDecodeTime)
	var tfdtBody [8]byte
	binary.BigEndian.PutUint64(tfdtBody[:], m.baseTime)
	tfdt := mp4FullBox("tfdt", 1, 0, tfdtBody[:])

	// trun (flags = 0x000701: data-offset + duration + size + flags)
	sampleFlags := uint32(0x01010000) // non-sync (P-frame)
	if isKey {
		sampleFlags = 0x02000000 // sync (IDR keyframe)
	}

	buildMoof := func(dataOffset int32) []byte {
		var trunBody bytes.Buffer
		_ = binary.Write(&trunBody, binary.BigEndian, uint32(1)) // sample_count
		_ = binary.Write(&trunBody, binary.BigEndian, dataOffset)
		_ = binary.Write(&trunBody, binary.BigEndian, duration)
		_ = binary.Write(&trunBody, binary.BigEndian, uint32(len(avccSample)))
		_ = binary.Write(&trunBody, binary.BigEndian, sampleFlags)
		trun := mp4FullBox("trun", 0, 0x000701, trunBody.Bytes())

		var trafBody bytes.Buffer
		trafBody.Write(tfhd)
		trafBody.Write(tfdt)
		trafBody.Write(trun)
		traf := mp4Box("traf", trafBody.Bytes())

		var moofBody bytes.Buffer
		moofBody.Write(mfhd)
		moofBody.Write(traf)
		return mp4Box("moof", moofBody.Bytes())
	}

	// Compute exact moof size so dataOffset points straight to mdat payload
	probeMoof := buildMoof(0)
	moof := buildMoof(int32(len(probeMoof) + 8))
	mdat := mp4Box("mdat", avccSample)

	out := make([]byte, 0, len(moof)+len(mdat))
	out = append(out, moof...)
	out = append(out, mdat...)
	return out
}

func writeIdentityMatrix(buf *bytes.Buffer) {
	vals := [9]uint32{0x00010000, 0, 0, 0, 0x00010000, 0, 0, 0, 0x40000000}
	for _, v := range vals {
		_ = binary.Write(buf, binary.BigEndian, v)
	}
}
