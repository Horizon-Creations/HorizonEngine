#pragma once
#include <string>

struct AppContext;
class AudioEngine;
namespace HE { struct AudioBusConfig; }

// ── Audio Mixer (Project Settings ▸ Audio Buses) ─────────────────────────────────────────
// One strip per bus, plus the master: a fader, mute, solo, and how many voices
// are on it right now. The bus LIST and every fader position belong to the
// project (ProjectData::audioBuses, saved into the .heproj and carried into
// the packaged build) — mute and solo do not. They are what you do while
// listening, and a game shipped with "SFX" muted because somebody was checking
// the music yesterday is a bug nobody would find.
//
// Edits reach the editor's own AudioEngine at once, so a fader moved during
// play is heard in the same frame; the file is written when the drag ends,
// not per pixel (the same split the Collision Layers page makes).
namespace AudioMixerPanel
{
	// The mixer's contents, drawn into whatever window the caller is inside —
	// the Audio Buses page of Project Settings. Not a window of its own.
	void DrawAudioMixer(AppContext& ctx);

	// Drops the mute and solo of buses `cfg` no longer has and applies the rest to the
	// engine. For whoever changes the bus list while the page is not drawn (MCP): a solo
	// that outlived its bus would keep every other bus silent. Does nothing when the mute
	// and solo state belongs to another project than `projectPath`.
	void syncListenState(AudioEngine& audio, const HE::AudioBusConfig& cfg,
	                     const std::string& projectPath);
}
