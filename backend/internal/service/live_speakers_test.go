package service

import (
	"context"
	"io"
	"log/slog"
	"strings"
	"testing"

	"github.com/michaelkleinhenz/knowpod-service/backend/internal/domain/recording"
	"github.com/michaelkleinhenz/knowpod-service/backend/internal/elevenlabs"
	"github.com/michaelkleinhenz/knowpod-service/backend/internal/repository/memory"
)

// liveWords builds diarized words: pairs of text and speaker ID, a word every second.
func liveWords(spec ...string) []elevenlabs.Word {
	var out []elevenlabs.Word
	for i := 0; i < len(spec); i += 2 {
		if i > 0 {
			out = append(out, elevenlabs.Word{Text: " ", Type: "spacing"})
		}
		out = append(out, elevenlabs.Word{Text: spec[i], Type: "word", Start: float64(i / 2), SpeakerID: spec[i+1]})
	}
	return out
}

func TestLiveSpeakers(t *testing.T) {
	var l liveSpeakers
	l.start("")
	l.commit(0, 0, "Hi, I'm Anna. Hello Anna.")
	// Before its speakers are known, a phrase is written without a label.
	if got, _ := l.render(-1); got != "[0:00] Hi, I'm Anna. Hello Anna." || !l.pending() {
		t.Fatalf("undiarized = %q", got)
	}
	// The first word's speaker isn't known yet: it is the phrase's first known speaker.
	if !l.diarize(0, liveWords("Hi,", "", "I'm", "speaker_4", "Anna.", "speaker_4", "Hello", "speaker_7", "Anna.", "")) {
		t.Fatal("phrase not found")
	}
	l.commit(1, 5000, "Okay.")
	l.diarize(1, liveWords("Okay.", "")) // keeps the speaker before
	l.commit(2, 9000, "Next.")           // still waits for its speakers: the speaker before
	got, upTo := l.render(1)
	want := "[0:00] Speaker 1: Hi, I'm Anna.\n[0:03] Speaker 2: Hello Anna.\n[0:05] Speaker 2: Okay.\n[0:09] Speaker 2: Next."
	if got != want {
		t.Fatalf("render =\n%s\nwant\n%s", got, want)
	}
	if got[:upTo] != "[0:00] Speaker 1: Hi, I'm Anna.\n[0:03] Speaker 2: Hello Anna.\n[0:05] Speaker 2: Okay." {
		t.Fatalf("up to phrase 1 = %q", got[:upTo])
	}

	// Speaker 1 turns out to be the second voice: one label for both, numbered again.
	l.diarize(2, liveWords("Next.", "speaker_9"))
	l.merge("speaker_4", "speaker_7")
	l.merge("speaker_7", "speaker_4") // a merge back is ignored
	got, _ = l.render(2)
	want = "[0:00] Speaker 1: Hi, I'm Anna.\n[0:03] Speaker 1: Hello Anna.\n[0:05] Speaker 1: Okay.\n[0:09] Speaker 2: Next."
	if got != want || l.pending() {
		t.Fatalf("after merge =\n%s", got)
	}

	// A connection continuing a recording numbers its speakers after the earlier ones.
	var c liveSpeakers
	c.start("[0:00] Speaker 1: a\n[0:02] Speaker 3: b")
	c.commit(-1, 4000, "c")
	c.diarize(-1, liveWords("c", "speaker_0"))
	if got, upTo := c.render(-1); !strings.HasSuffix(got, "\n[0:04] Speaker 4: c") || upTo != len(c.base) {
		t.Fatalf("continued = %q, %d", got, upTo)
	}
}

