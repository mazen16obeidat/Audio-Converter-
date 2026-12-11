#include <iostream>
#include <fstream>
#include <sstream>
#include <iomanip>
#include <vector>
#include <string>
#include <cstring>
#include <algorithm>
#include <stdexcept>
#include <cstdint>
#include <filesystem>
#include <cstdlib>

#include <FL/Fl.H>
#include <FL/Fl_Double_Window.H>
#include <FL/Fl_Input.H>
#include <FL/Fl_Button.H>
#include <FL/Fl_Return_Button.H>
#include <FL/Fl_Choice.H>
#include <FL/Fl_Check_Button.H>
#include <FL/Fl_Box.H>
#include <FL/Fl_Progress.H>
#include <FL/Fl_Native_File_Chooser.H>
#include <FL/fl_ask.H>
#include <FL/fl_draw.H>

#define DR_WAV_IMPLEMENTATION
#include "dr_wav.h"
#define DR_FLAC_IMPLEMENTATION
#include "dr_flac.h"
#define MINIMP3_IMPLEMENTATION
#include "minimp3.h"
#include <lame/lame.h>
#include <FLAC/stream_encoder.h>

namespace fs = std::filesystem;

// ============================================================================
// Data Structures & Helpers
// ============================================================================

enum class Format { WAV, FLAC, MP3, Unknown };

struct AudioData {
    unsigned int sampleRate  = 0;
    unsigned int channels    = 0;
    uint64_t     totalFrames = 0;
    std::vector<int16_t> samples;
};

struct AudioInfo {
    Format       format      = Format::Unknown;
    unsigned int sampleRate  = 0;
    unsigned int channels    = 0;
    double       durationSec = 0.0;
    uintmax_t    fileSize    = 0;
    bool         valid       = false;
};

// UI Palette
constexpr Fl_Color COL_BG          = 0xF4F6F900;
constexpr Fl_Color COL_CARD        = 0xFFFFFF00;
constexpr Fl_Color COL_DROP_HOVER  = 0xE8F1FF00;
constexpr Fl_Color COL_BORDER      = 0xCBD5E100;
constexpr Fl_Color COL_ACCENT      = 0x2563EB00;
constexpr Fl_Color COL_TEXT_DARK   = 0x1E293B00;
constexpr Fl_Color COL_TEXT_MUTED  = 0x64748B00;
constexpr Fl_Color COL_SUCCESS     = 0x15803D00;
constexpr Fl_Color COL_ERROR       = 0xB91C1C00;

// Forward declarations for UI updates
void updateProgress(float pct, const std::string& msg, Fl_Color color = COL_TEXT_DARK);

std::string formatExtension(Format fmt) {
    switch (fmt) {
        case Format::MP3:  return "mp3";
        case Format::WAV:  return "wav";
        case Format::FLAC: return "flac";
        default:           return "wav";
    }
}

std::string formatName(Format fmt) {
    switch (fmt) {
        case Format::MP3:  return "MP3";
        case Format::WAV:  return "WAV";
        case Format::FLAC: return "FLAC";
        default:           return "Unknown";
    }
}

Format extensionToFormat(const fs::path& p) {
    std::string ext = p.extension().string();
    if (!ext.empty() && ext[0] == '.') ext.erase(0, 1);
    std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
    if (ext == "wav")  return Format::WAV;
    if (ext == "flac") return Format::FLAC;
    if (ext == "mp3")  return Format::MP3;
    return Format::Unknown;
}

std::string formatDuration(double seconds) {
    if (seconds <= 0.0) return "--:--";
    int total = static_cast<int>(seconds + 0.5);
    int mins = total / 60;
    int secs = total % 60;
    std::ostringstream oss;
    oss << std::setfill('0') << std::setw(2) << mins << ":"
        << std::setfill('0') << std::setw(2) << secs;
    return oss.str();
}

std::string formatBytes(uintmax_t bytes) {
    const char* units[] = {"B", "KB", "MB", "GB"};
    int idx = 0;
    double val = static_cast<double>(bytes);
    while (val >= 1024.0 && idx < 3) {
        val /= 1024.0;
        ++idx;
    }
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(idx == 0 ? 0 : 1) << val << " " << units[idx];
    return oss.str();
}

