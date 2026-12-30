package service

import (
	"context"
	"io"
	"log/slog"
	"regexp"
	"strings"
	"sync"
	"testing"
	"time"

	"github.com/michaelkleinhenz/knowpod-service/backend/internal/domain/recording"
	"github.com/michaelkleinhenz/knowpod-service/backend/internal/elevenlabs"
	"github.com/michaelkleinhenz/knowpod-service/backend/internal/repository/memory"
)

// fakeRealtime transcribes every 250 ms chunk as the next word of words, and commits the
// phrase on a commit. After each commit it tells the phrase's speakers: speakers[i] is the
// speaker of words[i] ("" or none: unknown).
type fakeRealtime struct {
	words    []string
	speakers []string
	events   chan elevenlabs.RealtimeEvent
	mu       sync.Mutex
	phrase   []string
	ids      []string
	seg      int
	sent     int
	closed   bool
	lang     string
}

func (f *fakeRealtime) OpenRealtime(_ context.Context, _ string, language string) (elevenlabs.RealtimeSession, error) {
	f.lang = language
	f.events = make(chan elevenlabs.RealtimeEvent, 100)
	return f, nil
}

func (f *fakeRealtime) Send(_ context.Context, pcm []byte, commit bool) error {
	f.mu.Lock()
	defer f.mu.Unlock()
	if len(pcm) > 0 && f.sent < len(f.words) {
		f.phrase = append(f.phrase, f.words[f.sent])
		id := ""
		if f.sent < len(f.speakers) {
			id = f.speakers[f.sent]
		}
		f.ids = append(f.ids, id)
		f.sent++
		f.events <- elevenlabs.RealtimeEvent{Type: "partial", Text: strings.Join(f.phrase, " ")}
	}
	if commit || len(f.phrase) == 2 {
		text := strings.Join(f.phrase, " ")
		f.events <- elevenlabs.RealtimeEvent{Type: "committed", Text: text, Segment: f.seg}
		if len(f.phrase) > 0 {
			var words []elevenlabs.Word
			for i, w := range f.phrase {
				if i > 0 {
					words = append(words, elevenlabs.Word{Text: " ", Type: "spacing", SpeakerID: f.ids[i]})
				}
				words = append(words, elevenlabs.Word{Text: w, Type: "word", Start: float64(i) * 0.25, SpeakerID: f.ids[i]})
			}
			f.events <- elevenlabs.RealtimeEvent{Type: "diarized", Text: text, Segment: f.seg, Words: words}
			f.seg++
		}
		f.phrase, f.ids = nil, nil
	}
	return nil
}

func (f *fakeRealtime) Recv(ctx context.Context) (elevenlabs.RealtimeEvent, error) {
	select {
	case ev := <-f.events:
		return ev, nil
	case <-ctx.Done():
		return elevenlabs.RealtimeEvent{}, ctx.Err()
	}
}

func (f *fakeRealtime) Close() error { f.closed = true; return nil }

// fakeSummarizer summarizes by counting the words it was given.
type fakeSummarizer struct {
	mu    sync.Mutex
	calls []string
	every time.Duration
	never bool
}

func (f *fakeSummarizer) LiveTranscriptionKey(context.Context) string { return "xi-key" }
func (f *fakeSummarizer) LiveLanguage(_ context.Context, ownerID string) string {
	if ownerID == dev1.OwnerID {
		return "de"
	}
	return ""
}
func (f *fakeSummarizer) LiveSummaryEvery(context.Context) (time.Duration, bool) {
	if f.never {
		return 0, false
	}
	if f.every == 0 {
		return 15 * time.Second, true
	}
	return f.every, true
}
func (f *fakeSummarizer) LiveSummary(_ context.Context, _ string, prev *recording.Summary, transcript string, summarized int) (*recording.Summary, error) {
	more := strings.TrimLeft(transcript[summarized:], "\n")
	f.mu.Lock()
	defer f.mu.Unlock()
	f.calls = append(f.calls, more)
	md := more
	if prev != nil {
		md = prev.Markdown + " | " + more
	}
	return &recording.Summary{Title: "Live", Markdown: md, Model: "m"}, nil
}

