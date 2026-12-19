package http

import (
	"bytes"
	"encoding/binary"
	"testing"

	"github.com/michaelkleinhenz/knowpod-service/backend/internal/service"
)

// testFirmware builds a minimal ESP app image carrying the knowpod marker.
func testFirmware(board, version string) []byte {
	seg := make([]byte, 128)
	binary.LittleEndian.PutUint32(seg, 0xABCD5432)
	copy(seg[48:], "KNOWPOD-FIRMWARE board="+board+" version="+version+";")
	img := make([]byte, 24, 512)
	img[0], img[1] = 0xE9, 1
	var hdr [8]byte
	binary.LittleEndian.PutUint32(hdr[4:], uint32(len(seg)))
	img = append(append(img, hdr[:]...), seg...)
	return append(img, make([]byte, 16-len(img)%16)...)
}

func TestFirmwareAdminAndDevice(t *testing.T) {
	f := newAPIFixture(t)
	admin := f.signedIn(adminEmail, adminPassword)
	var reg registerDeviceResponse
	if res := admin.do("POST", "/api/v1/devices", map[string]string{"name": "sticky"}, nil, &reg); res.StatusCode != 201 {
		t.Fatalf("register: %d", res.StatusCode)
	}
	dev := f.script(reg.Token)

	if res := dev.do("GET", "/api/v1/firmware?board=reterminal-sticky&version=0.20.0", nil, nil, nil); res.StatusCode != 404 {
		t.Fatalf("before upload: %d", res.StatusCode)
	}
	// Devices can't upload firmware
	img := testFirmware("reterminal-sticky", "0.21.0")
	if res := dev.do("POST", "/api/v1/admin/firmware", img, nil, nil); res.StatusCode != 401 {
		t.Fatalf("device upload: %d", res.StatusCode)
	}

	var up service.FirmwareView
	if res := admin.do("POST", "/api/v1/admin/firmware?name=firmware.bin", img, nil, &up); res.StatusCode != 201 || up.Version != "0.21.0" {
		t.Fatalf("upload: %d %+v", res.StatusCode, up)
	}
	var list []service.FirmwareView
	if res := admin.do("GET", "/api/v1/admin/firmware", nil, nil, &list); res.StatusCode != 200 || len(list) != 1 {
		t.Fatalf("list: %d %+v", res.StatusCode, list)
	}

	var offer service.DeviceFirmware
	if res := dev.do("GET", "/api/v1/firmware?board=reterminal-sticky&version=0.20.0", nil, nil, &offer); res.StatusCode != 200 || !offer.Newer || offer.SHA256 != up.SHA256 {
		t.Fatalf("offer: %d %+v", res.StatusCode, offer)
	}
	var data []byte
	res := dev.do("GET", "/api/v1/firmware/download?board=reterminal-sticky", nil, nil, &data)
	if res.StatusCode != 200 || !bytes.Equal(data, img) || res.Header.Get("X-Firmware-Version") != "0.21.0" {
		t.Fatalf("download: %d, %d bytes", res.StatusCode, len(data))
	}

	if res := admin.do("POST", "/api/v1/admin/firmware", []byte("nope"), nil, nil); res.StatusCode != 400 {
		t.Fatalf("garbage: %d", res.StatusCode)
	}
	if res := admin.do("DELETE", "/api/v1/admin/firmware/reterminal-sticky", nil, nil, nil); res.StatusCode != 204 {
		t.Fatalf("delete: %d", res.StatusCode)
	}
	if res := dev.do("GET", "/api/v1/firmware/download?board=reterminal-sticky", nil, nil, nil); res.StatusCode != 404 {
		t.Fatalf("after delete: %d", res.StatusCode)
	}
}
