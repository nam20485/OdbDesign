#include "ArchiveExtractor.h"
#include <filesystem>
#include "libarchive_extract.h"
#include "Logger.h"
#include "str_utils.h"
#include "PathSafety.h"
#include "ProcessSpawn.h"
#include <stdexcept>
#include <string>
#include "macros.h"

using namespace std::filesystem;

namespace Utils
{
	ArchiveExtractor::ArchiveExtractor(const std::string& path, bool bExtractLzmaInProc /* = false*/, bool bExtractLzmaUsing7Zip /* = true*/)
		: m_path(path)
		, m_bExtractLzmaInProc(bExtractLzmaInProc)
		, m_bExtractLzmaUsing7Zip(bExtractLzmaUsing7Zip)
	{
	}

	path ArchiveExtractor::GetPath() const
	{
		return m_path;
	}

	std::string ArchiveExtractor::GetExtractionDirectory() const
	{
		return m_extractionDirectory;
	}

	bool ArchiveExtractor::IsArchiveTypeSupported(const path& file)
	{
		if (ALLOW_ALL_ARCHIVE_EXTENSION_TYPES) return true;

		for (const auto& ext : SupportedExtensions)
		{
			auto extLower = str_to_lower_copy(file.extension().string());
			if (extLower == "." + std::string(ext))
			{
				return true;
			}
		}		

		return false;
	}

	bool ArchiveExtractor::IsArchiveTypeSupported(const std::string& file)
	{
		return IsArchiveTypeSupported(path(file));
	}

	bool ArchiveExtractor::Extract()
	{
		//auto extractionPath = path.replace_extension().string();
		auto extractionPath = m_path.parent_path() / m_path.stem();
		return Extract(extractionPath.string());
	}

	bool Utils::ArchiveExtractor::ExtractLzmaInProc(const std::filesystem::path& destinationPath)
	{
		return false;
	}

	bool ArchiveExtractor::ExtractLzmaOutOfProc(const path& destinationPath)
	{
		// Security-audit F001: this used to concatenate the archive and
		// destination paths into a shell command string for std::system(), so
		// shell metacharacters inside archive-derived paths (nested step/layer
		// directory names reach here through getUncompressedFilePath) executed
		// arbitrary commands. The 7z tool is now spawned with an argv array:
		// every path travels as a single argument and is never re-parsed by a
		// shell. "-o<dir>" is one argv entry, so paths with spaces need no
		// quoting at all.
		// https://documentation.help/7-Zip/extract_full.htm
		const std::vector<std::string> args =
		{
			"x",
			m_path.string(),
			"-o" + destinationPath.string(),
			"-y",		// yes to all prompts
			"-aoa",		// overwrite all
		};

		loginfo("running 7z (argv spawn, no shell): x [" + m_path.string() + "] -o[" + destinationPath.string() + "]");

		auto exitCode = run_process("7z", args);

		if (exitCode < 0)
		{
			auto message = "failed to start 7z process (is 7z installed and on PATH?)";
			logerror(message);
			throw std::runtime_error(message);
		}

		if (exitCode != static_cast<int>(e7zExitCode::Success) &&
			exitCode != static_cast<int>(e7zExitCode::Warning))
		{
			// The working directory is the server's own: it goes into the log
			// with the failure, and not into the message a caller is answered
			// with
			logerror("7z command failed (exit code = " + std::to_string(exitCode)
				+ "), cwd: [" + current_path().string() + "]");
			throw std::runtime_error("7z command failed (exit code = " + std::to_string(exitCode) + ")");
		}

		loginfo("7z command succeeded");

		m_extractionDirectory = destinationPath.string();
		return true;
	}

	bool ArchiveExtractor::Extract(const std::string& destinationPath)
	{
		if (m_bExtractLzmaUsing7Zip && 
			std::find(LZMA_FILE_EXTENSIONS.begin(), LZMA_FILE_EXTENSIONS.end(), m_path.extension()) != LZMA_FILE_EXTENSIONS.end())
		{			
			if (m_bExtractLzmaInProc)
			{
				return ExtractLzmaInProc(destinationPath);
			}
			else
			{
				return ExtractLzmaOutOfProc(destinationPath);
			}			
		}
		else
		{
			// macOS temp/design locations sit behind symlinks (/var -> /private/var,
			// /tmp -> /private/tmp), and libarchive runs with
			// ARCHIVE_EXTRACT_SECURE_SYMLINKS, which rejects any entry whose path
			// traverses a symlink - extraction into such a destination fails on
			// every entry. Resolve the destination to its canonical real path
			// before handing it to libarchive (no-op on Linux/Windows).
			std::error_code canonicalError;
			auto canonicalDestination = weakly_canonical(path(destinationPath), canonicalError);
			if (canonicalError)
			{
				canonicalDestination = path(destinationPath);
			}

			if (extract(m_path.string().c_str(), canonicalDestination.string().c_str()))
			{
				m_extractionDirectory = canonicalDestination.string();
				return true;
			}
		}

		return false;
	}

	/*static*/ path ArchiveExtractor::getUncompressedFilePath(const path& directory, const std::string& filename)
	{
		path uncompressedPath;

		// Security-audit F001: filename comes from ODB++ file content (feature
		// list names, eda data names...) and is joined onto an extraction-root
		// subdirectory below. Reject rooted/traversal/separator-escape names
		// before they can become filesystem paths (or 7z arguments).
		if (filename.empty() || !is_safe_relative_entry_path(filename))
		{
			// distinguish a rejected hostile name from a merely missing file:
			// ODB++-derived content failing the safety check is audit-worthy
			if (!filename.empty())
			{
				logwarn("getUncompressedFilePath refused unsafe member name: [" + filename + "]");
			}
			return uncompressedPath;
		}

		path possibleUncompressedFilePath = directory / filename;
		auto uncompressedFileExists = exists(possibleUncompressedFilePath) && is_regular_file(possibleUncompressedFilePath);
		if (uncompressedFileExists)
		{
			uncompressedPath = possibleUncompressedFilePath;
		}
		else
		{
			path possibleCompressedFilePath = directory / filename;
			possibleCompressedFilePath.replace_extension("Z");

			auto compressedFileExists = false;
			if (exists(possibleCompressedFilePath) && is_regular_file(possibleCompressedFilePath))
			{
				compressedFileExists = true;
			}
			else
			{
				possibleCompressedFilePath.replace_extension("z");
				if (exists(possibleCompressedFilePath) && is_regular_file(possibleCompressedFilePath))
				{
					compressedFileExists = true;
				}
			}

			if (compressedFileExists)
			{
				// extract and set edaDataFilePath to file
				ArchiveExtractor extractor(possibleCompressedFilePath.string());
				if (extractor.Extract())
				{
					uncompressedPath = extractor.GetExtractionDirectory();
					uncompressedPath /= filename;
				}
			}
		}		

		return uncompressedPath;
	}

	/*static*/ bool ArchiveExtractor::CompressDir(const std::string& srcDir, const std::string& destDir, 
												  const std::string& archiveName, std::string& fileOut, 
												  CompressionType type)
	{
		return compress_dir(srcDir.c_str(), destDir.c_str(), archiveName.c_str(), fileOut, type);
	}
}