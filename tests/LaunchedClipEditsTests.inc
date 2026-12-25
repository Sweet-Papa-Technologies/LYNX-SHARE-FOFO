// SPT fork: an edit made while a launched clip plays (the clip grid, Performance mode) must not touch what it sounds. The
// live-edit sync (RackRenderer::syncLiveEdits) looked at the Playlist's clips only: any edit cut a launched audio clip and the
// notes of a launched pattern clip, and started the Playlist clips of a track a launched clip had taken.
#include "core/ClipLauncher.h"
#include "core/Performance.h"

namespace launchededits
{
constexpr std::int64_t bar = (std::int64_t) lynx::ppq * 4;
constexpr double rate = 48000.0;

// Channel 0: a held synth note's; channel 1: an audio clip channel whose sample is a constant 0.5
inline lynx::Song song()
{
    using namespace lynx;
    auto s = Song::makeDefault();
    s.bpm = 120.0;
    s.mode = PlayMode::song;
    s.playlist.clear();
    s.playlistTracks.resize (4);
    s.channels.resize (2);
    s.channels[0].instrument = InstrumentKind::synth;
    s.channels[0].synth.release = 0.01f;
    s.channels[1].instrument = InstrumentKind::audioClip;
    s.channels[1].samplePath = "half";
    s.patterns.clear();
    auto& held = s.patterns.emplace_back();
    Note n;
    n.channel = 0;
    n.key = 60;
    n.length = 4 * bar;
    n.velocity = 0.9f;
    held.notes.push_back (n);
    held.lengthTicks = 4 * bar;
    s.patterns.emplace_back().lengthTicks = 4 * bar; // (an empty one)
    return s;
}

inline lynx::Clip clip (lynx::ClipKind kind, int source, std::uint64_t uid = 0)
{
    lynx::Clip c;
    c.kind = kind;
    if (kind == lynx::ClipKind::audio)
        c.channel = source;
    else
        c.pattern = source;
    c.length = 4 * bar;
    c.uid = uid;
    return c;
}

struct Live
{
    lynx::Song song;
    lynx::launcher::Runtime runtime;
    lynx::perf::Live perf;
    lynx::RackRenderer renderer;
    std::shared_ptr<const lynx::RackState> state;
    double tick = 0.0;

    explicit Live (lynx::Song s) : song (std::move (s))
    {
        renderer.prepare (rate, 256);
        renderer.setTransportOptions (true, false, 0);
        renderer.setPerformance (&perf);
        publish();
    }

    void publish()
    {
        lynx::RackState::Factories f;
        f.samples = [] (const std::string&) {
            auto d = std::make_shared<lynx::SampleData>();
            d->sampleRate = rate;
            d->left.assign ((std::size_t) rate * 9, 0.5f);
            d->right.assign ((std::size_t) rate * 9, 0.5f);
            return std::shared_ptr<const lynx::SampleData> (d);
        };
        if (song.clipGrid)
            f.clipLauncher = &runtime;
        auto next = lynx::RackState::build (song, state.get(), rate, f);
        state = std::move (next);
    }

    // an edit that has nothing to do with what plays
    void editElsewhere()
    {
        song.channels[0].name += "x";
        publish();
    }

    // the loudest and the quietest block's peak
    std::pair<float, float> render (int blocks)
    {
        float loudest = 0.0f, quietest = 10.0f;
        std::vector<float> l (256), r (256);
        for (int b = 0; b < blocks; ++b)
        {
            renderer.process (state.get(), true, tick, 256, l.data(), r.data());
            tick += 256.0 * lynx::ticksPerSample (song.bpm, rate);
            float peak = 0.0f;
            for (int i = 0; i < 256; ++i)
                peak = std::max ({ peak, std::abs (l[(std::size_t) i]), std::abs (r[(std::size_t) i]) });
            loudest = std::max (loudest, peak);
            quietest = std::min (quietest, peak);
        }
        return { loudest, quietest };
    }
};
} // namespace launchededits

