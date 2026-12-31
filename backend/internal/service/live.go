package service

import (
	"context"
	"errors"
	"fmt"
	"log/slog"
	"slices"
	"strings"
	"sync"
	"time"

	"github.com/michaelkleinhenz/knowpod-service/backend/internal/domain/device"
	"github.com/michaelkleinhenz/knowpod-service/backend/internal/domain/recording"
	"github.com/michaelkleinhenz/knowpod-service/backend/internal/elevenlabs"
	"github.com/michaelkleinhenz/knowpod-service/backend/internal/ports"
)

// Live sessions: a device streams the audio it records (16 kHz mono 16-bit PCM) and gets
// back the transcript as it is spoken and a running summary of it. When the recording is
// uploaded, it takes the live transcript and summary (see UploadService.Create).

const (
	// liveBytesPerMs is the data rate of the streamed audio.
	liveBytesPerMs = elevenlabs.RealtimeSampleRate * 2 / 1000
	// liveChunk is how much audio is sent to the speech service at once (250 ms).
	liveChunk = 250 * liveBytesPerMs
	// liveSummaryMin is how much new transcript (characters) makes a summary update
	// worthwhile; updates more often than liveSummaryEvery need only some new text.
	liveSummaryMin   = 120
	liveSummaryEvery = 15 * time.Second
	// liveFinishTimeout bounds the wait for the last phrase and the final summary after the
	// device stopped.
	liveFinishTimeout = 90 * time.Second
)

// liveDiarizeWait bounds the wait for the speakers of the last phrase after the device
// stopped; without them the phrase keeps the speaker before it.
var liveDiarizeWait = 5 * time.Second

// LiveEvent is a message to the device.
type LiveEvent struct {
	// Type is "ready" (the session runs; Summary tells whether summaries come), "partial"
	// (the current phrase so far), "committed" (a finished phrase), "lines" (the transcript
	// as the note keeps it, with speakers: Lines replace the device's lines from Start on),
	// "summary" (the running summary: Title and Markdown), "error" (Text says what failed;
	// the session ends) or "done" (after the device stopped: everything is saved).
	Type     string   `json:"type"`
	Text     string   `json:"text,omitempty"`
	Title    string   `json:"title,omitempty"`
	Markdown string   `json:"markdown,omitempty"`
	Summary  bool     `json:"summary,omitempty"`
	Start    *int     `json:"start,omitempty"`
	Lines    []string `json:"lines,omitempty"`
}

// liveLinesMax bounds the text of one "lines" event, so a device can take it whole; more
// lines go out in several events.
const liveLinesMax = 12 * 1024

// RealtimeSpeech opens streaming transcriptions.
type RealtimeSpeech interface {
	OpenRealtime(ctx context.Context, apiKey, language string) (elevenlabs.RealtimeSession, error)
}

// LiveSummarizer keeps the running summary and says which speech key and language to use.
type LiveSummarizer interface {
	LiveTranscriptionKey(ctx context.Context) string
	// LiveLanguage is the ISO 639-1 code live transcripts of the owner's recordings are
	// made in, or "" to let the speech model detect it.
	LiveLanguage(ctx context.Context, ownerID string) string
	LiveSummaryEvery(ctx context.Context) (time.Duration, bool)
	LiveSummary(ctx context.Context, ownerID string, prev *recording.Summary, transcript string, summarized int) (*recording.Summary, error)
}

// LiveService runs live sessions.
type LiveService struct {
	repo   ports.LiveRepository
	speech RealtimeSpeech
	ai     LiveSummarizer
	log    *slog.Logger
	clock  func() time.Time
}

// NewLiveService builds the service.
func NewLiveService(repo ports.LiveRepository, speech RealtimeSpeech, ai LiveSummarizer, log *slog.Logger) *LiveService {
	return &LiveService{repo: repo, speech: speech, ai: ai, log: log, clock: time.Now}
}

// ErrLiveUnavailable is returned when the server can't make live transcripts.
var ErrLiveUnavailable = errors.New("live transcripts need an ElevenLabs API key in the AI settings")

