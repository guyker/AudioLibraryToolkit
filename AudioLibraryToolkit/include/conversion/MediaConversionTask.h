#pragma once

#include <iostream>
#include <filesystem>
#include <array>
#include <algorithm>
#include <mutex>
#include <future>
#include <functional>
#include <optional>
#include <string_view>
#include <utility>

#include <chrono>
#include <thread>
#include "ConversionOptions.h"
#include "CueSheet.h"
#include "PreservationAudit.h"


namespace fs = std::filesystem;

// Lossless decoder names accepted as MP3 sources (FLAC, ALAC, APE, WavPack, TTA, PCM and DSD families).
bool IsLosslessAudioCodec(std::string_view codecName);


class MediaConversionTask {
public:
    using ProgressCallback = std::function<void(std::optional<double>, std::string_view)>;
    MediaConversionTask() = delete;
    MediaConversionTask(const fs::path sourcePath, const fs::path targetPath, const fs::path targetTMPPath,
        bool overwriteTarget = true, ConversionOptions options = {}, fs::path ffmpegExecutable = {}) :
        _sourcePath(sourcePath), _targetPath(targetPath), _targetTMPPath(targetTMPPath),
        _overwriteTarget(overwriteTarget), _options(options), _ffmpegExecutable(std::move(ffmpegExecutable)), _status(0) {}

    virtual int Run();
    virtual int PostRun();

    virtual int GetStatus() { return _status; }
    static bool InstallOutputFile(const fs::path& temporary, const fs::path& target, bool overwrite);
    const PreservationAudit::Result& GetPreservationAudit() const { return _audit; }
    const char* GetFailureType() const { return _failureType; }
    void SetProgressCallback(ProgressCallback callback) { _progressCallback = std::move(callback); }
    // Computed ReplayGain tags for an MP3 output; they replace any source gain tags.
    void SetReplayGain(std::vector<std::pair<std::string, std::string>> tags)
    {
        _replayGainTags = std::move(tags);
        _computedReplayGain = true;
    }
    // Encode only this cue-sheet track of the source image and write its track tags.
    void SetSegment(CueSegment segment) { _segment = std::move(segment); }
    // Embed this album cue sheet's text as the CUESHEET tag of a FLAC output (not for cue-track segments).
    void SetEmbeddedCue(fs::path cueSheet) { _embeddedCue = std::move(cueSheet); }
    void SetExpectedSourceSnapshots(ConversionFileSnapshot source,
        std::optional<std::pair<fs::path, ConversionFileSnapshot>> associated = std::nullopt)
    {
        _sourceSnapshot = source;
        _associatedSourceSnapshot = std::move(associated);
    }

    virtual ~MediaConversionTask() {}

protected:

    virtual int ConvertFile();
    virtual int InstallTemporaryOutput();

    const fs::path _sourcePath;
    const fs::path _targetPath;
    const fs::path _targetTMPPath;
    const bool _overwriteTarget;
    const ConversionOptions _options;
    fs::path _ffmpegExecutable;
    bool _preserveOriginalMetadata{ false };
    PreservationAudit::Result _audit;
    const char* _failureType{ "AUDIO" };
    ProgressCallback _progressCallback;
    std::vector<std::pair<std::string, std::string>> _replayGainTags;
    bool _computedReplayGain{ false };
    std::optional<CueSegment> _segment;
    fs::path _embeddedCue;
    std::optional<ConversionFileSnapshot> _sourceSnapshot;
    std::optional<std::pair<fs::path, ConversionFileSnapshot>> _associatedSourceSnapshot;

    int _status;
};