func TestLiveSessionTranscribesAndSummarizes(t *testing.T) {
	repo := memory.NewLive()
	speech := &fakeRealtime{words: []string{"hello", "there", "general", "kenobi"}}
	sum := &fakeSummarizer{}
	s := NewLiveService(repo, speech, sum, slog.New(slog.NewTextHandler(io.Discard, nil)))

	audio := make(chan []byte, 10)
	for range 4 {
		audio <- make([]byte, liveChunk) // 250 ms each
	}
	close(audio)

	var mu sync.Mutex
	var events []LiveEvent
	err := s.Run(context.Background(), dev1, "rec-1", audio, func(ev LiveEvent) error {
		mu.Lock()
		events = append(events, ev)
		mu.Unlock()
		return nil
	})
	if err != nil {
		t.Fatal(err)
	}

	var committed []string
	var last LiveEvent
	for _, ev := range events {
		if ev.Type == "committed" {
			committed = append(committed, ev.Text)
		}
		last = ev
	}
	if events[0].Type != "ready" || !events[0].Summary {
		t.Fatalf("first event = %+v", events[0])
	}
	if strings.Join(committed, "/") != "hello there/general kenobi" {
		t.Fatalf("committed = %v", committed)
	}
	if last.Type != "done" {
		t.Fatalf("last event = %+v", last)
	}
	if speech.lang != "de" {
		t.Fatalf("realtime language = %q, want the account's", speech.lang)
	}

	live, err := repo.Get(context.Background(), dev1.ID, "rec-1")
	if err != nil {
		t.Fatal(err)
	}
	if !regexp.MustCompile(`^\[0:00\] hello there\n\[0:0[01]\] general kenobi$`).MatchString(live.Transcript) || live.AudioMs != 1000 {
		t.Fatalf("live = %q, %d ms", live.Transcript, live.AudioMs)
	}
	// The final summary covers everything, though the phrases were too short for an update
	// while recording.
	if live.Summary == nil || live.SummarizedChars != len(live.Transcript) || len(sum.calls) != 1 {
		t.Fatalf("summary = %+v, chars %d, calls %v", live.Summary, live.SummarizedChars, sum.calls)
	}
}

func TestLiveSummaryTurnedOff(t *testing.T) {
	repo := memory.NewLive()
	speech := &fakeRealtime{words: []string{"hello", "there"}}
	sum := &fakeSummarizer{never: true}
	s := NewLiveService(repo, speech, sum, slog.New(slog.NewTextHandler(io.Discard, nil)))
	audio := make(chan []byte, 2)
	audio <- make([]byte, liveChunk)
	audio <- make([]byte, liveChunk)
	close(audio)
	var first *LiveEvent
	err := s.Run(context.Background(), dev1, "rec-1", audio, func(ev LiveEvent) error {
		if first == nil {
			first = &ev
		}
		return nil
	})
	if err != nil {
		t.Fatal(err)
	}
	live, _ := repo.Get(context.Background(), dev1.ID, "rec-1")
	if first.Type != "ready" || first.Summary || live.Summary != nil || len(sum.calls) != 0 || live.Transcript == "" {
		t.Fatalf("first %+v, live %+v, calls %v", first, live, sum.calls)
	}
}

func TestLiveUnavailableWithoutKey(t *testing.T) {
	ai, _ := newAI(t, &fakeAI{})
	s := NewLiveService(memory.NewLive(), &fakeRealtime{}, ai, slog.New(slog.NewTextHandler(io.Discard, nil)))
	err := s.Run(context.Background(), dev1, "rec-1", make(chan []byte), func(LiveEvent) error { return nil })
	if err != ErrLiveUnavailable {
		t.Fatalf("err = %v", err)
	}
}