// liveRun is the state of one connection.
type liveRun struct {
	s    *LiveService
	dev  *device.Device
	send func(LiveEvent) error

	mu            sync.Mutex
	live          *recording.Live
	phraseStartMs int64 // about where the current phrase began: the audio received when the last one ended
	// speakers labels this connection's phrases; live.Transcript is rendered from it.
	speakers liveSpeakers
	// summarizedSeg is the last phrase of this connection the summary covers (-1: none);
	// SummarizedChars is kept matching it as speaker labels change the text.
	summarizedSeg int
	// baseSummarized is SummarizedChars when this connection started.
	baseSummarized int
	// sentLines are the transcript lines the device was sent on this connection.
	sentLines      []string
	summarizing    bool
	lastSummary    time.Time
	summaryEnabled bool
	summaryEvery   time.Duration // the shortest time between two summary updates
}

// Run serves one connection of a device for its recording clientID: audio delivers the
// streamed PCM and is closed when the device stops recording; a canceled ctx means the
// connection is gone (the device may come back for the same recording and continue). send
// delivers events to the device; it is called from several goroutines, one at a time.
func (s *LiveService) Run(ctx context.Context, dev *device.Device, clientID string, audio <-chan []byte, send func(LiveEvent) error) error {
	if !clientIDPattern.MatchString(clientID) {
		return invalid("recordingId must be 1-128 characters of [A-Za-z0-9._-]")
	}
	key := s.ai.LiveTranscriptionKey(ctx)
	if key == "" {
		return ErrLiveUnavailable
	}

	live, err := s.repo.Get(ctx, dev.ID, clientID)
	if errors.Is(err, ErrNotFound) {
		now := s.clock().UTC()
		live = &recording.Live{ID: newID(), OwnerID: dev.OwnerID, DeviceID: dev.ID, ClientID: clientID, CreatedAt: now, UpdatedAt: now}
		err = s.repo.Save(ctx, live)
	}
	if err != nil {
		return err
	}

	// The account's language: from the first seconds of audio, often with noise or other
	// voices around, the realtime model guessed wrong too often (and wrote another script)
	stt, err := s.speech.OpenRealtime(ctx, key, s.ai.LiveLanguage(ctx, dev.OwnerID))
	if err != nil {
		return err
	}
	defer stt.Close()

	r := &liveRun{s: s, dev: dev, live: live, phraseStartMs: live.AudioMs, summarizedSeg: -1, baseSummarized: live.SummarizedChars}
	r.speakers.start(live.Transcript)
	r.summaryEvery, r.summaryEnabled = s.ai.LiveSummaryEvery(ctx)
	var sendMu sync.Mutex
	r.send = func(ev LiveEvent) error {
		sendMu.Lock()
		defer sendMu.Unlock()
		return send(ev)
	}
	if err := r.send(LiveEvent{Type: "ready", Summary: r.summaryEnabled}); err != nil {
		return err
	}
	r.mu.Lock()
	lines := r.linesUpdate()
	r.mu.Unlock()
	r.sendAll(lines)
	if live.Summary != nil {
		r.send(LiveEvent{Type: "summary", Title: live.Summary.Title, Markdown: live.Summary.Markdown})
	}

	ctx, cancel := context.WithCancel(ctx)
	defer cancel()

	// Transcript events from the speech service.
	committed := make(chan struct{}, 16)
	diarized := make(chan struct{}, 16)
	recvErr := make(chan error, 1)
	go func() {
		for {
			ev, err := stt.Recv(ctx)
			if err != nil {
				recvErr <- err
				return
			}
			switch ev.Type {
			case "partial":
				r.partial(ev.Text)
			case "committed":
				r.commit(ctx, ev.Segment, ev.Text)
				select {
				case committed <- struct{}{}:
				default:
				}
			case "diarized":
				r.diarize(ctx, ev.Segment, ev.Words)
				select {
				case diarized <- struct{}{}:
				default:
				}
			case "merged":
				r.merge(ctx, ev.From, ev.To)
			case "error":
				recvErr <- fmt.Errorf("speech service: %s", ev.Text)
				return
			}
		}
	}()

	// Running summary.
	ticker := time.NewTicker(time.Second)
	defer ticker.Stop()
	var summaries sync.WaitGroup
	defer summaries.Wait()

	var pending []byte
	for {
		select {
		case <-ctx.Done():
			r.save(context.WithoutCancel(ctx))
			return ctx.Err()
		case err := <-recvErr:
			r.save(context.WithoutCancel(ctx))
			return err
		case <-ticker.C:
			if r.summaryDue(false) {
				summaries.Add(1)
				go func() { defer summaries.Done(); r.summarize(ctx) }()
			}
		case pcm, ok := <-audio:
			if !ok {
				// The device stopped: flush the last phrase, then the final summary.
				if err := stt.Send(ctx, pending, true); err != nil {
					return err
				}
				return r.finish(ctx, committed, diarized, recvErr, &summaries)
			}
			r.mu.Lock()
			r.live.AudioMs += int64(len(pcm)) / liveBytesPerMs
			r.mu.Unlock()
			pending = append(pending, pcm...)
			if len(pending) >= liveChunk {
				if err := stt.Send(ctx, pending, false); err != nil {
					return err
				}
				pending = pending[:0]
			}
		}
	}
}

