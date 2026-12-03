#pragma once

#include <functional>
#include <iosfwd>
#include <string>
#include <vector>

#include "CommandLine.h"

namespace WorkerProtocol
{
using OperationRunner = std::function<int(const CommandLineOptions&, std::string&)>;

int Run(std::istream& input, std::ostream& output, const OperationRunner& runOperation);
// Builds options from a worker request object ({"operation", "parameters"}) given as JSON text.
bool MakeOptions(const std::string& requestJson, CommandLineOptions& options, std::string& error);
}