// Decode drag-and-drop file:// URIs and %XX hex escapes across OSes
std::string cleanDroppedPath(const char* raw) {
    if (!raw) return "";
    std::string s(raw);
    auto nl = s.find_first_of("\r\n");
    if (nl != std::string::npos) s = s.substr(0, nl);

    if (s.rfind("file://", 0) == 0) {
        s = s.substr(7);
#ifdef _WIN32
        if (s.size() > 2 && s[0] == '/' && std::isalpha(static_cast<unsigned char>(s[1])) && s[2] == ':') {
            s.erase(0, 1);
        }
#endif
    }

    std::string decoded;
    decoded.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()) {
            std::string hex = s.substr(i + 1, 2);
            char* endPtr = nullptr;
            long val = std::strtol(hex.c_str(), &endPtr, 16);
            if (endPtr == hex.c_str() + 2) {
                decoded.push_back(static_cast<char>(val));
                i += 2;
                continue;
            }
        }
        decoded.push_back(s[i]);
    }
    return decoded;
}

// ============================================================================
// Fast Header Inspection & Audio Codecs
// ============================================================================

std::vector<uint8_t> readFile(const fs::path& path, size_t maxBytes = 0) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) throw std::runtime_error("Cannot open file: " + path.string());
    auto sz = static_cast<size_t>(in.tellg());
    if (maxBytes > 0 && sz > maxBytes) sz = maxBytes;
    in.seekg(0, std::ios::beg);
    std::vector<uint8_t> data(sz);
    in.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(sz));
    return data;
}

AudioInfo inspectAudioFile(const fs::path& path) {
    AudioInfo info;
    std::error_code ec;
    if (!fs::exists(path, ec) || fs::is_directory(path, ec)) return info;

    info.fileSize = fs::file_size(path, ec);
    info.format = extensionToFormat(path);
    if (info.format == Format::Unknown) return info;

    try {
        if (info.format == Format::WAV) {
            auto header = readFile(path, 65536);
            drwav w;
            if (drwav_init_memory(&w, header.data(), header.size(), nullptr)) {
                info.sampleRate = w.sampleRate;
                info.channels = w.channels;
                if (w.sampleRate > 0)
                    info.durationSec = static_cast<double>(w.totalPCMFrameCount) / w.sampleRate;
                info.valid = true;
                drwav_uninit(&w);
            }
        } else if (info.format == Format::FLAC) {
            auto header = readFile(path, 65536);
            drflac* p = drflac_open_memory(header.data(), header.size(), nullptr);
            if (p) {
                info.sampleRate = p->sampleRate;
                info.channels = p->channels;
                if (p->sampleRate > 0)
                    info.durationSec = static_cast<double>(p->totalPCMFrameCount) / p->sampleRate;
                info.valid = true;
                drflac_close(p);
            }
        } else if (info.format == Format::MP3) {
            auto header = readFile(path, 131072);
            mp3dec_t mp3d;
            mp3dec_init(&mp3d);
            mp3dec_frame_info_t finfo{};
            std::vector<int16_t> buf(MINIMP3_MAX_SAMPLES_PER_FRAME * 2);
            int n = mp3dec_decode_frame(&mp3d, header.data(), static_cast<int>(header.size()), buf.data(), &finfo);
            if (n > 0 && finfo.hz > 0) {
                info.sampleRate = finfo.hz;
                info.channels = finfo.channels;
                if (finfo.bitrate_kbps > 0) {
                    info.durationSec = (static_cast<double>(info.fileSize) * 8.0) / (finfo.bitrate_kbps * 1000.0);
                }
                info.valid = true;
            }
        }
    } catch (...) {
        info.valid = false;
    }
    return info;
}

AudioData decodeMP3(const fs::path& path) {
    auto data = readFile(path);
    mp3dec_t mp3d;
    mp3dec_init(&mp3d);
    AudioData out;
    mp3dec_frame_info_t info{};
    std::vector<int16_t> buf(MINIMP3_MAX_SAMPLES_PER_FRAME * 2);
    size_t off = 0;
    size_t frameCount = 0;

    while (off < data.size()) {
        int n = mp3dec_decode_frame(&mp3d, data.data() + off,
                                   static_cast<int>(data.size() - off),
                                   buf.data(), &info);
        if (n < 0 || info.frame_bytes <= 0) break;
        off += static_cast<size_t>(info.frame_bytes);
        if (n > 0) {
            if (out.sampleRate == 0) {
                out.sampleRate = info.hz;
                out.channels = info.channels;
            }
            out.samples.insert(out.samples.end(), buf.begin(), buf.begin() + n * info.channels);
        }
        if (++frameCount % 250 == 0 && !data.empty()) {
            float pct = 5.0f + 40.0f * (static_cast<float>(off) / data.size());
            updateProgress(pct, "Decoding MP3...");
        }
    }
    if (out.channels == 0 || out.samples.empty())
        throw std::runtime_error("Failed to decode MP3 audio stream.");
    out.totalFrames = out.samples.size() / out.channels;
    return out;
}

