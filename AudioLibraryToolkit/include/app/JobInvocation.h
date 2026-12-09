#pragma once

#include <filesystem>
#include <string>

#include "CommandLine.h"

struct AppSettingsJson;

// Persisted form of an executed convert/repair request (F-014). The invocation is a worker request object
// ({"operation", "parameters"}) with absolute paths, so CLI, menu and worker runs all resume through the
// worker option parser.
namespace JobInvocation
{
// outputRoot and configPath are the resolved values the run used, recorded so a resume does not depend on
// the working directory or a later default change.
std::string Serialize(const CommandLineOptions& options, const std::filesystem::path& outputRoot,
    const std::filesystem::path& configPath);
bool Parse(const std::string& invocation, CommandLineOptions& options, std::string& error);
// Identity of the work a resume would continue: the invocation without run-only choices (parallel jobs,
// error policy) plus the configuration sections that shape the output.
std::string Fingerprint(const std::string& invocation, const AppSettingsJson& settings);
// An older catalog job can be upgraded only if its original, broader fingerprint still matches.
bool MatchesLegacyCatalogFingerprint(const std::string& invocation, const AppSettingsJson& settings,
    const std::string& fingerprint);
}
