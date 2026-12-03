#include "Mp3TagMetadata.h"

#include <mutex>
#include <string>
#include <utility>

#include <spdlog/spdlog.h>
#include <taglib/fileref.h>
#include <taglib/flac/flacfile.h>
#include <taglib/mpeg/mpegfile.h>
#include <taglib/mpeg/id3v2/id3v2tag.h>
#include <taglib/mpeg/id3v2/frames/textidentificationframe.h>
#include <taglib/ogg/xiphcomment.h>
#include <taglib/toolkit/tfilestream.h>
#include <taglib/toolkit/tpropertymap.h>
#include <taglib/toolkit/tdebuglistener.h>

#include "CommonUtils.h"
#include "PreservationAudit.h"

namespace
{
thread_local std::string tagLibSourcePath;

class TagLibLogListener final : public TagLib::DebugListener
{
public:
    void printMessage(const TagLib::String& message) override
    {
        auto text = message.to8Bit(true);
        while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
        spdlog::debug("TagLib [{}]: {}", tagLibSourcePath.empty() ? "unscoped" : tagLibSourcePath,
            text);
    }
};

class ScopedTagLibSource
{
public:
    explicit ScopedTagLibSource(const std::filesystem::path& path)
        : previous_(std::move(tagLibSourcePath))
    {
        tagLibSourcePath = CommonUtils::path_to_utf8(path);
    }

    ~ScopedTagLibSource()
    {
        tagLibSourcePath = std::move(previous_);
    }

private:
    std::string previous_;
};

void ensureTagLibLogListener()
{
    static TagLibLogListener listener;
    static std::once_flag registered;
    std::call_once(registered, [] { TagLib::setDebugListener(&listener); });
}

std::string toUtf8(const TagLib::String& value)
{
    return value.to8Bit(true);
}

TagLib::FileName tagLibFileName(const std::filesystem::path& path, std::string& utf8Path)
{
#ifdef _WIN32
    (void)utf8Path;
    return TagLib::FileName(path.c_str());
#else
    utf8Path = CommonUtils::path_to_utf8(path);
    return TagLib::FileName(utf8Path.c_str());
#endif
}

TagLib::String normalizedPropertyKey(const TagLib::String& key)
{
    auto normalized = toUtf8(key);
    for (char& character : normalized) {
        if (character >= 'a' && character <= 'z') {
            character = static_cast<char>(character - 'a' + 'A');
        }
    }
    if (normalized == "DESCRIPTION") {
        return "COMMENT";
    }
    if (normalized == "YEAR") {
        return "DATE";
    }
    return key;
}

std::string lowerExtension(const std::filesystem::path& path)
{
    auto extension = CommonUtils::path_to_utf8(path.extension());
    for (char& character : extension) {
        if (character >= 'A' && character <= 'Z') character = static_cast<char>(character - 'A' + 'a');
    }
    return extension;
}

bool isMp3Output(const std::filesystem::path& path) { return lowerExtension(path) == ".mp3"; }
bool isOggOpus(const std::filesystem::path& path) { return lowerExtension(path) == ".opus"; }

// Opus (Xiph comments) and M4A (MP4 items) outputs: TagLib's unified properties via FileRef.
// Pictures from `pictures` replace the output's pictures when supplied (Ogg cannot carry FFmpeg-mapped art).
bool writeGenericProperties(const std::filesystem::path& output, const TagLib::PropertyMap& properties,
    const TagLib::List<TagLib::VariantMap>* pictures, std::string& error)
{
    std::string outputUtf8;
    const auto outputName = tagLibFileName(output, outputUtf8);
    TagLib::FileRef file(outputName, false);
    if (file.isNull()) {
        error = "TagLib could not open the temporary output for tag writing.";
        return false;
    }
    if (!file.setProperties(TagLib::PropertyMap{}).isEmpty()) {
        error = "TagLib could not clear the encoded text properties.";
        return false;
    }
    if (!file.setProperties(properties).isEmpty()) {
        error = "TagLib could not represent all source tags in the output container.";
        return false;
    }
    if (pictures != nullptr && !pictures->isEmpty() && !file.setComplexProperties("PICTURE", *pictures)) {
        error = "TagLib could not embed the source pictures in the output.";
        return false;
    }
    if (!file.save()) {
        error = "TagLib could not save the tags to the temporary output.";
        return false;
    }
    return true;
}

bool writeProperties(const std::filesystem::path& temporaryMp3,
    const TagLib::PropertyMap& properties, std::string& error,
    const TagLib::List<TagLib::VariantMap>* pictures = nullptr)
{
    if (!isMp3Output(temporaryMp3)) return writeGenericProperties(temporaryMp3, properties, pictures, error);
    std::string outputUtf8;
    const auto outputName = tagLibFileName(temporaryMp3, outputUtf8);
    TagLib::MPEG::File outputFile(outputName, false, TagLib::MPEG::Properties::Fast);
    if (!outputFile.isValid()) {
        error = "TagLib could not open the temporary MP3 for tag writing.";
        return false;
    }
    auto* outputTag = outputFile.ID3v2Tag(true);
    if (outputTag == nullptr) {
        error = "TagLib could not create an ID3v2 tag in the temporary MP3.";
        return false;
    }

    // Clear FFmpeg text properties first; TagLib retains non-property frames such as APIC and CHAP/CTOC.
    if (!outputTag->setProperties(TagLib::PropertyMap{}).isEmpty()) {
        error = "TagLib could not clear the encoded MP3 text properties.";
        return false;
    }
    if (!outputTag->setProperties(properties).isEmpty()) {
        error = "TagLib could not represent all source tags as ID3 properties.";
        return false;
    }

    if (!outputFile.save(TagLib::MPEG::File::ID3v2, TagLib::MPEG::File::StripOthers,
        TagLib::ID3v2::v4, TagLib::MPEG::File::DoNotDuplicate)) {
        error = "TagLib could not save the ID3v2.4 tags to the temporary MP3.";
        return false;
    }
    return true;
}
}