AudioData decodeFLAC(const fs::path& path) {
    updateProgress(15.0f, "Decoding FLAC...");
    auto data = readFile(path);
    drflac* p = drflac_open_memory(data.data(), data.size(), nullptr);
    if (!p) throw std::runtime_error("Invalid or corrupted FLAC file.");
    AudioData out;
    out.sampleRate  = p->sampleRate;
    out.channels    = p->channels;
    out.totalFrames = p->totalPCMFrameCount;
    out.samples.resize(out.totalFrames * out.channels);
    drflac_uint64 r = drflac_read_pcm_frames_s16(p, out.totalFrames, out.samples.data());
    drflac_close(p);
    if (r != out.totalFrames) throw std::runtime_error("FLAC read incomplete.");
    updateProgress(45.0f, "FLAC decoded.");
    return out;
}

AudioData decodeWAV(const fs::path& path) {
    updateProgress(15.0f, "Decoding WAV...");
    auto data = readFile(path);
    drwav w;
    if (!drwav_init_memory(&w, data.data(), data.size(), nullptr))
        throw std::runtime_error("Invalid or unsupported WAV file.");
    AudioData out;
    out.sampleRate  = w.sampleRate;
    out.channels    = w.channels;
    out.totalFrames = w.totalPCMFrameCount;
    out.samples.resize(out.totalFrames * out.channels);
    drwav_uint64 r = drwav_read_pcm_frames_s16(&w, out.totalFrames, out.samples.data());
    drwav_uninit(&w);
    if (r != out.totalFrames) throw std::runtime_error("WAV read incomplete.");
    updateProgress(45.0f, "WAV decoded.");
    return out;
}

void encodeWAV(const AudioData& a, const fs::path& path) {
    updateProgress(60.0f, "Writing WAV...");
    drwav w;
    drwav_data_format fmt{};
    fmt.container     = drwav_container_riff;
    fmt.format        = DR_WAVE_FORMAT_PCM;
    fmt.channels      = a.channels;
    fmt.sampleRate    = a.sampleRate;
    fmt.bitsPerSample = 16;
    if (!drwav_init_file_write(&w, path.string().c_str(), &fmt, nullptr))
        throw std::runtime_error("Cannot write WAV file: " + path.string());
    drwav_uint64 wr = drwav_write_pcm_frames(&w, a.totalFrames, a.samples.data());
    drwav_uninit(&w);
    if (wr != a.totalFrames) throw std::runtime_error("WAV write incomplete.");
}

void encodeFLAC(const AudioData& a, const fs::path& path, int compressionLevel) {
    FLAC__StreamEncoder* enc = FLAC__stream_encoder_new();
    if (!enc) throw std::runtime_error("Failed to create FLAC encoder.");
    FLAC__stream_encoder_set_verify(enc, false);
    FLAC__stream_encoder_set_compression_level(enc, compressionLevel);
    FLAC__stream_encoder_set_channels(enc, a.channels);
    FLAC__stream_encoder_set_bits_per_sample(enc, 16);
    FLAC__stream_encoder_set_sample_rate(enc, a.sampleRate);
    FLAC__stream_encoder_set_total_samples_estimate(enc, a.totalFrames);

    if (FLAC__stream_encoder_init_file(enc, path.string().c_str(), nullptr, nullptr)
        != FLAC__STREAM_ENCODER_INIT_STATUS_OK) {
        FLAC__stream_encoder_delete(enc);
        throw std::runtime_error("Cannot initialize FLAC output file.");
    }

    const uint64_t chunkFrames = 16384;
    std::vector<int32_t> buf(chunkFrames * a.channels);
    uint64_t processed = 0;

    while (processed < a.totalFrames) {
        uint64_t n = std::min<uint64_t>(chunkFrames, a.totalFrames - processed);
        size_t sampleCount = static_cast<size_t>(n * a.channels);
        size_t baseOffset  = static_cast<size_t>(processed * a.channels);

        for (size_t i = 0; i < sampleCount; ++i)
            buf[i] = static_cast<int32_t>(a.samples[baseOffset + i]);

        if (!FLAC__stream_encoder_process_interleaved(enc, buf.data(), static_cast<uint32_t>(n))) {
            FLAC__stream_encoder_finish(enc);
            FLAC__stream_encoder_delete(enc);
            throw std::runtime_error("FLAC encoding error.");
        }
        processed += n;
        float pct = 45.0f + 50.0f * (static_cast<float>(processed) / a.totalFrames);
        updateProgress(pct, "Encoding FLAC...");
    }

    FLAC__stream_encoder_finish(enc);
    FLAC__stream_encoder_delete(enc);
}

