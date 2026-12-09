#include "JobJournal.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>

#include <rapidjson/document.h>

namespace fs = std::filesystem;

namespace {
void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

void setStateDirectory(const std::string& value)
{
#ifdef _WIN32
    require(_putenv_s("AUDIOLIBRARYTOOLKIT_STATE_DIR", value.c_str()) == 0,
        "Cannot set test state directory");
#else
    require(setenv("AUDIOLIBRARYTOOLKIT_STATE_DIR", value.c_str(), 1) == 0,
        "Cannot set test state directory");
#endif
}
}

int main()
{
    const auto root = fs::temp_directory_path() / ("afc-journal-test-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
#ifdef _WIN32
    char* previous = nullptr;
    std::size_t length = 0;
    if (_dupenv_s(&previous, &length, "AUDIOLIBRARYTOOLKIT_STATE_DIR") != 0) return 1;
    const std::string previousState = previous ? previous : "";
    std::free(previous);
#else
    const auto* previous = std::getenv("AUDIOLIBRARYTOOLKIT_STATE_DIR");
    const std::string previousState = previous ? previous : "";
#endif
    try {
        require(fs::create_directory(root), "Cannot reserve journal fixture");
        const auto rootUtf8 = root.u8string();
        setStateDirectory(std::string(rootUtf8.begin(), rootUtf8.end()));
        const std::string id = "scan-replay";
        const auto directory = root / "jobs" / id;
        fs::create_directories(directory);
        Jobs::Journal journal;
        std::string error;
        if (!journal.Open(id, directory, error)) throw std::runtime_error(error);
        require(journal.SessionStarted(), "Cannot start journal session");
        constexpr std::size_t count = 1000;
        const auto json = "{\"revision\":1,\"payload\":\"" + std::string(4096, 'x') + "\"}";
        for (std::size_t index = 0; index < count; ++index) {
            require(journal.Scanned(std::to_string(index), json), "Cannot append scan record");
        }
        require(journal.SessionEnded("paused") && journal.SessionStarted(),
            "Cannot append second session");
        require(journal.Scanned("0", R"({"revision":2,"payload":"latest"})"),
            "Cannot update scan record");
        journal.Close();
        {
            std::ofstream damaged(directory / "journal.jsonl", std::ios::binary | std::ios::app);
            damaged << "00000000 {\"e\":\"scanned\",\"s\":\"bad\",\"record\":{}}\n"
                << "torn tail";
        }

        const auto start = std::chrono::steady_clock::now();
        const auto retained = Jobs::LoadJournal(id, true);
        std::map<std::string, int> previousReplay;
        for (const auto& [source, record] : retained.scanned) {
            rapidjson::Document parsed;
            parsed.Parse(record.c_str());
            require(!parsed.HasParseError(), "Retained record is invalid");
            previousReplay[source] = parsed["revision"].GetInt();
        }
        const auto split = std::chrono::steady_clock::now();
        std::map<std::string, int> streamedReplay;
        std::size_t visited = 0;
        const auto streamed = Jobs::LoadJournal(id, false,
            [&](const std::string& source, const rapidjson::Value& record) {
                ++visited;
                streamedReplay[source] = record["revision"].GetInt();
            });
        const auto end = std::chrono::steady_clock::now();
        require(retained.scanned.size() == count && previousReplay == streamedReplay &&
            previousReplay.at("0") == 2 && visited == count + 1,
            "Streaming replay lost, reordered or accepted damaged scan records");
        require(streamed.scanned.empty() && streamed.sessions == retained.sessions &&
            streamed.interruptedSessions == retained.interruptedSessions &&
            streamed.tornTail && retained.tornTail,
            "Streaming replay retained JSON or changed recovery evidence");
        std::cout << "Replay of 1000 4-KiB records: retained JSON and reparse "
            << std::chrono::duration_cast<std::chrono::milliseconds>(split - start).count()
            << " ms; streaming "
            << std::chrono::duration_cast<std::chrono::milliseconds>(end - split).count() << " ms\n";
        setStateDirectory(previousState);
        fs::remove_all(root);
        return 0;
    }
    catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        setStateDirectory(previousState);
        std::error_code ec;
        fs::remove_all(root, ec);
        return 1;
    }
}