bool Mp3TagMetadata::ReadSourceProperties(const std::filesystem::path& source, TagMap& tags,
    bool& readable, std::string& error)
{
    (void)error;
    ensureTagLibLogListener();
    const ScopedTagLibSource sourceLog(source);
    tags.clear();
    readable = false;
    std::string utf8Path;
    const auto name = tagLibFileName(source, utf8Path);
    TagLib::FileStream stream(name, true);
    if (!stream.isOpen()) return true;
    TagLib::FileRef file(&stream, true, TagLib::AudioProperties::Fast);
    if (file.isNull()) return true;
    readable = true;
    const auto properties = file.properties();
    for (auto property = properties.begin(); property != properties.end(); ++property) {
        auto& values = tags[toUtf8(property->first)];
        for (const auto& value : property->second) values.push_back(toUtf8(value));
    }
    return true;
}

namespace {
// Replaces every source gain/loudness tag with the computed ReplayGain values.
void applyReplayGain(TagLib::PropertyMap& properties, const Mp3TagMetadata::ReplayGainTags& replayGain)
{
    std::vector<TagLib::String> stale;
    for (auto property = properties.begin(); property != properties.end(); ++property) {
        const auto key = property->first.upper();
        if (key.find("REPLAYGAIN") != -1 || key.startsWith("R128_")) stale.push_back(property->first);
    }
    for (const auto& key : stale) properties.erase(key);
    for (const auto& [key, value] : replayGain) {
        properties.insert(TagLib::String(key, TagLib::String::UTF8),
            TagLib::StringList(TagLib::String(value, TagLib::String::UTF8)));
    }
}

// Applies ReplayGain to the tags already in the temporary MP3 when the source tags are not rewritten.
bool retagEncodedOutput(const std::filesystem::path& temporaryMp3,
    const Mp3TagMetadata::ReplayGainTags* replayGain, std::string& error)
{
    if (replayGain == nullptr) return true;
    TagLib::PropertyMap properties;
    if (isMp3Output(temporaryMp3)) {
        std::string utf8Path;
        const auto name = tagLibFileName(temporaryMp3, utf8Path);
        TagLib::MPEG::File file(name, false, TagLib::MPEG::Properties::Fast);
        if (!file.isValid()) {
            error = "TagLib could not open the temporary MP3 for tag writing.";
            return false;
        }
        if (const auto* tag = file.ID3v2Tag()) properties = tag->properties();
    }
    else {
        std::string utf8Path;
        const auto name = tagLibFileName(temporaryMp3, utf8Path);
        TagLib::FileRef file(name, false);
        if (file.isNull()) {
            error = "TagLib could not open the temporary output for tag writing.";
            return false;
        }
        properties = file.properties();
    }
    applyReplayGain(properties, *replayGain);
    return writeProperties(temporaryMp3, properties, error);
}
}

