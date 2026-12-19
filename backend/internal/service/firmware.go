package service

import (
	"bytes"
	"context"
	"crypto/sha256"
	"encoding/binary"
	"encoding/hex"
	"fmt"
	"io"
	"regexp"
	"slices"
	"strconv"
	"strings"
	"sync"
	"time"

	"github.com/michaelkleinhenz/knowpod-service/backend/internal/domain/settings"
	"github.com/michaelkleinhenz/knowpod-service/backend/internal/ports"
)

// Firmware images: what the recorders' bootloader expects.
const (
	// MaxFirmwareUpload is the largest file an administrator may upload: a merged image
	// (bootloader, partition table and app, as the release workflow builds them) of a
	// 16 MB flash.
	MaxFirmwareUpload = 16 << 20
	// maxFirmwareApp is the size of an app partition (default_16MB.csv: 0x640000).
	maxFirmwareApp = 0x640000
	// The app's place in a merged image, and the partition table's.
	mergedAppOffset       = 0x10000
	mergedPartitionOffset = 0x8000
	espImageMagic         = 0xE9
	// firmwareTag starts the marker every knowpod firmware carries:
	// "KNOWPOD-FIRMWARE board=<board> version=<version>;".
	firmwareTag = "KNOWPOD-FIRMWARE "
)

var (
	firmwareBoard   = regexp.MustCompile(`^[a-z0-9][a-z0-9-]{0,39}$`)
	firmwareVersion = regexp.MustCompile(`^\d+\.\d+\.\d+([-+][0-9A-Za-z.-]{1,32})?$`)
	firmwareMarker  = regexp.MustCompile(firmwareTag + `board=([a-z0-9-]{1,40}) version=([0-9A-Za-z.+-]{1,40});`)
)

// FirmwareView is a firmware image as the admin UI lists it.
type FirmwareView struct {
	Board      string    `json:"board"`
	Version    string    `json:"version"`
	Size       int64     `json:"size"`
	SHA256     string    `json:"sha256"`
	FileName   string    `json:"fileName,omitempty"`
	UploadedAt time.Time `json:"uploadedAt"`
}

// DeviceFirmware is the firmware a recorder is offered.
type DeviceFirmware struct {
	Board   string `json:"board"`
	Version string `json:"version"`
	Size    int64  `json:"size"`
	SHA256  string `json:"sha256"`
	// Newer tells whether the version is newer than the one the recorder said it runs.
	Newer bool `json:"newer"`
}

// FirmwareUpload is an administrator's upload. Board and version may be empty when the
// file names them in its marker.
type FirmwareUpload struct {
	Board    string
	Version  string
	FileName string
}

// FirmwareService keeps one firmware image per board for the recorders to update
// themselves over the air.
type FirmwareService struct {
	settings ports.SettingsRepository
	objects  ports.ObjectStore
	now      func() time.Time
	mu       sync.Mutex // serializes uploads and deletes
}

// NewFirmwareService builds the service.
func NewFirmwareService(st ports.SettingsRepository, objects ports.ObjectStore) *FirmwareService {
	return &FirmwareService{settings: st, objects: objects, now: time.Now}
}

func firmwareView(img settings.FirmwareImage) FirmwareView {
	return FirmwareView{Board: img.Board, Version: img.Version, Size: img.Size, SHA256: img.SHA256,
		FileName: img.FileName, UploadedAt: img.UploadedAt}
}

// List returns the current image of each board, by board.
func (s *FirmwareService) List(ctx context.Context) ([]FirmwareView, error) {
	fw, err := s.settings.Firmware(ctx)
	if err != nil {
		return nil, err
	}
	out := make([]FirmwareView, 0, len(fw.Images))
	for _, img := range fw.Images {
		out = append(out, firmwareView(img))
	}
	slices.SortFunc(out, func(a, b FirmwareView) int { return strings.Compare(a.Board, b.Board) })
	return out, nil
}

