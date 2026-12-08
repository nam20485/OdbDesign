#pragma once

// The text a gRPC handler puts into an error status for the exception it
// caught. Internal to the service: included by OdbDesignServiceImpl.cpp and
// by its tests.

#include <App/DesignCache.h>
#include <FileModel/parse_error.h>
#include <Logger.h>
#include <str_utils.h>
#include <exception>
#include <memory>
#include <sstream>
#include <string>
#include <utility>

namespace OdbDesignServer::Services
{
    // Client-facing exception detail for gRPC status messages.
    // parse_error::what() is the bare constant "Parse error"; the
    // diagnostics (data file/line, record, token, throw site) live in
    // toString(), which otherwise reaches only the server log. Build
    // them into the status, but reduce the data file to its basename:
    // the extracted-archive path is server layout and must not reach
    // clients of a server that may run with insecure credentials and
    // no authentication (same policy as DesignCache::LoadFileArchive
    // and the fixed text GetStandardFonts answers with).
    // `designCache`: its directory is read each time a status is built
    // — it can be changed at runtime (DesignCache::setDirectory) — and
    // turned into its spellings here (path_root_spellings), which are
    // cut out of the text first.
    inline std::string FormatExceptionDetail(const std::exception& e,
        const std::shared_ptr<Odb::Lib::App::DesignCache>& designCache)
    {
        const auto* pParseError = dynamic_cast<const Odb::Lib::FileModel::parse_error*>(&e);
        if (pParseError == nullptr)
        {
            // Not a parse error: the text is whatever the thrower wrote, and the
            // file-model parsers and the cache embed the extracted archive's path in
            // brackets ("misc/info file does not exist: [<archive>/misc/info]"). Same
            // policy as the parse-error branch below: the client gets the last path
            // component, the full path stays in the server log.
            //
            // The designs directory goes first, by knowing it rather than by
            // reading brackets: a design's name is chosen by whoever uploaded it,
            // may contain ']' (uploads accept it), and is a directory of that
            // path. A ']' there would end the bracketed token early.
            return Utils::str_redact_paths(Utils::str_strip_path_roots(e.what(),
                Utils::path_root_spellings(designCache ? designCache->getDirectory() : std::string())));
        }

        const auto& info = pParseError->getParseInfo();
        std::ostringstream ss;
        ss << e.what() << ": " << info.dataFile.filename().string();
        if (info.dataLineNumber >= 0)
        {
            ss << ":" << info.dataLineNumber;
        }
        if (!info.dataLine.empty())
        {
            ss << " record [" << info.dataLine << "]";
        }
        if (!info.dataToken.empty())
        {
            ss << " token [" << info.dataToken << "]";
        }
        ss << " (thrown at " << pParseError->sourceLocation() << ")";
        return ss.str();
    }

    // The text `detail` produces. If producing it throws, the failure goes to
    // the server log and `fallback` is returned instead.
    template <class Detail>
    std::string DetailOrFallback(Detail&& detail, const char* fallback)
    {
        try
        {
            return detail();
        }
        catch (const std::exception& failure)
        {
            logexception(failure);
        }
        catch (...)
        {
            logerror("an exception that is not a std::exception escaped the formatting of an error status");
        }
        return fallback;
    }

    // For a handler's catch block, and never throwing: gRPC's synchronous
    // server terminates the process on an exception that leaves a handler, so
    // a failure while a status is prepared must not become one. There can be
    // one: the directory's spellings are computed here, and on Windows a path
    // with a character outside the system's code page cannot be written as
    // text.
    inline std::string FormatExceptionForStatus(const std::exception& e,
        const std::shared_ptr<Odb::Lib::App::DesignCache>& designCache)
    {
        return DetailOrFallback([&e, &designCache] { return FormatExceptionDetail(e, designCache); },
            "details could not be prepared; see the server log");
    }
} // namespace OdbDesignServer::Services