func TestUploadTakesLiveTranscriptAndSummary(t *testing.T) {
	ctx := context.Background()
	for _, complete := range []bool{true, false} {
		uploads, recs, _ := newUploads(t)
		repo := memory.NewLive()
		uploads.Live = repo
		live := &recording.Live{ID: "l1", OwnerID: dev1.OwnerID, DeviceID: dev1.ID, ClientID: "rec-1",
			Transcript: "[0:00] Hello.", SummarizedChars: len("[0:00] Hello."),
			Summary: &recording.Summary{Title: "Greeting", Markdown: "- Hello", Model: "m"}, UpdatedAt: time.Now()}
		_ = repo.Save(ctx, live)

		wav := testWAV()
		up, _, err := uploads.Create(ctx, dev1, CreateUploadInput{RecordingID: "rec-1", Size: int64(len(wav)), SHA256: sum(wav), LiveComplete: complete})
		if err != nil {
			t.Fatal(err)
		}
		rec, _ := recs.Get(ctx, up.Recording.ID)
		if _, err := repo.Get(ctx, dev1.ID, "rec-1"); err != ErrNotFound {
			t.Fatalf("complete=%v: live session kept: %v", complete, err)
		}
		if !complete {
			if rec.Live != nil {
				t.Fatalf("an incomplete live session was taken: %+v", rec.Live)
			}
			continue
		}
		if rec.Live == nil || rec.Live.Transcript != "[0:00] Hello." || rec.Live.Summary == nil {
			t.Fatalf("live = %+v", rec.Live)
		}

		// The AI stages take them without asking the model.
		fake := &fakeAI{answer: "unused"}
		ai, _ := newAI(t, fake)
		if err := ai.Transcribe(ctx, rec); err != nil {
			t.Fatal(err)
		}
		if err := ai.Summarize(ctx, rec); err != nil {
			t.Fatal(err)
		}
		if len(fake.requests) != 0 {
			t.Fatalf("model was asked %d times", len(fake.requests))
		}
		if rec.Transcript.Text != "[0:00] Hello." || rec.Summary.Title != "Greeting" || rec.Live != nil {
			t.Fatalf("transcript %+v, summary %+v, live %+v", rec.Transcript, rec.Summary, rec.Live)
		}
	}
}

func TestLiveSummaryPrompt(t *testing.T) {
	fake := &fakeAI{answer: `{"title":"Plan","summary":"- Ship it","actionItems":[{"text":"Ship the release"}]}`}
	ai, _ := newAI(t, fake)
	prev := &recording.Summary{Title: "Start", Markdown: "- Hello", ActionItems: []recording.ActionItem{{Text: "Say hi"}}}
	transcript := "[0:00] Hello, we ship on Friday.\n[0:10] No wait, Monday."
	got, err := ai.LiveSummary(context.Background(), "user-1", prev, transcript, len("[0:00] Hello, we ship on Friday."))
	if err != nil {
		t.Fatal(err)
	}
	if got.Title != "Plan" || got.Markdown != "- Ship it" || len(got.ActionItems) != 1 {
		t.Fatalf("summary = %+v", got)
	}
	msgs := fake.requests[0].Messages
	system, user := msgs[0].Content.(string), msgs[1].Content.(string)
	if !strings.Contains(system, "running summary") || !strings.Contains(system, "Rewrite the summary as a whole") {
		t.Fatalf("system = %s", system)
	}
	// The whole transcript is sent, with the new part after the marker, so earlier parts
	// of the summary can be revised.
	want := "Transcript so far:\n\n[0:00] Hello, we ship on Friday.\n\n--- new since your previous answer ---\n\n[0:10] No wait, Monday."
	if !strings.Contains(user, `"title":"Start"`) || !strings.Contains(user, "Say hi") || !strings.HasSuffix(user, want) {
		t.Fatalf("user = %q", user)
	}
}

func TestLiveSummaryInputLongTranscript(t *testing.T) {
	line := strings.Repeat("x", 99) + "\n"
	old := strings.Repeat(line, liveSummaryWindow/100+50)
	transcript := old + "[9:00] The new part."
	prev := &recording.Summary{Title: "T", Markdown: "- a"}
	user := liveSummaryInput(prev, transcript, len(old))
	if !strings.Contains(user, "End of the transcript so far") || !strings.HasSuffix(user, "--- new since your previous answer ---\n\n[9:00] The new part.") {
		t.Fatalf("user = %.200q...", user)
	}
	if len(user) > liveSummaryWindow+1000 {
		t.Fatalf("user message is %d bytes", len(user))
	}
	// A new part longer than the window is still sent whole.
	user = liveSummaryInput(prev, transcript, 10)
	if !strings.Contains(user, "[9:00] The new part.") || len(user) < len(transcript)-100 {
		t.Fatalf("new part cut: %d of %d", len(user), len(transcript))
	}
	// First update: no marker.
	if user = liveSummaryInput(nil, "[0:00] Hi.", 0); strings.Contains(user, "---") || !strings.HasSuffix(user, "[0:00] Hi.") {
		t.Fatalf("first = %q", user)
	}
}