// Upload stores a firmware image as the board's current one, replacing the previous one.
// It takes app images (firmware.bin) and merged images (the release's
// knowpod-<version>-<board>.bin), whose app it keeps.
func (s *FirmwareService) Upload(ctx context.Context, body io.Reader, in FirmwareUpload) (*FirmwareView, error) {
	data, err := io.ReadAll(io.LimitReader(body, MaxFirmwareUpload+1))
	if err != nil {
		return nil, err
	}
	if len(data) > MaxFirmwareUpload {
		return nil, fmt.Errorf("%w: firmware files can be at most %d MB", ErrTooLarge, MaxFirmwareUpload>>20)
	}
	app, err := firmwareApp(data)
	if err != nil {
		return nil, err
	}

	board, version := strings.TrimSpace(in.Board), strings.TrimSpace(in.Version)
	if m := firmwareMarker.FindSubmatch(app); m != nil {
		if board != "" && board != string(m[1]) {
			return nil, fmt.Errorf("%w: this file is the firmware for %q, not %q", ErrInvalidInput, m[1], board)
		}
		board = string(m[1])
		if version == "" {
			version = string(m[2])
		}
	}
	if board == "" || version == "" {
		return nil, fmt.Errorf("%w: the file doesn't say which board and version it is; give them", ErrInvalidInput)
	}
	if !firmwareBoard.MatchString(board) {
		return nil, fmt.Errorf("%w: invalid board name", ErrInvalidInput)
	}
	if !firmwareVersion.MatchString(version) {
		return nil, fmt.Errorf("%w: the version must look like 1.2.3", ErrInvalidInput)
	}

	sum := sha256.Sum256(app)
	img := settings.FirmwareImage{
		Board: board, Version: version, Size: int64(len(app)), SHA256: hex.EncodeToString(sum[:]),
		FileName: fileBase(in.FileName), UploadedAt: s.now().UTC(),
	}
	img.Key = "firmware/" + board + "/" + img.SHA256 + ".bin"

	s.mu.Lock()
	defer s.mu.Unlock()
	if err := s.objects.Put(ctx, img.Key, bytes.NewReader(app), img.Size, "application/octet-stream"); err != nil {
		return nil, err
	}
	fw, err := s.settings.Firmware(ctx)
	if err != nil {
		return nil, err
	}
	var old string
	if i := slices.IndexFunc(fw.Images, func(x settings.FirmwareImage) bool { return x.Board == board }); i >= 0 {
		old = fw.Images[i].Key
		fw.Images[i] = img
	} else {
		fw.Images = append(fw.Images, img)
	}
	fw.UpdatedAt = img.UploadedAt
	if err := s.settings.SaveFirmware(ctx, fw); err != nil {
		return nil, err
	}
	if old != "" && old != img.Key {
		_ = s.objects.Delete(ctx, old)
	}
	v := firmwareView(img)
	return &v, nil
}

// Delete removes the board's image; its recorders are then offered no update.
func (s *FirmwareService) Delete(ctx context.Context, board string) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	fw, err := s.settings.Firmware(ctx)
	if err != nil {
		return err
	}
	i := slices.IndexFunc(fw.Images, func(x settings.FirmwareImage) bool { return x.Board == board })
	if i < 0 {
		return ErrNotFound
	}
	key := fw.Images[i].Key
	fw.Images = slices.Delete(fw.Images, i, i+1)
	fw.UpdatedAt = s.now().UTC()
	if err := s.settings.SaveFirmware(ctx, fw); err != nil {
		return err
	}
	_ = s.objects.Delete(ctx, key)
	return nil
}

func (s *FirmwareService) image(ctx context.Context, board string) (*settings.FirmwareImage, error) {
	fw, err := s.settings.Firmware(ctx)
	if err != nil {
		return nil, err
	}
	for _, img := range fw.Images {
		if img.Board == board {
			return &img, nil
		}
	}
	return nil, ErrNotFound
}

// ForDevice returns the board's firmware, and whether it is newer than `current` (the
// version the recorder runs). ErrNotFound when the board has none.
func (s *FirmwareService) ForDevice(ctx context.Context, board, current string) (*DeviceFirmware, error) {
	img, err := s.image(ctx, board)
	if err != nil {
		return nil, err
	}
	return &DeviceFirmware{Board: img.Board, Version: img.Version, Size: img.Size, SHA256: img.SHA256,
		Newer: CompareVersions(img.Version, current) > 0}, nil
}