void encodeMP3(AudioData& a, const fs::path& path, int qualityPreset) {
    lame_global_flags* g = lame_init();
    if (!g) throw std::runtime_error("Failed to initialize MP3 encoder.");
    lame_set_in_samplerate(g, a.sampleRate);
    lame_set_num_channels(g, a.channels);
    lame_set_out_samplerate(g, a.sampleRate);

    // Preset mapping: 0 = VBR V2, 1 = VBR V0, 2 = CBR 320, 3 = CBR 128
    switch (qualityPreset) {
        case 1:
            lame_set_VBR(g, vbr_mtrh);
            lame_set_VBR_quality(g, 0);
            break;
        case 2:
            lame_set_VBR(g, vbr_off);
            lame_set_brate(g, 320);
            lame_set_quality(g, 2);
            break;
        case 3:
            lame_set_VBR(g, vbr_off);
            lame_set_brate(g, 128);
            lame_set_quality(g, 2);
            break;
        case 0:
        default:
            lame_set_VBR(g, vbr_mtrh);
            lame_set_VBR_quality(g, 2);
            break;
    }

    if (lame_init_params(g) < 0) {
        lame_close(g);
        throw std::runtime_error("Invalid MP3 encoder parameters.");
    }

    std::ofstream out(path, std::ios::binary);
    if (!out) {
        lame_close(g);
        throw std::runtime_error("Cannot write MP3 file: " + path.string());
    }

    const uint64_t chunkFrames = 16384;
    const int outBufSize = static_cast<int>(1.25 * chunkFrames) + 7200;
    std::vector<unsigned char> outBuf(outBufSize);
    uint64_t processed = 0;

    while (processed < a.totalFrames) {
        int n = static_cast<int>(std::min<uint64_t>(chunkFrames, a.totalFrames - processed));
        int16_t* pcmPtr = a.samples.data() + processed * a.channels;
        int wr = (a.channels == 1)
            ? lame_encode_buffer(g, pcmPtr, nullptr, n, outBuf.data(), outBufSize)
            : lame_encode_buffer_interleaved(g, pcmPtr, n, outBuf.data(), outBufSize);

        if (wr < 0) {
            lame_close(g);
            throw std::runtime_error("MP3 encoding failed.");
        }
        out.write(reinterpret_cast<const char*>(outBuf.data()), wr);
        processed += static_cast<uint64_t>(n);

        float pct = 45.0f + 50.0f * (static_cast<float>(processed) / a.totalFrames);
        updateProgress(pct, "Encoding MP3...");
    }

    int fl = lame_encode_flush(g, outBuf.data(), outBufSize);
    if (fl < 0) {
        lame_close(g);
        throw std::runtime_error("MP3 flush failed.");
    }
    if (fl > 0) out.write(reinterpret_cast<const char*>(outBuf.data()), fl);
    lame_close(g);
}

// ============================================================================
// UI State & Custom Widgets
// ============================================================================

class DropZone : public Fl_Box {
public:
    bool dragging = false;
    std::string titleText = "Drop an audio file here (WAV, FLAC, MP3)";
    std::string subText   = "or click Browse below to pick from your computer";

    DropZone(int x, int y, int w, int h) : Fl_Box(x, y, w, h) {}

    void setDragState(bool active) {
        if (dragging != active) {
            dragging = active;
            redraw();
        }
    }

    void setEmptyState() {
        titleText = "Drop an audio file here (WAV, FLAC, MP3)";
        subText   = "or click Browse below to pick from your computer";
        redraw();
    }