// finish waits for the last phrase (and its speakers) after the device stopped, makes the
// final summary and saves the session.
func (r *liveRun) finish(ctx context.Context, committed, diarized <-chan struct{}, recvErr <-chan error, summaries *sync.WaitGroup) error {
	ctx, cancel := context.WithTimeout(ctx, liveFinishTimeout)
	defer cancel()
	failed := false
	select {
	case <-committed:
	case <-recvErr:
		failed = true
	case <-time.After(5 * time.Second): // nothing was being said
	case <-ctx.Done():
	}
	// The speakers of the last phrases follow their commits.
	for !failed && r.undiarized() {
		select {
		case <-diarized:
		case <-recvErr:
			failed = true
		case <-time.After(liveDiarizeWait):
			failed = true
		case <-ctx.Done():
			failed = true
		}
	}
	summaries.Wait()
	if r.summaryDue(true) {
		r.summarize(ctx)
	}
	if err := r.save(ctx); err != nil {
		return err
	}
	return r.send(LiveEvent{Type: "done"})
}

func (r *liveRun) partial(text string) {
	r.send(LiveEvent{Type: "partial", Text: text})
}

func (r *liveRun) commit(ctx context.Context, segment int, text string) {
	text = strings.Join(strings.Fields(text), " ")
	r.mu.Lock()
	start := r.phraseStartMs
	r.phraseStartMs = r.live.AudioMs
	var lines []LiveEvent
	if text != "" {
		r.speakers.commit(segment, start, text)
		r.render()
		lines = r.linesUpdate()
	}
	r.mu.Unlock()
	if text == "" {
		return
	}
	r.send(LiveEvent{Type: "committed", Text: text})
	r.sendAll(lines)
	r.save(ctx)
}

// diarize labels a committed phrase with its speakers.
func (r *liveRun) diarize(ctx context.Context, segment int, words []elevenlabs.Word) {
	r.mu.Lock()
	changed := r.speakers.diarize(segment, words)
	var lines []LiveEvent
	if changed {
		r.render()
		lines = r.linesUpdate()
	}
	r.mu.Unlock()
	if changed {
		r.sendAll(lines)
		r.save(ctx)
	}
}

// merge relabels the phrases of a speaker that turned out to be another one.
func (r *liveRun) merge(ctx context.Context, from, to string) {
	r.mu.Lock()
	r.speakers.merge(from, to)
	r.render()
	lines := r.linesUpdate()
	r.mu.Unlock()
	r.sendAll(lines)
	r.save(ctx)
}

// linesUpdate returns the "lines" events that bring the device's transcript up to date with
// live.Transcript, and records them as sent. Called with mu held.
func (r *liveRun) linesUpdate() []LiveEvent {
	var lines []string
	if r.live.Transcript != "" {
		lines = strings.Split(r.live.Transcript, "\n")
	}
	start := 0
	for start < len(lines) && start < len(r.sentLines) && lines[start] == r.sentLines[start] {
		start++
	}
	if start == len(lines) && start == len(r.sentLines) {
		return nil
	}
	r.sentLines = lines
	var evs []LiveEvent
	for i := start; i < len(lines) || len(evs) == 0; {
		j, size := i, 0
		for j < len(lines) && (j == i || size+len(lines[j]) <= liveLinesMax) {
			size += len(lines[j]) + 1
			j++
		}
		at := i
		evs = append(evs, LiveEvent{Type: "lines", Start: &at, Lines: slices.Clone(lines[i:j])})
		i = j
	}
	return evs
}