// Open reads the board's firmware image.
func (s *FirmwareService) Open(ctx context.Context, board string) (io.ReadCloser, *DeviceFirmware, error) {
	img, err := s.image(ctx, board)
	if err != nil {
		return nil, nil, err
	}
	rc, err := s.objects.Get(ctx, img.Key, 0, -1)
	if err != nil {
		return nil, nil, err
	}
	return rc, &DeviceFirmware{Board: img.Board, Version: img.Version, Size: img.Size, SHA256: img.SHA256}, nil
}

// firmwareApp returns the app image in an uploaded file: the file itself, or the app part
// of a merged image.
func firmwareApp(data []byte) ([]byte, error) {
	notFirmware := fmt.Errorf("%w: this is not an ESP32 firmware image", ErrInvalidInput)
	if len(data) < 32 || data[0] != espImageMagic {
		return nil, notFirmware
	}
	isApp := func(d []byte) bool {
		// The image header (magic, segment count, ...), then the app descriptor in the
		// first segment
		return len(d) >= 36 && d[0] == espImageMagic && d[1] > 0 && d[1] <= 16 &&
			binary.LittleEndian.Uint32(d[32:36]) == 0xABCD5432
	}
	// A merged image starts with the bootloader; its partition table (entries start with
	// 0xAA 0x50) is at 0x8000 and the app at 0x10000
	if !isApp(data) && len(data) > mergedAppOffset+36 &&
		data[mergedPartitionOffset] == 0xAA && data[mergedPartitionOffset+1] == 0x50 {
		data = data[mergedAppOffset:]
	}
	if !isApp(data) {
		return nil, notFirmware
	}
	n, ok := appImageLength(data)
	if !ok {
		return nil, fmt.Errorf("%w: the firmware image is cut off", ErrInvalidInput)
	}
	data = data[:n]
	if len(data) > maxFirmwareApp {
		return nil, fmt.Errorf("%w: the app is larger than its partition (%d bytes)", ErrTooLarge, maxFirmwareApp)
	}
	return data, nil
}

// appImageLength returns the length of the ESP app image at the start of d: the 24-byte
// header, its segments (8-byte header and data each), the checksum byte after padding to
// 16 bytes, and the SHA-256 when the header says one is appended.
func appImageLength(d []byte) (int, bool) {
	const headerLen = 24
	segments := int(d[1])
	pos := headerLen
	for range segments {
		if pos+8 > len(d) {
			return 0, false
		}
		pos += 8 + int(binary.LittleEndian.Uint32(d[pos+4:pos+8]))
	}
	pos += 16 - pos%16 // padding, the checksum in the last byte
	if d[23] == 1 {
		pos += 32
	}
	if pos > len(d) {
		return 0, false
	}
	return pos, true
}

// CompareVersions compares two versions like "1.2.3" by their numbers: -1, 0 or 1. A
// suffix ("-dev") makes a version older than the same one without it. Anything that isn't
// a version is older than every version.
func CompareVersions(a, b string) int {
	pa, sa, oka := splitVersion(a)
	pb, sb, okb := splitVersion(b)
	switch {
	case !oka && !okb:
		return 0
	case !oka:
		return -1
	case !okb:
		return 1
	}
	for i := range pa {
		if pa[i] != pb[i] {
			if pa[i] < pb[i] {
				return -1
			}
			return 1
		}
	}
	switch {
	case sa == sb:
		return 0
	case sa == "":
		return 1
	case sb == "":
		return -1
	}
	return strings.Compare(sa, sb)
}

func splitVersion(v string) ([3]int, string, bool) {
	var out [3]int
	v = strings.TrimPrefix(strings.TrimSpace(v), "v")
	suffix := ""
	if i := strings.IndexAny(v, "-+"); i >= 0 {
		v, suffix = v[:i], v[i:]
	}
	parts := strings.Split(v, ".")
	if len(parts) != 3 {
		return out, "", false
	}
	for i, p := range parts {
		n, err := strconv.Atoi(p)
		if err != nil || n < 0 {
			return out, "", false
		}
		out[i] = n
	}
	return out, suffix, true
}

func fileBase(name string) string {
	if i := strings.LastIndexAny(name, `/\`); i >= 0 {
		name = name[i+1:]
	}
	if len(name) > 200 {
		name = name[:200]
	}
	return name
}