    void setFileState(const fs::path& p, const AudioInfo& info) {
        titleText = p.filename().string();
        if (info.valid) {
            std::ostringstream oss;
            oss << formatName(info.format) << "  •  "
                << std::fixed << std::setprecision(1) << (info.sampleRate / 1000.0) << " kHz  •  "
                << (info.channels == 1 ? "Mono" : (info.channels == 2 ? "Stereo" : std::to_string(info.channels) + " ch"))
                << "  •  " << formatDuration(info.durationSec)
                << "  •  " << formatBytes(info.fileSize);
            subText = oss.str();
        } else {
            subText = "Ready to convert";
        }
        redraw();
    }

    void draw() override {
        fl_push_clip(x(), y(), w(), h());
        fl_color(dragging ? COL_DROP_HOVER : COL_CARD);
        fl_rectf(x(), y(), w(), h());

        fl_color(dragging ? COL_ACCENT : COL_BORDER);
        fl_line_style(FL_DASH, 2);
        fl_rect(x() + 1, y() + 1, w() - 2, h() - 2);
        fl_line_style(0);

        fl_color(dragging ? COL_ACCENT : COL_TEXT_DARK);
        fl_font(FL_HELVETICA_BOLD, 15);
        fl_draw(titleText.c_str(), x() + 16, y() + 12, w() - 32, 28, FL_ALIGN_CENTER | FL_ALIGN_CLIP);

        fl_color(dragging ? COL_ACCENT : COL_TEXT_MUTED);
        fl_font(FL_HELVETICA, 12);
        fl_draw(subText.c_str(), x() + 16, y() + 40, w() - 32, 24, FL_ALIGN_CENTER | FL_ALIGN_CLIP);
        fl_pop_clip();
    }
};

// Global widget pointers
DropZone*        dropZone      = nullptr;
Fl_Input*        inPath        = nullptr;
Fl_Choice*       formatChoice  = nullptr;
Fl_Choice*       qualityChoice = nullptr;
Fl_Check_Button* sameDirCheck  = nullptr;
Fl_Input*        outPath       = nullptr;
Fl_Return_Button* convBtn      = nullptr;
Fl_Button*       openFolderBtn = nullptr;
Fl_Progress*     progress      = nullptr;
Fl_Box*          statusBox     = nullptr;

fs::path lastInputDir;
fs::path lastCustomOutputDir;
fs::path lastConvertedFile;
Format   currentInputFormat = Format::Unknown;

void updateProgress(float pct, const std::string& msg, Fl_Color color) {
    progress->value(pct);
    statusBox->labelcolor(color);
    statusBox->copy_label(msg.c_str());
    Fl::check();
}

Format selectedTargetFormat() {
    switch (formatChoice->value()) {
        case 0:  return Format::MP3;
        case 1:  return Format::WAV;
        case 2:  return Format::FLAC;
        default: return Format::MP3;
    }
}

void populateQualityPresets(Format targetFmt) {
    qualityChoice->clear();
    if (targetFmt == Format::MP3) {
        qualityChoice->add("VBR ~190 kbps (Balanced - V2)");
        qualityChoice->add("VBR ~245 kbps (High - V0)");
        qualityChoice->add("CBR 320 kbps (Maximum)");
        qualityChoice->add("CBR 128 kbps (Compact)");
        qualityChoice->value(0);
    } else if (targetFmt == Format::FLAC) {
        qualityChoice->add("Level 5 (Balanced)");
        qualityChoice->add("Level 8 (Smallest Size)");
        qualityChoice->add("Level 0 (Fastest)");
        qualityChoice->value(0);
    } else {
        qualityChoice->add("16-bit PCM (Uncompressed)");
        qualityChoice->value(0);
    }
}

void syncOutputPath() {
    std::string inStr = inPath->value();
    if (inStr.empty()) {
        outPath->value("");
        return;
    }

    fs::path inp(inStr);
    std::string newExt = "." + formatExtension(selectedTargetFormat());
    fs::path targetDir;

    if (sameDirCheck->value() || lastCustomOutputDir.empty()) {
        targetDir = inp.parent_path();
    } else {
        targetDir = lastCustomOutputDir;
    }

    fs::path suggested = targetDir / (inp.stem().string() + newExt);
    outPath->value(suggested.string().c_str());
}

