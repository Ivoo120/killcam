// Killcam.exe --selftest <folder>: checks everything that can be checked without a game or a real graphics card.
namespace {

int selfTest(const std::wstring& out) {
    int bad = 0;
    auto expect = [&](bool ok, const char* what) {
        logLine("%s %s", ok ? "pass" : "FAIL", what);
        if (!ok) bad++;
    };

    {   // sound goes where its time says, silence stays silent, old sound is forgotten
        AudioBuffer b;
        b.resize(2);
        auto ms = [](int64_t m) { return m * 10000; };
        std::vector<int16_t> one(480 * 2, 1), two(480 * 2, 2);
        b.write(ms(10000), one.data(), 480);
        b.write(ms(10013), two.data(), 480);              // 3 ms of noise: glued
        b.write(ms(10200), two.data(), 480);              // a real gap
        auto c = b.copy(ms(10000), 48000 * 22 / 100);
        expect(c[0] == 1 && c[479 * 2] == 1 && c[480 * 2] == 2 && c[959 * 2] == 2, "audio: noisy timestamps are glued");
        expect(c[960 * 2] == 0 && c[9599 * 2] == 0 && c[9600 * 2] == 2, "audio: a gap becomes silence");
        for (int i = 0; i < 300; i++) b.write(ms(11000 + i * 10), one.data(), 480);
        c = b.copy(ms(10000), 4800);
        expect(std::all_of(c.begin(), c.end(), [](int16_t v) { return v == 0; }), "audio: what left the buffer reads as silence");
        c = b.copy(ms(13500), 48000);
        expect(c[0] == 1 && c[23999 * 2] == 1 && c[24000 * 2] == 0, "audio: nothing is invented past the end");
    }
    {
        expect(safeFileName(L"Tom Clancy's Rainbow Six\x00AE: Siege?") == L"Tom Clancy's Rainbow Six Siege", "names: forbidden characters are removed");
        expect(safeFileName(L"...") == L"Juego", "names: never empty");
        SYSTEMTIME t{};
        expect(clipTitle(L"FiveM", L"FiveM 2026-12-08 22.05.11 (recorte)", &t) == L"Clip de las 22:05 (recorte)" && t.wDay == 8 && t.wHour == 22, "titles: from the file name");
        expect(clipTitle(L"FiveM", L"FiveM es lo mejor del mundo entero", &t) == L"FiveM es lo mejor del mundo entero", "titles: names given by hand stay as they are");
        expect(programName(L"C:\\x\\FiveM_b3258_GTAProcess.exe") == L"FiveM" && exeKey(L"FiveM_b3258_GTAProcess.exe") == exeKey(L"FiveM_GTAProcess.exe"), "names: FiveM with any build number");
        expect(exeKey(L"D:\\DiscordPTB.exe") == L"discord.exe", "names: every Discord is Discord");
    }
    expect(testConversion(), "colour conversion on the graphics device");

    // Real time, with the real buffers: a picture that flashes and a beep at the same instants.
    for (int fps : {60, 120}) {
        std::vector<TrackPtr> tracks;
        for (const wchar_t* n : {L"Juego", L"Discord", L"Micrófono", L"Silenciado"}) {
            tracks.push_back(std::make_shared<Track>());
            tracks.back()->name = n;
            tracks.back()->buf.resize(12);
        }
        tracks[3]->gain = 0;
        std::atomic<bool> halt{false};
        std::thread snd([&] {
            int64_t at = now100();
            std::vector<int16_t> g(480 * 2), v(480 * 2);
            while (!halt) {
                bool talk = false;
                for (int i = 0; i < 480; i++) {
                    int64_t t = at + (int64_t)i * kSecond / 48000;
                    double s = t % (3600 * kSecond) / 1e7;
                    bool on = t % kSecond < kSecond / 10, half = t % kSecond >= kSecond / 2 && t % kSecond < kSecond * 6 / 10;
                    g[i * 2] = g[i * 2 + 1] = on ? (int16_t)(12000 * std::sin(6.2831853 * 1000 * s)) : 0;
                    v[i * 2] = v[i * 2 + 1] = half ? (int16_t)(12000 * std::sin(6.2831853 * 400 * s)) : 0;
                    talk = talk || half;
                }
                tracks[0]->buf.write(at, g.data(), 480);
                if (talk) tracks[1]->buf.write(at, v.data(), 480);  // like Discord: no packets at all while nobody speaks
                at += 480 * kSecond / 48000;
                int64_t left = at - now100();
                if (left > 0) Sleep((DWORD)(left / 10000) + 1);
            }
        });
        std::thread pic([&] { testPicture(gVideo, fps, 12, 7 * kSecond, &halt); });
        Sleep(9000);
        int64_t to = now100();
        Sleep(350);
        Clip c = copyClip(gVideo, tracks, to - 5 * kSecond, to);
        halt = true;
        pic.join();
        snd.join();
        double len = c.video.empty() ? 0 : (c.video.back().time - c.video.front().time) / 1e7;
        logLine("copied %.2f s, %d packets", len, (int)c.video.size());
        expect(len >= 4.9 && len <= 5.6, "buffer: gives back the seconds asked for");
        expect(!c.video.empty() && c.video.front().key, "buffer: a clip starts on a key frame");
        std::wstring p = out + L"\\prueba ñandú " + std::to_wstring(fps) + L".mp4";
        std::string e = writeClip(p, c);
        expect(e.empty(), ("file written " + e).c_str());
        MediaInfo m = readInfo(p);
        expect(m.ok && std::abs(m.fps - fps) < .5 && std::abs(m.duration - len) < .1, "reading: length and frame rate");
        expect(m.audio.size() == 3 && m.audio[0].name == "Juego" && m.audio[2].name == "Micrófono", "reading: the mixed track and the muted one are left out");
        bool close = !m.keys.empty() && m.keys[0] < .001;
        for (size_t k = 1; k < m.keys.size(); k++) close = close && m.keys[k] - m.keys[k - 1] < .52;  // the test encoder adds some of its own
        expect(close && m.keys.size() >= 9, "reading: a cut can begin at least every half second");
        std::atomic<bool> never{false};
        expect(!m.audio.empty() && decodeTrack(p, m.audio[0].stream, never).size() / 2 > 48000 * 4, "reading: sound");
        expect(grabPicture(p, 2, 160, 90).bgra.size() == 160 * 90, "reading: thumbnail");
        std::wstring q = out + L"\\recorte " + std::to_wstring(fps) + L".mp4";
        std::string ce = m.keys.size() > 2 ? cutClip(p, q, m.keys[2], m.keys[2] + 3) : "sin cuadros";
        MediaInfo cut = readInfo(q);
        expect(ce.empty() && cut.ok && std::abs(cut.duration - 3) < .03 && cut.audio.size() == 3, ("cut without compressing again " + ce).c_str());
        c.sounds.clear();
        expect(writeClip(out + L"\\mudo.mp4", c).empty(), "file without any audio");
    }
    expect(!writeClip(out + L"\\no\\existe.mp4", Clip()).empty(), "an empty buffer is reported, not saved");
    logLine("self test: %d problems", bad);
    return bad;
}

}  // namespace
