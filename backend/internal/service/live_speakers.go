package service

import (
	"fmt"
	"strconv"
	"strings"

	"github.com/michaelkleinhenz/knowpod-service/backend/internal/elevenlabs"
)

// liveSpeakers keeps the phrases of one live connection with their speakers, and writes
// them as transcript lines of the form the other transcripts have: "[m:ss] Speaker N: …".
//
// The speech service commits a phrase first and tells its speakers right after (a diarized
// event per phrase). It may later find that two speakers are the same person (a merged
// event); the transcript is then written again with one label for both. Speakers are
// numbered in the order they first speak. A connection continuing an earlier one numbers
// its speakers after the earlier ones: the speech service can't tell whether a voice is the
// same, and naming two speakers the same merges them.
type liveSpeakers struct {
	base     string // the transcript from earlier connections
	baseNext int    // the first speaker number this connection uses
	phrases  []livePhrase
	alias    map[string]string // merged speaker → the speaker it turned out to be
	nextSeg  int
}

type livePhrase struct {
	seg      int
	ms       int64 // where the phrase began, from the start of the recording
	text     string
	diarized bool
	parts    []livePart // the phrase split at speaker changes, once diarized
}

type livePart struct {
	ms      int64
	speaker string // the speech service's ID ("speaker_0"), or "" when unknown
	text    string
}

// maxSpeakerAliases bounds how far merges are followed.
const maxSpeakerAliases = 50

// start begins after the transcript of earlier connections.
func (l *liveSpeakers) start(base string) {
	l.base, l.baseNext = base, 1
	for _, label := range SpeakerLabels(base) {
		if n, err := strconv.Atoi(strings.TrimPrefix(label, "Speaker ")); err == nil && strings.HasPrefix(label, "Speaker ") && n >= l.baseNext {
			l.baseNext = n + 1
		}
	}
}

// commit adds a committed phrase; segment is the speech service's number for it (-1: none).
func (l *liveSpeakers) commit(segment int, ms int64, text string) {
	if segment < 0 {
		segment = l.nextSeg
	}
	l.nextSeg = segment + 1
	l.phrases = append(l.phrases, livePhrase{seg: segment, ms: ms, text: text})
}

// diarize splits a committed phrase at its speaker changes. It reports whether a phrase
// took the words.
func (l *liveSpeakers) diarize(segment int, words []elevenlabs.Word) bool {
	i := -1
	for j := range l.phrases {
		if !l.phrases[j].diarized && (segment < 0 || l.phrases[j].seg == segment) {
			i = j
			break
		}
	}
	if i < 0 {
		return false
	}
	p := &l.phrases[i]
	p.diarized = true
	words = smoothSpeakers(words)

	// Words without a speaker belong to the speaker before them; at the start of the phrase
	// that is the previous phrase's last speaker, or else the first one this phrase knows.
	cur := l.speakerBefore(i)
	if cur == "" {
		for _, w := range words {
			if w.SpeakerID != "" {
				cur = w.SpeakerID
				break
			}
		}
	}
	first, firstSet := 0.0, false
	var parts []livePart
	var text strings.Builder
	flush := func() {
		if n := len(parts); n > 0 {
			parts[n-1].text = strings.Join(strings.Fields(text.String()), " ")
			if parts[n-1].text == "" {
				parts = parts[:n-1]
			}
		}
		text.Reset()
	}
	for _, w := range words {
		if w.Type == "word" || w.Type == "" {
			if !firstSet {
				first, firstSet = w.Start, true
			}
			if w.SpeakerID != "" {
				cur = w.SpeakerID
			}
			if len(parts) == 0 || l.resolve(cur) != l.resolve(parts[len(parts)-1].speaker) {
				flush()
				ms := p.ms + int64(max(0, w.Start-first)*1000)
				parts = append(parts, livePart{ms: ms, speaker: cur})
			}
		}
		if len(parts) > 0 {
			text.WriteString(w.Text)
		}
	}
	flush()
	if len(parts) > 0 {
		p.parts = parts
	}
	return true
}

// merge records that speaker from is speaker to.
func (l *liveSpeakers) merge(from, to string) {
	if from == "" || to == "" || l.resolve(to) == l.resolve(from) {
		return
	}
	if l.alias == nil {
		l.alias = map[string]string{}
	}
	l.alias[l.resolve(from)] = l.resolve(to)
}

func (l *liveSpeakers) resolve(id string) string {
	for range maxSpeakerAliases {
		next, ok := l.alias[id]
		if !ok {
			break
		}
		id = next
	}
	return id
}

// speakerBefore returns the last speaker before phrase i, or "".
func (l *liveSpeakers) speakerBefore(i int) string {
	for j := i - 1; j >= 0; j-- {
		p := l.phrases[j]
		for k := len(p.parts) - 1; k >= 0; k-- {
			if p.parts[k].speaker != "" {
				return p.parts[k].speaker
			}
		}
	}
	return ""
}

// pending reports whether a committed phrase still waits for its speakers.
func (l *liveSpeakers) pending() bool {
	for _, p := range l.phrases {
		if !p.diarized {
			return true
		}
	}
	return false
}

// lastSegment returns the number of the last committed phrase, or -1.
func (l *liveSpeakers) lastSegment() int {
	if len(l.phrases) == 0 {
		return -1
	}
	return l.phrases[len(l.phrases)-1].seg
}

// render writes the transcript, and returns too how long its part up to phrase upTo is
// (the length of the earlier connections' transcript if upTo is before every phrase).
func (l *liveSpeakers) render(upTo int) (string, int) {
	var b strings.Builder
	b.WriteString(l.base)
	upToLen := b.Len()
	numbers := map[string]int{}
	label := func(id string) string {
		if id = l.resolve(id); id == "" {
			return ""
		}
		n, ok := numbers[id]
		if !ok {
			n = l.baseNext + len(numbers)
			numbers[id] = n
		}
		return fmt.Sprintf("Speaker %d", n)
	}
	line := func(ms int64, speaker, text string) {
		if b.Len() > 0 {
			b.WriteByte('\n')
		}
		b.WriteString("[" + formatOffset(ms) + "] ")
		if speaker != "" {
			b.WriteString(speaker + ": ")
		}
		b.WriteString(text)
	}
	prev := ""
	for _, p := range l.phrases {
		if len(p.parts) == 0 {
			// Not diarized (yet): the speaker before goes on.
			line(p.ms, label(prev), p.text)
		}
		for _, part := range p.parts {
			if part.speaker != "" {
				prev = part.speaker
			}
			line(part.ms, label(part.speaker), part.text)
		}
		if p.seg <= upTo {
			upToLen = b.Len()
		}
	}
	return b.String(), upToLen
}