void loadInputFile(const fs::path& file) {
    std::error_code ec;
    if (!fs::exists(file, ec) || fs::is_directory(file, ec)) {
        updateProgress(0.0f, "Selected path is not a valid file.", COL_ERROR);
        return;
    }

    AudioInfo info = inspectAudioFile(file);
    if (info.format == Format::Unknown) {
        updateProgress(0.0f, "Unsupported file format. Please choose WAV, FLAC, or MP3.", COL_ERROR);
        return;
    }

    inPath->value(file.string().c_str());
    lastInputDir = file.parent_path();
    currentInputFormat = info.format;
    dropZone->setFileState(file, info);

    // Pick a smart default target format different from input
    if (info.format == Format::MP3) {
        formatChoice->value(1); // WAV
    } else {
        formatChoice->value(0); // MP3
    }
    populateQualityPresets(selectedTargetFormat());
    syncOutputPath();

    openFolderBtn->deactivate();
    updateProgress(0.0f, "Ready to convert.", COL_TEXT_DARK);
}

// ============================================================================
// Callbacks
// ============================================================================

void onBrowseInput(Fl_Widget*, void*) {
    Fl_Native_File_Chooser chooser;
    chooser.title("Select Input Audio File");
    chooser.type(Fl_Native_File_Chooser::BROWSE_FILE);
    chooser.filter("Audio Files\t*.{wav,flac,mp3}\nWAV\t*.wav\nFLAC\t*.flac\nMP3\t*.mp3");
    if (!lastInputDir.empty()) chooser.directory(lastInputDir.string().c_str());

    if (chooser.show() == 0 && chooser.filename()) {
        loadInputFile(fs::path(chooser.filename()));
    }
}

void onBrowseOutput(Fl_Widget*, void*) {
    Fl_Native_File_Chooser chooser;
    chooser.title("Save Converted Audio As");
    chooser.type(Fl_Native_File_Chooser::BROWSE_SAVE_FILE);
    chooser.options(Fl_Native_File_Chooser::SAVEAS_CONFIRM);
    chooser.filter("MP3\t*.mp3\nWAV\t*.wav\nFLAC\t*.flac");

    fs::path currentOut(outPath->value());
    if (!currentOut.empty()) {
        if (!currentOut.parent_path().empty())
            chooser.directory(currentOut.parent_path().string().c_str());
        chooser.preset_file(currentOut.filename().string().c_str());
    }

    if (chooser.show() == 0 && chooser.filename()) {
        fs::path chosen(chooser.filename());
        Format chosenFmt = extensionToFormat(chosen);
        if (chosenFmt == Format::Unknown) {
            chosen.replace_extension("." + formatExtension(selectedTargetFormat()));
        } else {
            // Keep format dropdown aligned with user's chosen extension
            if (chosenFmt == Format::MP3)  formatChoice->value(0);
            if (chosenFmt == Format::WAV)  formatChoice->value(1);
            if (chosenFmt == Format::FLAC) formatChoice->value(2);
            populateQualityPresets(chosenFmt);
        }

        outPath->value(chosen.string().c_str());
        lastCustomOutputDir = chosen.parent_path();
        if (!lastInputDir.empty() && lastCustomOutputDir != lastInputDir) {
            sameDirCheck->value(0);
        }
    }
}

void onFormatChanged(Fl_Widget*, void*) {
    populateQualityPresets(selectedTargetFormat());
    syncOutputPath();
}

void onSameDirToggled(Fl_Widget*, void*) {
    syncOutputPath();
}

void onClear(Fl_Widget*, void*) {
    inPath->value("");
    outPath->value("");
    currentInputFormat = Format::Unknown;
    dropZone->setEmptyState();
    openFolderBtn->deactivate();
    updateProgress(0.0f, "Cleared. Drop a file or click Browse.", COL_TEXT_MUTED);
}

void onOpenFolder(Fl_Widget*, void*) {
    if (lastConvertedFile.empty()) return;
    fs::path dir = lastConvertedFile.parent_path();
    std::error_code ec;
    if (!fs::exists(dir, ec)) return;

#ifdef _WIN32
    std::string cmd = "explorer /select,\"" + lastConvertedFile.string() + "\"";
#elif __APPLE__
    std::string cmd = "open -R \"" + lastConvertedFile.string() + "\"";
#else
    std::string cmd = "xdg-open \"" + dir.string() + "\" &";
#endif
    int rc = std::system(cmd.c_str());
    (void)rc;
}

