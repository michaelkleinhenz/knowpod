package http

import (
	"context"
	"encoding/json"
	"errors"
	"net/http"
	"time"

	"github.com/coder/websocket"

	"github.com/michaelkleinhenz/knowpod-service/backend/internal/service"
)

// liveMaxMessage bounds one audio message from the device (2 s of 16 kHz PCM).
const liveMaxMessage = 64 << 10

// liveWriteTimeout bounds sending one event to the device.
const liveWriteTimeout = 10 * time.Second

// handleLive is the device's live session for one of its recordings (GET
// /live?recordingId=…, a WebSocket). The device sends the audio it records as binary
// messages of 16 kHz mono 16-bit little-endian PCM, and the text message {"type":"stop"}
// when the recording ends. The server answers with JSON text messages (service.LiveEvent):
// "ready", "partial" and "committed" transcript, "summary", "error" and finally "done",
// after which it closes the connection.
func (s *Server) handleLive(w http.ResponseWriter, r *http.Request) {
	if s.live == nil || s.ai == nil || s.ai.LiveTranscriptionKey(r.Context()) == "" {
		writeCode(w, http.StatusServiceUnavailable, "live_unavailable", service.ErrLiveUnavailable.Error())
		return
	}
	dev := deviceFrom(r.Context())
	clientID := r.URL.Query().Get("recordingId")

	conn, err := websocket.Accept(w, r, &websocket.AcceptOptions{InsecureSkipVerify: true}) // devices send no Origin
	if err != nil {
		return
	}
	defer conn.CloseNow()
	conn.SetReadLimit(liveMaxMessage)

	ctx, cancel := context.WithCancel(context.WithoutCancel(r.Context()))
	defer cancel()

	// Audio from the device; closed on "stop". A dropped connection cancels the session.
	audio := make(chan []byte, 64)
	go func() {
		defer cancel()
		for {
			typ, data, err := conn.Read(ctx)
			if err != nil {
				return
			}
			if typ == websocket.MessageBinary {
				select {
				case audio <- data:
				case <-ctx.Done():
					return
				}
				continue
			}
			var msg struct {
				Type string `json:"type"`
			}
			if json.Unmarshal(data, &msg) == nil && msg.Type == "stop" {
				close(audio)
				// Keep reading so a dropped connection is noticed, but ignore more audio.
				for {
					if _, _, err := conn.Read(ctx); err != nil {
						return
					}
				}
			}
		}
	}()

	send := func(ev service.LiveEvent) error {
		b, err := json.Marshal(ev)
		if err != nil {
			return err
		}
		wctx, wcancel := context.WithTimeout(ctx, liveWriteTimeout)
		defer wcancel()
		return conn.Write(wctx, websocket.MessageText, b)
	}

	err = s.live.Run(ctx, dev, clientID, audio, send)
	switch {
	case err == nil:
		conn.Close(websocket.StatusNormalClosure, "")
	case errors.Is(err, context.Canceled):
		// The device went away.
	default:
		s.log.Warn("live session ended", "device", dev.ID, "err", err)
		send(service.LiveEvent{Type: "error", Text: err.Error()})
		conn.Close(websocket.StatusInternalError, "")
	}
}
