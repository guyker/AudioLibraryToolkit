#pragma once

#include <string>
#include <stdexcept>
#include <filesystem>
#include <iosfwd>
#include <mutex>
#include <string_view>
#include <system_error>
#include <vector>



namespace PlatformUtils {
	class ScopedCurrentDirectory
	{
	public:
		ScopedCurrentDirectory();
		~ScopedCurrentDirectory();
		ScopedCurrentDirectory(const ScopedCurrentDirectory&) = delete;
		ScopedCurrentDirectory& operator=(const ScopedCurrentDirectory&) = delete;

		bool EnterValidatedDirectory(const std::filesystem::path& target,
			const std::filesystem::path& sourceRoot, bool createDirectories,
			bool* createdTargetDirectory = nullptr, bool allowSourceAncestor = false);
		std::filesystem::path ResolvePath(const std::filesystem::path& path) const;
		bool IsAnchored(const std::filesystem::path& target) const;
		bool Restore();

	private:
		std::unique_lock<std::recursive_mutex> _lock;
		std::filesystem::path _previousPath;
		std::filesystem::path _targetPath;
		std::filesystem::path _canonicalTarget;
#ifndef _WIN32
		int _previousDirectory{-1};
#else
		std::vector<void*> _lockedDirectories;
#endif
		bool _saved{false};
		bool _active{false};
		bool _longPathFallback{false};
	};

	std::string WideToUTF8(const std::wstring& wstr);
	std::string wstringToUtf8_ver2(const std::wstring& wstr);
	std::filesystem::path UserConfigDirectory();
	bool IsLocalCatalogStorage(const std::filesystem::path& path,
		std::string_view storageKind, std::string& error);
	// Directory of the running executable; empty when the platform cannot report it.
	std::filesystem::path ExecutableDirectory();
	bool WriteNewTextFile(const std::filesystem::path& path, std::string_view content,
		std::error_code& error);
	bool IsLinkOrReparsePoint(const std::filesystem::path& path);
#ifdef _WIN32
	std::wstring WindowsLongPath(const std::filesystem::path& path, bool forceExtended = false);
#endif

	void OpenDirectoryInExplorer(std::wstring dirName);
	void OpenDirectory(const std::filesystem::path& path);

	bool IsStdoutInteractive();
	// Visible console columns, or 80 when the terminal cannot report its width.
	std::size_t ConsoleWidth();
	bool IsStdinInteractive();
	bool ReadUtf8Line(std::istream& input, std::string& line);
	// True when stdout is an interactive terminal that accepts ANSI/VT control sequences (independent of NO_COLOR).
	bool EnableVirtualTerminal();
	// True when stdout is an interactive terminal that accepts ANSI colour (honours NO_COLOR).
	bool EnableConsoleColors();
	// Clears the current console line; falls back to overwriting lastLength characters without VT support.
	void ClearConsoleLine(std::size_t lastLength);

	int waitForKeyPress(std::string message);
}