void onConvert(Fl_Widget*, void*) {
    try {
        std::string inpStr = inPath->value();
        std::string outStr = outPath->value();
        if (inpStr.empty() || outStr.empty()) {
            updateProgress(0.0f, "Please select an input audio file first.", COL_ERROR);
            return;
        }

        fs::path inp(inpStr);
        fs::path out(outStr);

        Format inFmt  = extensionToFormat(inp);
        Format outFmt = selectedTargetFormat();

        // Ensure output extension matches selected target format
        if (extensionToFormat(out) != outFmt) {
            out.replace_extension("." + formatExtension(outFmt));
            outPath->value(out.string().c_str());
        }

        if (inFmt == Format::Unknown) {
            updateProgress(0.0f, "Unsupported input format.", COL_ERROR);
            return;
        }
        if (inFmt == outFmt) {
            updateProgress(0.0f, "Input and output formats are identical. Pick a different target format.", COL_ERROR);
            return;
        }

        std::error_code ec;
        if (fs::exists(out, ec)) {
            int choice = fl_choice("Output file already exists:\n%s\n\nOverwrite it?",
                                   "Cancel", "Overwrite", nullptr, out.filename().string().c_str());
            if (choice != 1) {
                updateProgress(0.0f, "Conversion cancelled.", COL_TEXT_MUTED);
                return;
            }
        }

        convBtn->deactivate();
        openFolderBtn->deactivate();
        updateProgress(5.0f, "Reading input file...");

        AudioData audio;
        switch (inFmt) {
            case Format::MP3:  audio = decodeMP3(inp);  break;
            case Format::FLAC: audio = decodeFLAC(inp); break;
            case Format::WAV:  audio = decodeWAV(inp);  break;
            default: break;
        }

        int qIdx = qualityChoice->value();
        switch (outFmt) {
            case Format::MP3:
                encodeMP3(audio, out, qIdx);
                break;
            case Format::FLAC: {
                int level = (qIdx == 1) ? 8 : (qIdx == 2 ? 0 : 5);
                encodeFLAC(audio, out, level);
                break;
            }
            case Format::WAV:
                encodeWAV(audio, out);
                break;
            default:
                break;
        }

        lastConvertedFile = out;
        openFolderBtn->activate();
        updateProgress(100.0f, "Done! Saved to " + out.filename().string(), COL_SUCCESS);
    } catch (const std::exception& e) {
        updateProgress(0.0f, std::string("Error: ") + e.what(), COL_ERROR);
    }
    convBtn->activate();
}

// ============================================================================
// Drag-and-Drop Window
// ============================================================================

class ConverterWindow : public Fl_Double_Window {
    bool dndPending = false;
public:
    ConverterWindow(int w, int h, const char* title) : Fl_Double_Window(w, h, title) {}

protected:
    int handle(int event) override {
        switch (event) {
            case FL_DND_ENTER:
            case FL_DND_DRAG:
                dropZone->setDragState(true);
                return 1;
            case FL_DND_LEAVE:
                dropZone->setDragState(false);
                return 1;
            case FL_DND_RELEASE:
                dropZone->setDragState(false);
                dndPending = true;
                if (Fl::event_text() && std::strlen(Fl::event_text()) > 0) {
                    dndPending = false;
                    loadInputFile(fs::path(cleanDroppedPath(Fl::event_text())));
                }
                return 1;
            case FL_PASTE:
                if (dndPending) {
                    dndPending = false;
                    if (Fl::event_text() && std::strlen(Fl::event_text()) > 0) {
                        loadInputFile(fs::path(cleanDroppedPath(Fl::event_text())));
                    }
                    return 1;
                }
                break;
        }
        return Fl_Double_Window::handle(event);
    }
};

// ============================================================================
// Main Entry Point
// ============================================================================

