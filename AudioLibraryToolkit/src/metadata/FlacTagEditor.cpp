#include "FlacTagEditor.h"

#include <algorithm>
#include <map>

#include <taglib/flac/flacfile.h>
#include <taglib/ogg/xiphcomment.h>
#include <taglib/toolkit/tfilestream.h>
#include <taglib/toolkit/tstringlist.h>

#include "CommonUtils.h"

namespace
{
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

bool isGainKey(const std::string& key)
{
    return key.find("REPLAYGAIN") != std::string::npos || key.rfind("R128_", 0) == 0;
}

// Alias key to the standard key, the same pairs the preservation audit treats as equal spellings.
const std::vector<std::pair<std::string, std::string>>& aliasKeys()
{
    static const std::vector<std::pair<std::string, std::string>> aliases{
        { "TRACK", "TRACKNUMBER" }, { "DISC", "DISCNUMBER" }, { "ALBUM ARTIST", "ALBUMARTIST" },
        { "ALBUM_ARTIST", "ALBUMARTIST" }, { "YEAR", "DATE" }, { "DESCRIPTION", "COMMENT" },
        { "TOTALTRACKS", "TRACKTOTAL" }, { "TOTALDISCS", "DISCTOTAL" } };
    return aliases;
}

std::vector<std::string> toVector(const TagLib::StringList& list)
{
    std::vector<std::string> values;
    for (const auto& value : list) values.push_back(value.to8Bit(true));
    return values;
}

// The field's values, or an empty list; never inserts into the comment's map.
std::vector<std::string> fieldValues(const TagLib::Ogg::XiphComment& comment, const std::string& key)
{
    const auto found = comment.fieldListMap().find(key.c_str());
    return found == comment.fieldListMap().end() ? std::vector<std::string>{} : toVector(found->second);
}

void normalizeKeys(TagLib::Ogg::XiphComment& comment, std::vector<std::string>& warnings)
{
    for (const auto& [alias, standard] : aliasKeys()) {
        const auto values = fieldValues(comment, alias);
        if (values.empty()) continue;
        const auto existing = fieldValues(comment, standard);
        if (!existing.empty() && existing != values) {
            warnings.push_back("both " + alias + " and " + standard + " are present with different values; left as they are");
            continue;
        }
        comment.removeFields(alias.c_str());
        for (const auto& value : existing.empty() ? values : std::vector<std::string>{}) {
            comment.addField(standard.c_str(), TagLib::String(value, TagLib::String::UTF8), false);
        }
    }
}

void replaceGain(TagLib::Ogg::XiphComment& comment, const std::vector<std::pair<std::string, std::string>>& gain)
{
    std::vector<std::string> keys;
    for (const auto& entry : comment.fieldListMap()) {
        if (isGainKey(entry.first.to8Bit(true))) keys.push_back(entry.first.to8Bit(true));
    }
    for (const auto& key : keys) comment.removeFields(key.c_str());
    for (const auto& [key, value] : gain) {
        comment.addField(key.c_str(), TagLib::String(value, TagLib::String::UTF8), false);
    }
}
}

bool FlacTagEditor::Apply(const std::filesystem::path& flac, const Edits& edits, std::vector<std::string>& warnings,
    std::string& error)
{
    if (!edits.Any()) return true;
    std::string pathUtf8;
    TagLib::FLAC::File file(tagLibFileName(flac, pathUtf8), false);
    if (!file.isValid()) {
        error = "TagLib could not open the temporary FLAC output for tag editing.";
        return false;
    }
    auto* comment = file.xiphComment(true);
    if (comment == nullptr) {
        error = "TagLib could not access the Vorbis comment block of the temporary FLAC output.";
        return false;
    }
    if (edits.normalizeKeys) normalizeKeys(*comment, warnings);
    if (edits.removeEncoder) comment->removeFields("ENCODER");
    if (edits.replaceReplayGain) replaceGain(*comment, edits.replayGain);
    if (edits.cueSheet) {
        comment->removeFields("CUESHEET");
        comment->addField("CUESHEET", TagLib::String(*edits.cueSheet, TagLib::String::UTF8), false);
    }
    if (!file.save()) {
        error = "TagLib could not save the edited tags to the temporary FLAC output.";
        return false;
    }
    return true;
}
