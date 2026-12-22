#pragma once
// The audio of a run: the mixer, the sound kit's sequencer and the clock that drives both (DESIGN.txt section 5). The
// native services (src/system) own one and call `advance` with the EE's virtual time at every point the game's audio
// calls reach (the sound kit's wrappers, PS2RNA's once-a-frame ExecServer), so the sequences and the output follow the
// virtual clock whatever the host does.

#include "audio/mixer.h"
#include "audio/sound_kit.h"

namespace p3fes::audio {

class AudioSystem {
public:
    AudioSystem() : kit(mixer) { mixer.set_virtual(true); }
    Mixer mixer;
    SoundKit kit;

    // The sequencer first, so that every event up to `ee_cycles` is posted; then, in virtual mode, the mixer renders up
    // to it. In play the audio thread renders on its own, never past the time published here (Mixer::go_live).
    void advance(u64 ee_cycles) {
        const u64 samples = Mixer::samples_at(ee_cycles);
        kit.advance(samples);
        if (mixer.virtual_mode()) mixer.advance_to(samples);
        else mixer.publish(samples);
    }
};

} // namespace p3fes::audio