bool Mp3TagMetadata::ApplyOverrides(const std::filesystem::path& temporaryOutput, const OverrideTags& overrides,
    std::string& error, bool dropSourceTrackGain)
{
    ensureTagLibLogListener();
    TagLib::PropertyMap properties;
    std::string utf8Path;
    const auto name = tagLibFileName(temporaryOutput, utf8Path);
    if (isMp3Output(temporaryOutput)) {
        TagLib::MPEG::File file(name, false, TagLib::MPEG::Properties::Fast);
        if (!file.isValid()) {
            error = "TagLib could not open the temporary MP3 for tag writing.";
            return false;
        }
        if (const auto* tag = file.ID3v2Tag()) properties = tag->properties();
    }
    else {
        TagLib::FileRef file(name, false);
        if (file.isNull()) {
            error = "TagLib could not open the temporary output for tag writing.";
            return false;
        }
        properties = file.properties();
    }
    // Whole-image cue data and track counts would describe the album image, not this track.
    std::vector<TagLib::String> stale;
    for (auto property = properties.begin(); property != properties.end(); ++property) {
        const auto key = property->first.upper();
        const bool trackGain = key.startsWith("REPLAYGAIN_TRACK_") || key == "R128_TRACK_GAIN";
        if (key.startsWith("CUE") || key == "TRACKTOTAL" || key == "TOTALTRACKS" || (dropSourceTrackGain && trackGain))
            stale.push_back(property->first);
    }
    for (const auto& key : stale) properties.erase(key);
    for (const auto& [key, value] : overrides) {
        properties.replace(TagLib::String(key, TagLib::String::UTF8),
            TagLib::StringList(TagLib::String(value, TagLib::String::UTF8)));
    }
    return writeProperties(temporaryOutput, properties, error);
}

