#include "Logger.h"
#include <filesystem>
#include <exception>
#include "DesignCache.h"
#include "OdbAppBase.h"
#include "OdbDesignArgs.h"
#include <google/protobuf/stubs/common.h>
#include <ExitCode.h>

using namespace Utils;
using namespace std::filesystem;

namespace Odb::Lib::App
{
    OdbAppBase::OdbAppBase(int argc, char* argv[])
        : m_designCache(DEFAULT_DESIGNS_DIR)
        , m_commandLineArgs(argc, argv)
    {        
        GOOGLE_PROTOBUF_VERIFY_VERSION;
    }

    OdbAppBase::~OdbAppBase()
    {   
        Logger::instance()->stop();
        google::protobuf::ShutdownProtobufLibrary();
    }

    const OdbDesignArgs& OdbAppBase::args() const
    {
        return m_commandLineArgs;
    }

    DesignCache& OdbAppBase::designs()
    {
        return m_designCache;
    }

    Utils::ExitCode OdbAppBase::Run()
    {                
        //Logger::instance()->logLevel(Logger::Level::Debug);
        Logger::instance()->logLevel(Logger::Level::Info);
        Logger::instance()->start();

        // set designs dir if passed in
        if (!args().designsDir().empty())
        {
			designs().setDirectory(args().designsDir());
		}

        // set the design cache byte budget (--cache-max-mb, 0 disables eviction)
        designs().setCacheMaxBytes(static_cast<std::uint64_t>(args().cacheMaxMb()) * 1024ull * 1024ull);

        // cap concurrent background parses kicked via LoadDesignAsync
        // (--max-background-loads, 0 = unbounded)
        designs().setMaxBackgroundLoads(static_cast<std::size_t>(args().maxBackgroundLoads()));

        // load a design if specified via command line args
        if (!args().loadDesign().empty())
        {
            try
            {
                auto pFileArchive = 
                    //designs().GetDesign(args().loadDesign());
                    designs().GetFileArchive(args().loadDesign());
                if (pFileArchive == nullptr)
                {
                    logerror("Failed to load design specified in arguments \"" + args().loadDesign() + "\"");
                    return Utils::ExitCode::FailedInitLoadDesign;
                }
                else
                {
                    //std::string filename = 
                    pFileArchive->SaveFileModel(".", "notused");
                }
            }
            catch (filesystem_error& fe)
            {
                logexception(fe);
                logerror("filesystem_error: \"" + args().loadDesign() + "\" " + fe.what());
                // The design asked for was not loaded. This branch used to log and
                // fall through to Success, contradicting the exit code --load-design
                // exists to return. It went unnoticed because the file-model parsers
                // rethrew their exceptions sliced to std::exception, so a
                // filesystem_error raised inside one never reached this branch.
                return Utils::ExitCode::FailedInitLoadDesign;
            }
            catch (std::exception& e)
            {
                logexception(e);
                logerror("Failed to load design specified in arguments \"" + args().loadDesign() + "\"");
                return Utils::ExitCode::FailedInitLoadDesign;
            }
        }
        
        // load all designs from designs-dir if specified
        if (args().loadAll())
        {
            designs().loadAllDesigns(false);
        }

        return Utils::ExitCode::Success;
    }   
}