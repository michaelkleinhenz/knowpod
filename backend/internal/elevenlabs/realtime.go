package elevenlabs

import (
	"context"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"net/http"
	"net/url"
	"strings"
	"sync"

	"github.com/coder/websocket"
)

// RealtimeModel is the streaming speech-to-text model used for live transcripts. It is the
// realtime model that tells speakers apart (diarize=true).
const RealtimeModel = "scribe_v3_live"

// RealtimeSampleRate is the sample rate of the audio sent to a realtime session: 16-bit
// little-endian mono PCM.
const RealtimeSampleRate = 16000

// RealtimeEvent is a message of a realtime session.
type RealtimeEvent struct {
	// Type is "partial" (the words of the current phrase so far; replaced by the next
	// partial or committed event), "committed" (a finished phrase, final), "diarized" (the
	// words of a committed phrase with their speakers, after it), "merged" (speaker From
	// turned out to be speaker To: earlier words of From are To's) or "error".
	Type string
	Text string
	// Segment numbers the committed phrases of a session from 0; a diarized event carries
	// the number of the phrase it belongs to. -1 when the service sent none.
	Segment int
	// Words of a diarized phrase, with SpeakerID "speaker_0", "speaker_1", … or "" where the
	// speaker isn't known.
	Words []Word
	// From and To of a merged event.
	From, To string
}

// RealtimeSession is an open streaming transcription.
type RealtimeSession interface {
	// Send transcribes more audio (16 kHz mono 16-bit PCM). commit ends the current phrase.
	Send(ctx context.Context, pcm []byte, commit bool) error
	// Recv waits for the next transcript event.
	Recv(ctx context.Context) (RealtimeEvent, error)
	Close() error
}

// realtimeSession is a RealtimeSession over the ElevenLabs WebSocket API.
type realtimeSession struct {
	conn *websocket.Conn
	mu   sync.Mutex // writes
}

// OpenRealtime starts a streaming transcription. Phrases are committed by voice activity
// detection, so a committed transcript follows every pause in speech. language is an ISO
// code, or empty to detect it.
func (c *Client) OpenRealtime(ctx context.Context, apiKey, language string) (RealtimeSession, error) {
	u, err := url.Parse(c.baseURL)
	if err != nil {
		return nil, err
	}
	switch u.Scheme {
	case "https":
		u.Scheme = "wss"
	case "http":
		u.Scheme = "ws"
	}
	u.Path = strings.TrimRight(u.Path, "/") + "/speech-to-text/realtime"
	q := url.Values{}
	q.Set("model_id", RealtimeModel)
	q.Set("audio_format", fmt.Sprintf("pcm_%d", RealtimeSampleRate))
	q.Set("commit_strategy", "vad")
	q.Set("diarize", "true")
	if language != "" {
		q.Set("language_code", language)
	}
	u.RawQuery = q.Encode()

	conn, resp, err := websocket.Dial(ctx, u.String(), &websocket.DialOptions{
		HTTPClient: c.http,
		HTTPHeader: http.Header{"xi-api-key": []string{apiKey}},
	})
	if err != nil {
		if resp != nil && resp.StatusCode == http.StatusUnauthorized {
			return nil, ErrUnauthorized
		}
		return nil, fmt.Errorf("elevenlabs realtime: %w", err)
	}
	conn.SetReadLimit(1 << 20)
	return &realtimeSession{conn: conn}, nil
}

func (s *realtimeSession) Send(ctx context.Context, pcm []byte, commit bool) error {
	msg, err := json.Marshal(map[string]any{
		"message_type":  "input_audio_chunk",
		"audio_base_64": base64.StdEncoding.EncodeToString(pcm),
		"commit":        commit,
		"sample_rate":   RealtimeSampleRate,
	})
	if err != nil {
		return err
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.conn.Write(ctx, websocket.MessageText, msg)
}

// realtimeErrors are the message types that report a failure in their "error" field.
var realtimeErrors = map[string]bool{
	"error": true, "auth_error": true, "quota_exceeded": true, "commit_throttled": true,
	"unaccepted_terms": true, "rate_limited": true, "queue_overflow": true, "resource_exhausted": true,
	"session_time_limit_exceeded": true, "input_error": true, "chunk_size_exceeded": true,
	"insufficient_audio_activity": true, "transcriber_error": true, "invalid_request": true,
}

func (s *realtimeSession) Recv(ctx context.Context) (RealtimeEvent, error) {
	for {
		_, data, err := s.conn.Read(ctx)
		if err != nil {
			return RealtimeEvent{}, err
		}
		ev, ok := parseRealtime(data)
		if ok {
			return ev, nil
		}
	}
}

// parseRealtime reads a server message; ok is false for messages without a transcript
// (session_started, warnings, …).
func parseRealtime(data []byte) (ev RealtimeEvent, ok bool) {
	var m struct {
		Type    string `json:"message_type"`
		Text    string `json:"text"`
		Error   string `json:"error"`
		Segment *int   `json:"segment_index"`
		Words   []Word `json:"words"`
		From    string `json:"from_speaker_id"`
		To      string `json:"to_speaker_id"`
	}
	if json.Unmarshal(data, &m) != nil {
		return ev, false
	}
	segment := -1
	if m.Segment != nil {
		segment = *m.Segment
	}
	switch {
	case m.Type == "partial_transcript":
		return RealtimeEvent{Type: "partial", Text: m.Text, Segment: segment}, true
	case m.Type == "committed_transcript":
		return RealtimeEvent{Type: "committed", Text: m.Text, Segment: segment}, true
	case m.Type == "diarized_transcript":
		return RealtimeEvent{Type: "diarized", Text: m.Text, Segment: segment, Words: m.Words}, true
	case m.Type == "speakers_merged":
		if m.From == "" || m.To == "" {
			return ev, false
		}
		return RealtimeEvent{Type: "merged", From: m.From, To: m.To}, true
	case realtimeErrors[m.Type]:
		msg := m.Error
		if msg == "" {
			msg = m.Type
		}
		return RealtimeEvent{Type: "error", Text: msg}, true
	}
	return ev, false
}

func (s *realtimeSession) Close() error {
	err := s.conn.Close(websocket.StatusNormalClosure, "")
	if errors.Is(err, context.Canceled) {
		return nil
	}
	return err
}