bool Mp3TagMetadata::WriteFromSource(const std::filesystem::path& sourcePath,
    const std::filesystem::path& temporaryMp3, const Mp3TagIssues::Resolutions& resolutions,
    std::string& error, const ReplayGainTags* replayGain)
{
    ensureTagLibLogListener();
    const ScopedTagLibSource sourceLog(sourcePath);
    TagLib::PropertyMap properties;
    // Opus output receives the source pictures here; FFmpeg maps pictures for MP3 and M4A.
    TagLib::List<TagLib::VariantMap> pictures;
    const bool copyPictures = isOggOpus(temporaryMp3);
    if (copyPictures) {
        std::string utf8Path;
        const auto name = tagLibFileName(sourcePath, utf8Path);
        TagLib::FileStream stream(name, true);
        if (stream.isOpen()) {
            TagLib::FileRef source(&stream, false);
            if (!source.isNull()) pictures = source.complexProperties("PICTURE");
        }
    }
    if (PreservationAudit::IsNativeFlac(sourcePath)) {
        // Native comments keep empty values and file order, which TagLib's Xiph map does not expose.
        Mp3TagIssues::FlacTagSource source;
        if (!PreservationAudit::ReadFlacTagSource(sourcePath, source, error)) {
            error = "Could not read the FLAC source comments: " + error;
            return false;
        }
        if (source.comments.empty() && pictures.isEmpty()) return retagEncodedOutput(temporaryMp3, replayGain, error);
        for (const auto& [key, value] : Mp3TagIssues::Resolve(source.comments, resolutions)) {
            // ID3v2 cannot store empty text values; unresolved empties are reported by the audit.
            if (value.empty()) continue;
            properties.insert(normalizedPropertyKey(TagLib::String(key, TagLib::String::UTF8)),
                TagLib::StringList(TagLib::String(value, TagLib::String::UTF8)));
        }
    } else {
        TagMap sourceTags;
        bool readable = false;
        if (!ReadSourceProperties(sourcePath, sourceTags, readable, error)) return false;
        // TagLib cannot read this container; keep the tags FFmpeg mapped and let the audit compare them.
        if (!readable) return retagEncodedOutput(temporaryMp3, replayGain, error);
        // Without picture copying, a source without TagLib tags keeps the tags FFmpeg mapped.
        if (sourceTags.empty() && pictures.isEmpty()) return retagEncodedOutput(temporaryMp3, replayGain, error);
        for (const auto& [key, values] : sourceTags) {
            TagLib::StringList list;
            for (const auto& value : values) {
                if (!value.empty()) list.append(TagLib::String(value, TagLib::String::UTF8));
            }
            if (!list.isEmpty()) {
                properties.insert(normalizedPropertyKey(TagLib::String(key, TagLib::String::UTF8)), list);
            }
        }
    }
    if (replayGain != nullptr) applyReplayGain(properties, *replayGain);
    return writeProperties(temporaryMp3, properties, error, copyPictures ? &pictures : nullptr);
}

bool Mp3TagMetadata::Read(const std::filesystem::path& mp3, TagMap& tags, std::string& error)
{
    ensureTagLibLogListener();
    const ScopedTagLibSource sourceLog(mp3);
    std::string utf8Path;
    const auto name = tagLibFileName(mp3, utf8Path);
    tags.clear();
    if (!isMp3Output(mp3)) {
        TagLib::FileRef output(name, false);
        if (output.isNull()) {
            error = "TagLib could not read the converted output.";
            return false;
        }
        const auto properties = output.properties();
        for (auto property = properties.begin(); property != properties.end(); ++property) {
            auto& values = tags[toUtf8(property->first)];
            for (const auto& value : property->second) values.push_back(toUtf8(value));
        }
        return true;
    }
    TagLib::MPEG::File file(name, false, TagLib::MPEG::Properties::Fast);
    if (!file.isValid()) {
        error = "TagLib could not read the MP3 output.";
        return false;
    }

    const auto* tag = file.ID3v2Tag();
    if (tag == nullptr) {
        return true;
    }
    const auto properties = tag->properties();
    for (auto property = properties.begin(); property != properties.end(); ++property) {
        auto& values = tags[toUtf8(property->first)];
        for (const auto& value : property->second) {
            values.push_back(toUtf8(value));
        }
    }
    // properties() turns numeric genres into names and rewrites date separators; audit the stored text.
    const auto& frames = tag->frameListMap();
    for (const auto& [frameId, key] : { std::pair<const char*, const char*>{ "TCON", "GENRE" },
             std::pair<const char*, const char*>{ "TDRC", "DATE" } }) {
        const auto found = frames.find(frameId);
        if (found == frames.end()) continue;
        std::vector<std::string> raw;
        for (const auto* frame : found->second) {
            const auto* text = dynamic_cast<const TagLib::ID3v2::TextIdentificationFrame*>(frame);
            if (text == nullptr) continue;
            for (const auto& value : text->fieldList()) raw.push_back(toUtf8(value));
        }
        if (!raw.empty()) tags[key] = std::move(raw);
    }
    return true;
}