func TestLiveSessionLabelsSpeakers(t *testing.T) {
	repo := memory.NewLive()
	speech := &fakeRealtime{words: []string{"hello", "there", "general", "kenobi"},
		speakers: []string{"speaker_0", "speaker_1", "speaker_1", "speaker_0"}}
	sum := &fakeSummarizer{}
	s := NewLiveService(repo, speech, sum, slog.New(slog.NewTextHandler(io.Discard, nil)))
	audio := make(chan []byte, 10)
	for range 4 {
		audio <- make([]byte, liveChunk)
	}
	close(audio)
	var committed, device []string
	err := s.Run(context.Background(), dev1, "rec-1", audio, func(ev LiveEvent) error {
		switch ev.Type {
		case "committed":
			committed = append(committed, ev.Text)
		case "lines":
			device = append(device[:*ev.Start], ev.Lines...)
		}
		return nil
	})
	if err != nil {
		t.Fatal(err)
	}
	live, _ := repo.Get(context.Background(), dev1.ID, "rec-1")
	if got := strings.Join(SpeakerLabels(live.Transcript), ","); got != "Speaker 1,Speaker 2" {
		t.Fatalf("transcript = %q", live.Transcript)
	}
	// A one-word speaker change in the middle of a phrase is smoothed out.
	if live.Transcript != "[0:00] Speaker 1: hello there\n[0:01] Speaker 2: general kenobi" {
		t.Fatalf("transcript = %q", live.Transcript)
	}
	// The device's copy, kept from the lines events, is the note's transcript.
	if strings.Join(device, "\n") != live.Transcript {
		t.Fatalf("device lines = %q", device)
	}
	// The device still gets the phrases as they are committed.
	if strings.Join(committed, "/") != "hello there/general kenobi" {
		t.Fatalf("committed = %v", committed)
	}
	// The final summary covers the labeled transcript, so the recording can take it.
	if live.SummarizedChars != len(live.Transcript) || !strings.Contains(sum.calls[len(sum.calls)-1], "Speaker 2: general") {
		t.Fatalf("summarized %d of %d, calls %q", live.SummarizedChars, len(live.Transcript), sum.calls)
	}
}

func TestLiveSummaryNamesSpeakers(t *testing.T) {
	fake := &fakeAI{answer: `{"title":"Plan","summary":"**Participants:** Anna, Speaker 2\n- Anna ships","actionItems":[],"speakers":[{"label":"Speaker 1","name":"Anna"},{"label":"Speaker 9","name":"Nobody"}]}`}
	ai, _ := newAI(t, fake)
	transcript := "[0:00] Speaker 1: I'm Anna.\n[0:02] Speaker 2: Hi."
	prev := &recording.Summary{Title: "Start", Markdown: "- Hi", Speakers: []recording.SpeakerName{{Label: "Speaker 1", Name: "Anna"}}}
	got, err := ai.LiveSummary(context.Background(), "user-1", prev, transcript, 10)
	if err != nil {
		t.Fatal(err)
	}
	if len(got.Speakers) != 1 || got.Speakers[0] != (recording.SpeakerName{Label: "Speaker 1", Name: "Anna"}) {
		t.Fatalf("speakers = %+v", got.Speakers)
	}
	msgs := fake.requests[0].Messages
	system, user := msgs[0].Content.(string), msgs[1].Content.(string)
	if !strings.Contains(system, "refer to people by their names") || !strings.Contains(system, "**Participants:**") {
		t.Fatalf("system = %s", system)
	}
	if !strings.Contains(user, `"speakers":[{"label":"Speaker 1","name":"Anna"}]`) {
		t.Fatalf("user = %s", user)
	}
}

func TestSummaryKeepsLiveSpeakerNames(t *testing.T) {
	fake := &fakeAI{answer: "unused"}
	ai, _ := newAI(t, fake)
	text := "[0:00] Speaker 1: I'm Anna.\n[0:02] Speaker 2: Hi."
	rec := &recording.Recording{ID: "r1", OwnerID: "user-1", Transcript: &recording.Transcript{Text: text},
		Live: &recording.LiveResult{Transcript: text, Summary: &recording.Summary{Title: "T", Markdown: "- Anna",
			Speakers: []recording.SpeakerName{{Label: "Speaker 1", Name: "Anna"}, {Label: "Speaker 3", Name: "Gone"}}}}}
	if err := ai.Summarize(context.Background(), rec); err != nil {
		t.Fatal(err)
	}
	if len(fake.requests) != 0 || len(rec.Summary.Speakers) != 1 || rec.Summary.Speakers[0].Name != "Anna" {
		t.Fatalf("summary = %+v, %d requests", rec.Summary, len(fake.requests))
	}
}

func TestLiveLinesUpdate(t *testing.T) {
	r := &liveRun{live: &recording.Live{Transcript: "a\nb"}}
	evs := r.linesUpdate()
	if len(evs) != 1 || *evs[0].Start != 0 || strings.Join(evs[0].Lines, ",") != "a,b" {
		t.Fatalf("first = %+v", evs)
	}
	if evs := r.linesUpdate(); evs != nil {
		t.Fatalf("unchanged = %+v", evs)
	}
	// Only the changed end is sent, in parts that fit a device's message.
	long := strings.Repeat("x", liveLinesMax/2+10)
	r.live.Transcript = "a\nB\n" + long + "\n" + long + "\n" + long
	evs = r.linesUpdate()
	if len(evs) != 3 || *evs[0].Start != 1 || len(evs[0].Lines) != 2 || *evs[1].Start != 3 || *evs[2].Start != 4 {
		t.Fatalf("parts = %d %+v", len(evs), evs[0])
	}
}