func (r *liveRun) sendAll(evs []LiveEvent) {
	for _, ev := range evs {
		r.send(ev)
	}
}

// undiarized reports whether a committed phrase still waits for its speakers.
func (r *liveRun) undiarized() bool {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.speakers.pending()
}

// render writes the transcript from the labeled phrases, and moves SummarizedChars along
// with the text. Called with mu held.
func (r *liveRun) render() {
	text, summarized := r.speakers.render(r.summarizedSeg)
	r.live.Transcript = text
	if r.summarizedSeg >= 0 {
		r.live.SummarizedChars = summarized
	} else {
		r.live.SummarizedChars = min(r.baseSummarized, len(text))
	}
}

// summaryDue reports whether a summary update should start now (and marks it started).
// final asks for the last one: any transcript not summarized yet.
func (r *liveRun) summaryDue(final bool) bool {
	r.mu.Lock()
	defer r.mu.Unlock()
	if !r.summaryEnabled || r.summarizing {
		return false
	}
	fresh := len(r.live.Transcript) - r.live.SummarizedChars
	need := liveSummaryMin
	if r.summaryEvery < liveSummaryEvery {
		need = 1
	}
	if fresh <= 0 || (!final && (fresh < need || r.s.clock().Sub(r.lastSummary) < r.summaryEvery)) {
		return false
	}
	r.summarizing = true
	return true
}

func (r *liveRun) summarize(ctx context.Context) {
	r.mu.Lock()
	prev := r.live.Summary
	transcript := r.live.Transcript
	summarized := r.live.SummarizedChars
	upTo := len(transcript)
	upToSeg := r.speakers.lastSegment()
	r.mu.Unlock()

	sum, err := r.s.ai.LiveSummary(ctx, r.dev.OwnerID, prev, transcript, summarized)

	r.mu.Lock()
	r.summarizing = false
	r.lastSummary = r.s.clock()
	if err == nil {
		r.live.Summary = sum
		if upToSeg >= 0 {
			r.summarizedSeg = upToSeg
			_, r.live.SummarizedChars = r.speakers.render(upToSeg)
		} else {
			r.live.SummarizedChars = upTo
		}
	}
	r.mu.Unlock()
	if err != nil {
		if ctx.Err() == nil {
			r.s.log.Warn("live summary failed", "device", r.dev.ID, "err", err)
		}
		return
	}
	r.send(LiveEvent{Type: "summary", Title: sum.Title, Markdown: sum.Markdown})
	r.save(ctx)
}

func (r *liveRun) save(ctx context.Context) error {
	r.mu.Lock()
	r.live.UpdatedAt = r.s.clock().UTC()
	l := *r.live
	r.mu.Unlock()
	err := r.s.repo.Save(ctx, &l)
	if err != nil && ctx.Err() == nil {
		r.s.log.Error("save live session", "device", r.dev.ID, "err", err)
	}
	return err
}

// takeLive moves the live session of a new recording into it, and returns the session's ID
// to delete once the recording is saved ("" for none). A session whose recording didn't
// stream from start to end (complete is false) is dropped: the recording is transcribed from
// its audio as usual. A summary that doesn't cover the whole transcript is left out, so the
// summary stage makes one.
func takeLive(ctx context.Context, repo ports.LiveRepository, rec *recording.Recording, complete bool, log *slog.Logger) string {
	if repo == nil {
		return ""
	}
	live, err := repo.Get(ctx, rec.DeviceID, rec.ClientID)
	if err != nil {
		if !errors.Is(err, ErrNotFound) {
			log.Warn("read live session", "recording", rec.ID, "err", err)
		}
		return ""
	}
	if complete && strings.TrimSpace(live.Transcript) != "" {
		rec.Live = &recording.LiveResult{Transcript: live.Transcript, Model: "elevenlabs/" + elevenlabs.RealtimeModel}
		if live.Summary != nil && live.SummarizedChars >= len(live.Transcript) {
			rec.Live.Summary = live.Summary
		}
	}
	return live.ID
}
