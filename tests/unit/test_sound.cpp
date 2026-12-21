#include "Test.h"
#include "audio/SoundEffect.h"
#include "core/Config.h"
#include "core/Util.h"

#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>

using namespace lc;

namespace {

uint32_t ReadU32(const std::vector<uint8_t>& v, size_t at) {
    uint32_t x = 0;
    std::memcpy(&x, v.data() + at, 4);
    return x;
}

// Writes a mono 16-bit PCM WAV of a 440 Hz tone.
std::wstring WriteToneWav(const wchar_t* name, uint32_t rate, double seconds) {
    const auto path = std::filesystem::temp_directory_path() / name;
    const uint32_t frames = static_cast<uint32_t>(rate * seconds);
    std::vector<int16_t> pcm(frames);
    for (uint32_t i = 0; i < frames; ++i) pcm[i] = static_cast<int16_t>(8000 * std::sin(2 * 3.14159265358979 * 440 * i / rate));
    std::ofstream f(path, std::ios::binary);
    auto u32 = [&](uint32_t x) { f.write(reinterpret_cast<const char*>(&x), 4); };
    auto u16 = [&](uint16_t x) { f.write(reinterpret_cast<const char*>(&x), 2); };
    const uint32_t data = frames * 2;
    f.write("RIFF", 4);
    u32(36 + data);
    f.write("WAVEfmt ", 8);
    u32(16);
    u16(1);  // PCM
    u16(1);
    u32(rate);
    u32(rate * 2);
    u16(2);
    u16(16);
    f.write("data", 4);
    u32(data);
    f.write(reinterpret_cast<const char*>(pcm.data()), data);
    return path.wstring();
}

}  // namespace

TEST(config_save_sound_roundtrip_and_validation) {
    Config c;
    CHECK(!c.saveSoundEnabled);  // no sound unless the user picks one
    c.saveSoundEnabled = true;
    c.saveSoundFile = L"C:\\Users\\me\\AppData\\Local\\LiteClip\\sounds\\tone.mp3";
    std::vector<std::wstring> warnings;
    Config back = ConfigFromJson(ConfigToJson(c), &warnings);
    CHECK(warnings.empty());
    CHECK(back.saveSoundEnabled);
    CHECK_EQ(back.saveSoundFile, c.saveSoundFile);

    // Off keeps the file (turning it on again needs no new choice).
    c.saveSoundEnabled = false;
    back = ConfigFromJson(ConfigToJson(c), &warnings);
    CHECK(!back.saveSoundEnabled);
    CHECK_EQ(back.saveSoundFile, c.saveSoundFile);

    // A relative path is refused; "on" without a file is off.
    json::Value v = ConfigToJson(c);
    v.set("saveSound", true);
    v.set("saveSoundFile", "tone.mp3");
    warnings.clear();
    back = ConfigFromJson(v, &warnings);
    CHECK(!back.saveSoundEnabled);
    CHECK(back.saveSoundFile.empty());
    CHECK(!warnings.empty());
}

TEST(sound_decodes_wav_to_playable_wav) {
    MfInit mf;
    const std::wstring path = WriteToneWav(L"liteclip_unit_tone.wav", 44100, 1.0);
    std::vector<uint8_t> wav;
    double seconds = 0;
    const Status st = audio::DecodeSoundToWav(path, 10.0, &wav, &seconds);
    CHECK(st.ok());
    CHECK(wav.size() > 44);
    CHECK(std::memcmp(wav.data(), "RIFF", 4) == 0);
    CHECK(std::memcmp(wav.data() + 8, "WAVEfmt ", 8) == 0);
    CHECK_EQ(ReadU32(wav, 4), static_cast<uint32_t>(wav.size() - 8));
    CHECK(std::fabs(seconds - 1.0) < 0.02);

    // Longer sounds are cut at the limit.
    CHECK(audio::DecodeSoundToWav(path, 0.25, &wav, &seconds).ok());
    CHECK(std::fabs(seconds - 0.25) < 0.02);

    audio::SoundEffect fx;
    CHECK(fx.Load(path).ok());
    CHECK(fx.Loaded());
    CHECK(std::fabs(fx.Seconds() - 1.0) < 0.02);
    fx.Unload();
    CHECK(!fx.Loaded());
    std::filesystem::remove(path);
}

TEST(sound_rejects_missing_and_non_audio_files) {
    MfInit mf;
    std::vector<uint8_t> wav;
    double seconds = 0;
    CHECK(!audio::DecodeSoundToWav(L"C:\\definitely\\missing\\tone.mp3", 10.0, &wav, &seconds).ok());
    const auto text = std::filesystem::temp_directory_path() / L"liteclip_unit_not_audio.mp3";
    { std::ofstream(text) << "this is not a sound file"; }
    const Status st = audio::DecodeSoundToWav(text.wstring(), 10.0, &wav, &seconds);
    CHECK(!st.ok());
    CHECK(!st.message.empty());
    CHECK(wav.empty());
    // A failed load keeps the previous sound.
    const std::wstring good = WriteToneWav(L"liteclip_unit_tone2.wav", 48000, 0.5);
    audio::SoundEffect fx;
    CHECK(fx.Load(good).ok());
    CHECK(!fx.Load(text.wstring()).ok());
    CHECK(fx.Loaded());
    CHECK_EQ(fx.Path(), good);
    fx.Unload();
    std::filesystem::remove(text);
    std::filesystem::remove(good);
}

// Optional: LITECLIP_TEST_SOUND=<file> also decodes a real sound file (e.g. an MP3).
TEST(sound_decodes_optional_real_file) {
    wchar_t buf[1024] = {};
    if (!GetEnvironmentVariableW(L"LITECLIP_TEST_SOUND", buf, 1024)) return;
    MfInit mf;
    std::vector<uint8_t> wav;
    double seconds = 0;
    const Status st = audio::DecodeSoundToWav(buf, 10.0, &wav, &seconds);
    CHECK(st.ok());
    CHECK(seconds > 0.05);
    std::printf("  real sound: %.3f s, %zu bytes as WAV\n", seconds, wav.size());
}
