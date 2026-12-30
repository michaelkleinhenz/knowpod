package service

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"strings"
	"time"

	"github.com/michaelkleinhenz/knowpod-service/backend/internal/domain/recording"
	"github.com/michaelkleinhenz/knowpod-service/backend/internal/openrouter"
)

// liveSummaryPrompt is added to the summary instructions for the running summary of a live
// transcript.
const liveSummaryPrompt = `

The conversation is still being recorded, and you keep a running summary of it. You get your previous answer (if there is one) and the transcript so far; the part after the marker "--- new since your previous answer ---" is what was said since then. Reply with the updated JSON object for the whole conversation so far, written as one consistent summary:
- Rewrite the summary as a whole. When something said later changes, corrects, settles or contradicts something earlier (a decision is reversed, a number or name is corrected, an open question is answered, a task is dropped or reassigned), change the earlier part of the summary to match. Never keep an outdated statement next to its correction, and never leave two parts that disagree.
- Merge points that turned out to be about the same thing, and drop points that no longer matter. The action items must match the summary.
- Where nothing changed, keep the wording and order of your previous answer, so the reader sees only what really changed. Put new points where they belong in the structure, which is usually at the end.
- Keep the summary concise: it is read on a small screen while the conversation goes on.`

// liveSummaryWindow is the most transcript a running summary update reads. Up to it, every
// update reads the whole transcript, so the summary can be revised as a whole; past it, the
// update reads the previous summary and the end of the transcript.
const liveSummaryWindow = 60000

// liveAnswer is a summary in the JSON form the model answers in.
type liveAnswer struct {
	Title       string         `json:"title"`
	Summary     string         `json:"summary"`
	ActionItems []liveItemJSON `json:"actionItems"`
	Speakers    []liveSpeaker  `json:"speakers"`
}

type liveSpeaker struct {
	Label string `json:"label"`
	Name  string `json:"name"`
}

type liveItemJSON struct {
	Text  string `json:"text"`
	Owner string `json:"owner,omitempty"`
	Due   string `json:"due,omitempty"`
}

// LiveSummaryEvery returns how often the running summary of a live transcript is updated,
// and false when live transcripts aren't summarized as they come (not configured, or turned
// off in the settings).
func (s *AIService) LiveSummaryEvery(ctx context.Context) (time.Duration, bool) {
	st, err := s.settings.OpenRouter(ctx)
	if err != nil || !st.CanSummarize() {
		return 0, false
	}
	return st.LiveSummaryEvery()
}

// LiveSummary brings the running summary of a live transcript up to date. prev (nil at
// first) summarized transcript[:summarized]. The model reads the transcript as a whole (or
// its end, when it is long) and rewrites the summary so it stays consistent with everything
// said so far. The result has the form the summary stage stores, so it can become the
// recording's summary.
func (s *AIService) LiveSummary(ctx context.Context, ownerID string, prev *recording.Summary, transcript string, summarized int) (*recording.Summary, error) {
	st, err := s.settings.OpenRouter(ctx)
	if err != nil {
		return nil, err
	}
	if !st.CanSummarize() {
		return nil, errors.New("summarization is not configured")
	}
	th := s.themes.Resolve(ctx, ownerID, "")
	system := summarySystemPrompt(th.Instructions, "auto", s.ownerLanguage(ctx, ownerID).Summary, nil) + liveSummaryPrompt
	user := liveSummaryInput(prev, transcript, summarized)

	answer, err := s.ai.Complete(ctx, st.APIKey, openrouter.Request{
		Model: st.SummaryModel,
		JSON:  true,
		Messages: []openrouter.Message{
			{Role: "system", Content: system},
			{Role: "user", Content: user},
		},
	})
	if err != nil {
		return nil, fmt.Errorf("live summary: %w", err)
	}
	title, markdown, items := parseSummary(answer)
	return &recording.Summary{Title: title, Markdown: markdown, Model: st.SummaryModel, Language: "auto",
		ThemeID: th.ID, ThemeName: th.Name, ActionItems: items, Speakers: parseSpeakers(answer, transcript),
		CreatedAt: s.clock().UTC()}, nil
}

// liveSummaryInput is the user message of a running summary update: the previous answer and
// the transcript, with a marker where the part since the previous answer starts.
func liveSummaryInput(prev *recording.Summary, transcript string, summarized int) string {
	summarized = max(0, min(summarized, len(transcript)))
	if prev == nil {
		summarized = 0
	}
	start := 0
	if len(transcript) > liveSummaryWindow {
		start = len(transcript) - liveSummaryWindow
		for start < len(transcript) && transcript[start-1] != '\n' {
			start++ // begin at a line
		}
		start = min(start, summarized) // the new part is always sent whole
	}
	old := strings.TrimLeft(transcript[start:summarized], "\n")
	fresh := strings.TrimLeft(transcript[summarized:], "\n")

	var user strings.Builder
	if prev != nil {
		answer := liveAnswer{Title: prev.Title, Summary: prev.Markdown, ActionItems: []liveItemJSON{}, Speakers: []liveSpeaker{}}
		for _, it := range prev.ActionItems {
			answer.ActionItems = append(answer.ActionItems, liveItemJSON{Text: it.Text, Owner: it.Owner, Due: it.Due})
		}
		for _, sp := range prev.Speakers {
			answer.Speakers = append(answer.Speakers, liveSpeaker{Label: sp.Label, Name: sp.Name})
		}
		b, _ := json.Marshal(answer)
		fmt.Fprintf(&user, "Your previous answer:\n%s\n\n", b)
	}
	switch {
	case start > 0:
		user.WriteString("End of the transcript so far (the beginning is long; your previous answer covers it):\n\n")
	default:
		user.WriteString("Transcript so far:\n\n")
	}
	if old != "" {
		user.WriteString(old)
		user.WriteString("\n\n")
	}
	if prev != nil {
		user.WriteString("--- new since your previous answer ---\n\n")
	}
	user.WriteString(fresh)
	return user.String()
}

// LiveLanguage returns the owner's account language ("en", "de") for live transcripts, the
// language their transcripts are written in, or "" (detect it) when they chose none.
func (s *AIService) LiveLanguage(ctx context.Context, ownerID string) string {
	if s.Users == nil || ownerID == "" {
		return ""
	}
	u, err := s.Users.Get(ctx, ownerID)
	if err != nil {
		return ""
	}
	if _, ok := accountLanguages[u.Language]; !ok {
		return ""
	}
	return u.Language
}

// LiveTranscriptionKey returns the ElevenLabs API key live transcripts are made with, or ""
// when live transcripts aren't available: they need ElevenLabs, and the transcription stage
// must be able to run for the recording to take the live transcript.
func (s *AIService) LiveTranscriptionKey(ctx context.Context) string {
	st, err := s.settings.OpenRouter(ctx)
	if err != nil || st.ElevenLabsAPIKey == "" || !st.CanTranscribe() {
		return ""
	}
	return st.ElevenLabsAPIKey
}
