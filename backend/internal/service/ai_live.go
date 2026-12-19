package service

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"strings"

	"github.com/michaelkleinhenz/knowpod-service/backend/internal/domain/recording"
	"github.com/michaelkleinhenz/knowpod-service/backend/internal/openrouter"
)

// liveSummaryPrompt is added to the summary instructions for the running summary of a live
// transcript.
const liveSummaryPrompt = `

The conversation is still being recorded, and you keep a running summary of it. You get your previous answer (if there is one) and the part of the transcript that followed it. Reply with the updated JSON object for the whole conversation so far: keep what your previous answer says unless the new part changes it, and add what is new. Keep the summary concise: it is read on a small screen while the conversation goes on.`

// liveAnswer is a summary in the JSON form the model answers in.
type liveAnswer struct {
	Title       string         `json:"title"`
	Summary     string         `json:"summary"`
	ActionItems []liveItemJSON `json:"actionItems"`
}

type liveItemJSON struct {
	Text  string `json:"text"`
	Owner string `json:"owner,omitempty"`
	Due   string `json:"due,omitempty"`
}

// CanSummarizeLive reports whether live transcripts can be summarized as they come.
func (s *AIService) CanSummarizeLive(ctx context.Context) bool { return s.CanSummarize(ctx) }

// LiveSummary brings the running summary of a live transcript up to date: prev (nil at
// first) summarizes the transcript up to where more continues. The result has the form the
// summary stage stores, so it can become the recording's summary.
func (s *AIService) LiveSummary(ctx context.Context, ownerID string, prev *recording.Summary, more string) (*recording.Summary, error) {
	st, err := s.settings.OpenRouter(ctx)
	if err != nil {
		return nil, err
	}
	if !st.CanSummarize() {
		return nil, errors.New("summarization is not configured")
	}
	th := s.themes.Resolve(ctx, ownerID, "")
	system := summarySystemPrompt(th.Instructions, "auto", s.ownerLanguage(ctx, ownerID).Summary, nil) + liveSummaryPrompt

	var user strings.Builder
	if prev != nil {
		answer := liveAnswer{Title: prev.Title, Summary: prev.Markdown, ActionItems: []liveItemJSON{}}
		for _, it := range prev.ActionItems {
			answer.ActionItems = append(answer.ActionItems, liveItemJSON{Text: it.Text, Owner: it.Owner, Due: it.Due})
		}
		b, _ := json.Marshal(answer)
		fmt.Fprintf(&user, "Your previous answer:\n%s\n\nTranscript continued:\n\n", b)
	} else {
		user.WriteString("Transcript so far:\n\n")
	}
	user.WriteString(more)

	answer, err := s.ai.Complete(ctx, st.APIKey, openrouter.Request{
		Model: st.SummaryModel,
		JSON:  true,
		Messages: []openrouter.Message{
			{Role: "system", Content: system},
			{Role: "user", Content: user.String()},
		},
	})
	if err != nil {
		return nil, fmt.Errorf("live summary: %w", err)
	}
	title, markdown, items := parseSummary(answer)
	return &recording.Summary{Title: title, Markdown: markdown, Model: st.SummaryModel, Language: "auto",
		ThemeID: th.ID, ThemeName: th.Name, ActionItems: items, CreatedAt: s.clock().UTC()}, nil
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
