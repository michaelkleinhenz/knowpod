package http

import (
	"io"
	"net/http"
	"strconv"

	"github.com/go-chi/chi/v5"

	"github.com/michaelkleinhenz/knowpod-service/backend/internal/service"
)

// firmwareUnavailable answers when the server runs without firmware updates (tests).
func (s *Server) firmwareUnavailable(w http.ResponseWriter) bool {
	if s.firmware == nil {
		writeCode(w, http.StatusNotImplemented, "not_available", "firmware updates are not available")
		return true
	}
	return false
}

func (s *Server) handleListFirmware(w http.ResponseWriter, r *http.Request) {
	if s.firmwareUnavailable(w) {
		return
	}
	list, err := s.firmware.List(r.Context())
	if err != nil {
		s.writeErr(w, err)
		return
	}
	writeJSON(w, http.StatusOK, list)
}

// handleUploadFirmware takes the image as the request body; board and version come from the
// query or from the file's marker.
func (s *Server) handleUploadFirmware(w http.ResponseWriter, r *http.Request) {
	if s.firmwareUnavailable(w) {
		return
	}
	q := r.URL.Query()
	body := http.MaxBytesReader(w, r.Body, service.MaxFirmwareUpload+1)
	v, err := s.firmware.Upload(r.Context(), body, service.FirmwareUpload{
		Board: q.Get("board"), Version: q.Get("version"), FileName: q.Get("name"),
	})
	if err != nil {
		s.writeErr(w, err)
		return
	}
	s.log.Info("firmware uploaded", "board", v.Board, "version", v.Version, "size", v.Size)
	writeJSON(w, http.StatusCreated, v)
}

func (s *Server) handleDeleteFirmware(w http.ResponseWriter, r *http.Request) {
	if s.firmwareUnavailable(w) {
		return
	}
	if err := s.firmware.Delete(r.Context(), chi.URLParam(r, "board")); err != nil {
		s.writeErr(w, err)
		return
	}
	w.WriteHeader(http.StatusNoContent)
}

// handleDeviceFirmware tells a recorder which firmware its board has and whether it is
// newer than the version it runs.
func (s *Server) handleDeviceFirmware(w http.ResponseWriter, r *http.Request) {
	if s.firmwareUnavailable(w) {
		return
	}
	q := r.URL.Query()
	fw, err := s.firmware.ForDevice(r.Context(), q.Get("board"), q.Get("version"))
	if err != nil {
		s.writeErr(w, err)
		return
	}
	writeJSON(w, http.StatusOK, fw)
}

// handleDownloadFirmware sends the board's firmware image.
func (s *Server) handleDownloadFirmware(w http.ResponseWriter, r *http.Request) {
	if s.firmwareUnavailable(w) {
		return
	}
	rc, fw, err := s.firmware.Open(r.Context(), r.URL.Query().Get("board"))
	if err != nil {
		s.writeErr(w, err)
		return
	}
	defer rc.Close()
	h := w.Header()
	h.Set("Content-Type", "application/octet-stream")
	h.Set("Content-Length", strconv.FormatInt(fw.Size, 10))
	h.Set("X-Firmware-Version", fw.Version)
	h.Set("X-Firmware-Sha256", fw.SHA256)
	h.Set("Cache-Control", "no-store")
	w.WriteHeader(http.StatusOK)
	if _, err := io.Copy(w, rc); err != nil {
		s.log.Warn("firmware download broke off", "board", fw.Board, "err", err)
	}
}
