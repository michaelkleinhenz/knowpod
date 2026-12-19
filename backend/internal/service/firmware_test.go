package service

import (
	"bytes"
	"context"
	"encoding/binary"
	"errors"
	"io"
	"testing"

	"github.com/michaelkleinhenz/knowpod-service/backend/internal/repository/memory"
	memstore "github.com/michaelkleinhenz/knowpod-service/backend/internal/storage/memory"
)

// fakeApp builds an ESP app image: header, one segment starting with the app descriptor
// and holding the marker (if any), padding and checksum, and an appended SHA-256.
func fakeApp(marker string) []byte {
	seg := make([]byte, 256)
	binary.LittleEndian.PutUint32(seg, 0xABCD5432)
	copy(seg[64:], marker)
	img := make([]byte, 24, 1024)
	img[0], img[1], img[23] = espImageMagic, 1, 1
	var hdr [8]byte
	binary.LittleEndian.PutUint32(hdr[0:], 0x3C000020)
	binary.LittleEndian.PutUint32(hdr[4:], uint32(len(seg)))
	img = append(img, hdr[:]...)
	img = append(img, seg...)
	img = append(img, make([]byte, 16-len(img)%16)...)
	img[len(img)-1] = 0x5A // checksum
	return append(img, bytes.Repeat([]byte{0xFF}, 32)...)
}

// fakeMerged puts the app behind a bootloader and partition table, as merge_bin does.
func fakeMerged(app []byte) []byte {
	out := bytes.Repeat([]byte{0xFF}, mergedAppOffset)
	out[0], out[1] = espImageMagic, 3
	out[mergedPartitionOffset], out[mergedPartitionOffset+1] = 0xAA, 0x50
	return append(out, app...)
}

func TestFirmwareUploadAndOffer(t *testing.T) {
	ctx := context.Background()
	objects := memstore.New()
	s := NewFirmwareService(memory.NewSettings(), objects)

	app := fakeApp("KNOWPOD-FIRMWARE board=reterminal-sticky version=0.21.0;")
	v, err := s.Upload(ctx, bytes.NewReader(app), FirmwareUpload{FileName: "dir/firmware.bin"})
	if err != nil {
		t.Fatal(err)
	}
	if v.Board != "reterminal-sticky" || v.Version != "0.21.0" || v.Size != int64(len(app)) || v.FileName != "firmware.bin" {
		t.Fatalf("got %+v", v)
	}

	fw, err := s.ForDevice(ctx, "reterminal-sticky", "0.20.0")
	if err != nil || !fw.Newer || fw.SHA256 != v.SHA256 {
		t.Fatalf("offer %+v, %v", fw, err)
	}
	if fw, _ := s.ForDevice(ctx, "reterminal-sticky", "0.21.0"); fw.Newer {
		t.Fatal("same version offered as newer")
	}
	if _, err := s.ForDevice(ctx, "esp32-c6-epaper-154", "0.1.0"); !errors.Is(err, ErrNotFound) {
		t.Fatalf("other board: %v", err)
	}

	rc, _, err := s.Open(ctx, "reterminal-sticky")
	if err != nil {
		t.Fatal(err)
	}
	got, _ := io.ReadAll(rc)
	rc.Close()
	if !bytes.Equal(got, app) {
		t.Fatal("downloaded image differs")
	}

	// A merged image of a newer version replaces it; only its app part is kept, and the
	// old image's object is gone
	app2 := fakeApp("KNOWPOD-FIRMWARE board=reterminal-sticky version=0.22.0;")
	v2, err := s.Upload(ctx, bytes.NewReader(fakeMerged(app2)), FirmwareUpload{})
	if err != nil {
		t.Fatal(err)
	}
	if v2.Size != int64(len(app2)) || v2.Version != "0.22.0" {
		t.Fatalf("merged: %+v", v2)
	}
	if _, err := objects.Get(ctx, "firmware/reterminal-sticky/"+v.SHA256+".bin", 0, -1); !errors.Is(err, ErrNotFound) {
		t.Fatalf("old image kept: %v", err)
	}
	list, _ := s.List(ctx)
	if len(list) != 1 || list[0].Version != "0.22.0" {
		t.Fatalf("list %+v", list)
	}

	if err := s.Delete(ctx, "reterminal-sticky"); err != nil {
		t.Fatal(err)
	}
	if _, err := s.ForDevice(ctx, "reterminal-sticky", ""); !errors.Is(err, ErrNotFound) {
		t.Fatalf("after delete: %v", err)
	}
}

func TestFirmwareUploadRejects(t *testing.T) {
	ctx := context.Background()
	s := NewFirmwareService(memory.NewSettings(), memstore.New())
	cases := map[string]struct {
		data []byte
		in   FirmwareUpload
	}{
		"not firmware": {[]byte("hello world, this is not a firmware image at all"), FirmwareUpload{Board: "x", Version: "1.0.0"}},
		"no marker":    {fakeApp(""), FirmwareUpload{}},
		"other board":  {fakeApp("KNOWPOD-FIRMWARE board=reterminal-sticky version=0.21.0;"), FirmwareUpload{Board: "esp32-c6-epaper-154"}},
		"bad version":  {fakeApp(""), FirmwareUpload{Board: "x", Version: "latest"}},
		"cut off":      {fakeApp("")[:100], FirmwareUpload{Board: "x", Version: "1.0.0"}},
	}
	for name, c := range cases {
		if _, err := s.Upload(ctx, bytes.NewReader(c.data), c.in); !errors.Is(err, ErrInvalidInput) {
			t.Errorf("%s: %v", name, err)
		}
	}
	// Without a marker, board and version come from the admin
	if v, err := s.Upload(ctx, bytes.NewReader(fakeApp("")), FirmwareUpload{Board: "custom", Version: "1.0.0-dev"}); err != nil || v.Board != "custom" {
		t.Fatalf("%+v %v", v, err)
	}
}

func TestCompareVersions(t *testing.T) {
	for _, c := range []struct {
		a, b string
		want int
	}{
		{"0.21.0", "0.20.0", 1}, {"0.20.0", "0.20.0", 0}, {"0.9.0", "0.10.0", -1},
		{"1.0.0", "1.0.0-dev", 1}, {"1.0.0", "", 1}, {"", "1.0.0", -1}, {"v1.2.3", "1.2.3", 0},
	} {
		if got := CompareVersions(c.a, c.b); got != c.want {
			t.Errorf("CompareVersions(%q, %q) = %d, want %d", c.a, c.b, got, c.want)
		}
	}
}