int main(int argc, char** argv) {
    Fl::scheme("gtk+");
    Fl::background(244, 246, 249);

    ConverterWindow* win = new ConverterWindow(580, 405, "Audio Converter");
    win->color(COL_BG);

    // 1. Visual Drop Zone
    dropZone = new DropZone(20, 18, 540, 76);

    // 2. Input File Row
    Fl_Box* inLbl = new Fl_Box(20, 102, 540, 18, "Input File");
    inLbl->align(FL_ALIGN_LEFT | FL_ALIGN_INSIDE);
    inLbl->labelfont(FL_HELVETICA_BOLD);
    inLbl->labelsize(12);
    inLbl->labelcolor(COL_TEXT_DARK);

    inPath = new Fl_Input(20, 122, 442, 28);
    inPath->textsize(13);
    inPath->color(COL_CARD);

    Fl_Button* inBr = new Fl_Button(470, 122, 90, 28, "Browse...");
    inBr->labelsize(13);
    inBr->callback(onBrowseInput);

    // 3. Format & Quality Row
    Fl_Box* fmtLbl = new Fl_Box(20, 162, 260, 18, "Target Format");
    fmtLbl->align(FL_ALIGN_LEFT | FL_ALIGN_INSIDE);
    fmtLbl->labelfont(FL_HELVETICA_BOLD);
    fmtLbl->labelsize(12);
    fmtLbl->labelcolor(COL_TEXT_DARK);

    formatChoice = new Fl_Choice(20, 182, 260, 28);
    formatChoice->textsize(13);
    formatChoice->color(COL_CARD);
    formatChoice->add("MP3 (.mp3)");
    formatChoice->add("WAV (.wav)");
    formatChoice->add("FLAC (.flac)");
    formatChoice->value(0);
    formatChoice->callback(onFormatChanged);

    Fl_Box* qualLbl = new Fl_Box(300, 162, 260, 18, "Encoding Quality");
    qualLbl->align(FL_ALIGN_LEFT | FL_ALIGN_INSIDE);
    qualLbl->labelfont(FL_HELVETICA_BOLD);
    qualLbl->labelsize(12);
    qualLbl->labelcolor(COL_TEXT_DARK);

    qualityChoice = new Fl_Choice(300, 182, 260, 28);
    qualityChoice->textsize(13);
    qualityChoice->color(COL_CARD);
    populateQualityPresets(Format::MP3);

    // 4. Output Destination Row
    Fl_Box* outLbl = new Fl_Box(20, 222, 220, 18, "Output Destination");
    outLbl->align(FL_ALIGN_LEFT | FL_ALIGN_INSIDE);
    outLbl->labelfont(FL_HELVETICA_BOLD);
    outLbl->labelsize(12);
    outLbl->labelcolor(COL_TEXT_DARK);

    sameDirCheck = new Fl_Check_Button(365, 220, 195, 22, " Save in same folder as input");
    sameDirCheck->labelsize(12);
    sameDirCheck->labelcolor(COL_TEXT_MUTED);
    sameDirCheck->value(1);
    sameDirCheck->callback(onSameDirToggled);

    outPath = new Fl_Input(20, 242, 442, 28);
    outPath->textsize(13);
    outPath->color(COL_CARD);

    Fl_Button* outBr = new Fl_Button(470, 242, 90, 28, "Save As...");
    outBr->labelsize(13);
    outBr->callback(onBrowseOutput);

    // 5. Action Buttons
    convBtn = new Fl_Return_Button(20, 288, 325, 36, "Convert Audio");
    convBtn->color(COL_ACCENT);
    convBtn->selection_color(0x1D4ED800);
    convBtn->labelcolor(FL_WHITE);
    convBtn->labelfont(FL_HELVETICA_BOLD);
    convBtn->labelsize(14);
    convBtn->callback(onConvert);

    openFolderBtn = new Fl_Button(355, 288, 115, 36, "Open Folder");
    openFolderBtn->labelsize(13);
    openFolderBtn->deactivate();
    openFolderBtn->callback(onOpenFolder);

    Fl_Button* clearBtn = new Fl_Button(480, 288, 80, 36, "Clear");
    clearBtn->labelsize(13);
    clearBtn->callback(onClear);

    // 6. Progress & Status Footer
    progress = new Fl_Progress(20, 338, 540, 18);
    progress->minimum(0);
    progress->maximum(100);
    progress->value(0);
    progress->color(0xE2E8F000);
    progress->selection_color(COL_ACCENT);

    statusBox = new Fl_Box(20, 364, 540, 24, "Drop an audio file above or click Browse to get started.");
    statusBox->align(FL_ALIGN_LEFT | FL_ALIGN_INSIDE | FL_ALIGN_CLIP);
    statusBox->labelsize(12);
    statusBox->labelcolor(COL_TEXT_MUTED);

    win->end();
    win->show();

    if (argc >= 2) {
        loadInputFile(fs::path(argv[1]));
    }

    return Fl::run();
}