TEST (launched_audio_clip_plays_on_through_edits)
{
    using namespace lynx;
    auto s = launchededits::song();
    launcher::ensureGrid (s).globalQuant = LaunchQuant::none;
    CHECK (launcher::setClip (s, 1, 0, launchededits::clip (ClipKind::audio, 1)) >= 0);
    launchededits::Live live (s);
    (void) live.render (4);
    live.runtime.commands.push ({ launcher::Command::Type::launch, 1, 0 });
    (void) live.render (4);
    const auto level = live.render (8).second;
    CHECK (level > 0.1f); // it plays
    for (int edit = 0; edit < 5; ++edit)
    {
        live.editElsewhere();
        const auto [loud, quiet] = live.render (6);
        CHECK (quiet > level * 0.99f && loud < level * 1.01f); // no gap, and not started a second time over itself
    }
    // its own track muted, or its slot emptied: silent
    live.song.playlistTracks[1].muted = true;
    live.publish();
    (void) live.render (3);
    CHECK (live.render (4).first < 1.0e-4f);

    launchededits::Live other (s);
    other.runtime.commands.push ({ launcher::Command::Type::launch, 1, 0 });
    (void) other.render (4);
    CHECK (other.render (4).second > 0.1f);
    launcher::clearClip (other.song, 1, 0);
    other.publish();
    (void) other.render (3);
    CHECK (other.render (4).first < 1.0e-4f);
}

TEST (launched_pattern_clip_keeps_its_notes_through_edits)
{
    using namespace lynx;
    for (const std::uint64_t uid : { std::uint64_t (0), std::uint64_t (77) }) // (a clip dragged from the Playlist keeps its id)
    {
        auto s = launchededits::song();
        launcher::ensureGrid (s).globalQuant = LaunchQuant::none;
        CHECK (launcher::setClip (s, 1, 0, launchededits::clip (ClipKind::pattern, 0, uid)) >= 0);
        launchededits::Live live (s);
        (void) live.render (4);
        live.runtime.commands.push ({ launcher::Command::Type::launch, 1, 0 });
        (void) live.render (30);
        const auto level = live.render (10).second;
        CHECK (level > 0.01f);
        live.editElsewhere();
        (void) live.render (20); // (past the note's release: 10 ms)
        CHECK (live.render (10).second > level * 0.5f);
        // its track muted: the note ends
        live.song.playlistTracks[1].muted = true;
        live.publish();
        (void) live.render (20);
        CHECK (live.render (4).first < level * 0.05f);
    }
}

TEST (edits_leave_a_taken_track_silent)
{
    using namespace lynx;
    auto s = launchededits::song();
    // the Playlist's audio clip and held pattern clip on track 0, which an empty launched pattern then takes
    s.playlist = { launchededits::clip (ClipKind::audio, 1, 11), launchededits::clip (ClipKind::pattern, 0, 12) };
    launcher::ensureGrid (s).globalQuant = LaunchQuant::none;
    CHECK (launcher::setClip (s, 0, 0, launchededits::clip (ClipKind::pattern, 1)) >= 0);
    launchededits::Live live (s);
    CHECK (live.render (20).first > 0.1f);
    live.runtime.commands.push ({ launcher::Command::Type::launch, 0, 0 });
    (void) live.render (20);
    CHECK (live.render (4).first < 1.0e-3f); // taken
    live.editElsewhere();
    CHECK (live.render (10).first < 1.0e-3f);
    // a clip added under the play head on that track waits too
    live.song.playlist.push_back (launchededits::clip (ClipKind::pattern, 0, 13));
    live.publish();
    CHECK (live.render (10).first < 1.0e-3f);
}

TEST (performance_clips_play_on_through_edits)
{
    using namespace lynx;
    for (const auto audio : { true, false })
    {
        auto s = launchededits::song();
        s.performanceMode = true;
        auto zone = launchededits::clip (audio ? ClipKind::audio : ClipKind::pattern, audio ? 1 : 0, 21);
        zone.track = 1;
        s.playlist = { zone };
        Marker start;
        start.tick = 4 * launchededits::bar;
        start.action = Marker::songStart;
        s.addMarker (start);
        auto after = launchededits::clip (ClipKind::pattern, 1, 22);
        after.start = 4 * launchededits::bar;
        s.playlist.push_back (after);
        s.playlistTracks[1].performance.triggerSync = TrackPerformance::Sync::off; // (it starts at once)
        launchededits::Live live (s);
        live.tick = 4.0 * launchededits::bar;
        (void) live.render (4);
        perf::Command press;
        press.track = 1;
        live.perf.commands.push (press);
        (void) live.render (30);
        const auto level = live.render (10).second;
        CHECK (level > 0.01f);
        live.editElsewhere();
        (void) live.render (audio ? 0 : 20);
        CHECK (live.render (10).second > level * 0.5f);
    }
}
