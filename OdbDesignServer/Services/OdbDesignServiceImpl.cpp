#include "OdbDesignServiceImpl.h"
#include "DesignStreamWalker.h"
#include "FileModel/Design/FeaturesFile.h"
#include "FileModel/Design/FileArchive.h"
#include "FileModel/parse_error.h"
#include <utility>
#include <odbdesign_export.h>
#include <featuresfile.pb.h>
#include <grpcpp/impl/status.h>
#include <cstdint>
#include <string>
#include <sstream>
#include <exception>
#include <grpcpp/support/sync_stream.h>
#include <grpcpp/support/status_code_enum.h>
#include <memory>
#include <algorithm>
#include <cctype>
#include <App/DesignCache.h>
#include <design.pb.h>
#include <standardfontsfile.pb.h>
#include <vector>
#include <Logger.h>
#include <str_utils.h>

#include <grpcpp/server_context.h>
#include <FileModel/Design/ComponentHeightTracer.h>

#if defined(__GLIBC__)
#include <malloc.h>
#endif

namespace OdbDesignServer
{
    namespace Services
    {

        namespace
        {
            struct UnitsInfo
            {
                std::string units;
                double unitsToMm{};
                bool ok{ false };
                std::string error;
            };

            std::string to_lower_copy(const std::string& s)
            {
                std::string out = s;
                std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                return out;
            }

            // Client-facing exception detail for gRPC status messages.
            // parse_error::what() is the bare constant "Parse error"; the
            // diagnostics (data file/line, record, token, throw site) live in
            // toString(), which otherwise reaches only the server log. Build
            // them into the status, but reduce the data file to its basename:
            // the extracted-archive path is server layout and must not reach
            // clients of a server that may run with insecure credentials and
            // no authentication (same policy as DesignCache::LoadFileArchive
            // and the GetStandardFonts catch below).
            // `designCache`: its directory is read each time a status is built
            // — it can be changed at runtime (DesignCache::setDirectory) — and
            // turned into its spellings here (path_root_spellings), which are
            // cut out of the text first.
            std::string FormatExceptionForStatus(const std::exception& e,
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

            UnitsInfo normalize_units(std::string rawUnits)
            {
                UnitsInfo info{};
                if (rawUnits.empty())
                {
                    // Return default "mm" units instead of error to allow client to handle gracefully
                    // This prevents FAILED_PRECONDITION errors for component layers (comp_+_top, comp_+_bot)
                    // that may lack units metadata in ODB++ files
                    info.units = "mm";
                    info.unitsToMm = 1.0;
                    info.ok = true;
                    return info;
                }

                auto u = to_lower_copy(rawUnits);
                if (u == "inch" || u == "inches" || u == "in")
                {
                    info.units = "inch";
                    info.unitsToMm = 25.4;
                    info.ok = true;
                }
                else if (u == "mm" || u == "millimeter" || u == "millimeters")
                {
                    info.units = "mm";
                    info.unitsToMm = 1.0;
                    info.ok = true;
                }
                else if (u == "mil" || u == "mils")
                {
                    info.units = "mil";
                    info.unitsToMm = 0.0254;
                    info.ok = true;
                }
                else if (u == "micron" || u == "microns" || u == "um" || u == "µm")
                {
                    info.units = "micron";
                    info.unitsToMm = 0.001;
                    info.ok = true;
                }
                else
                {
                    info.error = "unsupported units: " + rawUnits;
                }

                return info;
            }

            Odb::Lib::UnitType expected_symbol_unit_type_from_normalized_units(const std::string& normalizedUnits)
            {
                // Contract requires symbol numeric parameters to be in same unit system as feature coordinates.
                auto u = to_lower_copy(normalizedUnits);
                if (u == "mm" || u == "micron")
                {
                    return Odb::Lib::UnitType::Metric;
                }
                if (u == "inch" || u == "mil")
                {
                    return Odb::Lib::UnitType::Imperial;
                }
                return Odb::Lib::UnitType::None;
            }

            // Completeness trailer for the layer-feature streams (contract in
            // service.proto): reports how many records a COMPLETE stream of
            // this layer delivers. Set on every exit after validation — the
            // OK (complete) path, the cancellation paths (best-effort: a
            // cancelled client may not read it) and the truncated INTERNAL
            // path, where it is the client's definitive "this is how many
            // SHOULD have arrived" signal.
            void AddTotalRecordsTrailer(grpc::ServerContext* context, std::uint64_t total)
            {
                context->AddTrailingMetadata("x-total-records", std::to_string(total));
            }

            // M6: spool cache construction — a configured directory wins; the
            // default is a private per-instance directory under the system temp
            // dir (isolated from parallel server/test instances, removed on exit).
            std::unique_ptr<StreamSpoolCache> MakeStreamSpoolCache(const Config::GrpcServiceConfig& config)
            {
                // stream_spool_max_bytes applies in BOTH branches: the
                // private-directory cache previously hardcoded 4 GiB, so
                // changing spool_max_bytes without setting spool_dir —
                // including the documented unlimited sentinel — silently did
                // nothing.
                if (!config.stream_spool_dir.empty())
                {
                    return std::make_unique<StreamSpoolCache>(
                        std::filesystem::path(config.stream_spool_dir), config.stream_spool_max_bytes);
                }
                return std::make_unique<StreamSpoolCache>(config.stream_spool_max_bytes);
            }

            // F9 (PR 609 review): a GetDesignStream burst leaves ~0.4-1.0 GiB
            // of FREED-but-retained glibc arena pages mapped. Measured on
            // 350-41017 (DesignStreamMemoryTests heap diagnostics): live
            // in-use bytes are FLAT across a full 1.34 GB warm replay — the
            // reader does not buffer — while free-but-held arena bytes grow
            // ~0.36 GiB per replay, and malloc_trim(0) collapses RSS by
            // ~0.87 GiB with zero live-byte change. glibc keeps those pages
            // for reuse; on the 10 GiB pod the retention eats serve headroom
            // for nothing. Return the pages when the burst ends (all exits,
            // via RAII; POSIX/glibc-only, no-op elsewhere).
            class StreamHeapTrimGuard
            {
            public:
                ~StreamHeapTrimGuard()
                {
#if defined(__GLIBC__)
                    malloc_trim(0);
#endif
                }
            };

        }


        OdbDesignServiceImpl::OdbDesignServiceImpl(std::shared_ptr<Odb::Lib::App::DesignCache> cache,
            std::shared_ptr<Config::GrpcServiceConfig> config)
            : m_designCache(std::move(cache)),
              m_config(config ? config : Config::GrpcServiceConfig::CreateDefault()),
              m_streamSpool(MakeStreamSpoolCache(*m_config))
        {
            m_streamOptions.featureBatchSize = static_cast<std::size_t>(
                m_config->design_stream_feature_batch_size);
        }

        grpc::Status OdbDesignServiceImpl::GetDesign(
            grpc::ServerContext *context,
            const Odb::Grpc::GetDesignRequest *request,
            Odb::Lib::Protobuf::ProductModel::Design *response)
        {
            try
            {
                const auto& designName = request->design_name();
                // Normalized collections (nets/components/packages/parts + ByName maps)
                // are omitted unless explicitly requested: they duplicate fileModel
                // data clients actually read and dominate the payload.
                const auto includeNormalizedLists = request->include_normalized_lists();
                loginfo("[ConnTrace] GetDesign start: design_name=\"" + designName +
                    "\" include_normalized_lists=" + (includeNormalizedLists ? "true" : "false") + "\"");

                // M1.4 fast path: when the serialized-response cache is warm,
                // fill the response from cached wire bytes with a single
                // parse — zero ProductModel-to-proto conversions. (The sync
                // gRPC API serializes `response` itself after this handler
                // returns, so raw bytes cannot be handed to the framework
                // directly; parsing the cached buffer replaces the full tree
                // build + deep copy and is still a strict win.)
                std::string cachedBytes;
                if (!includeNormalizedLists && m_designCache->TryGetDesignBytes(designName, cachedBytes))
                {
                    // Budget enforced on the warm path too: the payload was
                    // serialized under the budget active at pre-serialization
                    // time; if the budget has since been lowered, parsing
                    // these bytes would allocate the exact protobuf tree the
                    // guard exists to prevent. Skip to the cold path, whose
                    // guard rejects over-budget designs.
                    const auto warmBudget = m_designCache->getMonolithicWireBudget();
                    if (warmBudget != 0 && cachedBytes.size() > warmBudget)
                    {
                        loginfo("[ConnTrace] GetDesign cached payload over current budget: design_name=\"" +
                            designName + "\" cachedBytes=" + std::to_string(cachedBytes.size()) +
                            " budget=" + std::to_string(warmBudget) + "; using cold path");
                    }
                    else if (response->ParseFromString(cachedBytes))
                    {
                        loginfo("[ConnTrace] GetDesign ok (cached bytes): design_name=\"" + designName +
                            "\" approx_bytes=" + std::to_string(response->ByteSizeLong()));
                        return grpc::Status::OK;
                    }
                    else
                    {
                        // Corrupt cached bytes: never serve an empty/partial
                        // message as OK. Log, clear the partially-merged message,
                        // and fall through to the cold path below (the poisoned
                        // payload is dropped by the next invalidation).
                        logerror("Cached design bytes failed to parse for \"" + designName +
                            "\"; falling back to full load");
                        response->Clear();
                    }
                }

                const auto design = m_designCache->GetDesign(designName);
                if (design == nullptr)
                {
                    return {grpc::StatusCode::NOT_FOUND, "Design not found: " + designName};
                }

                // M6 hard guard: a design whose estimated serialized size
                // exceeds the monolithic serve budget must not have its
                // protobuf tree built here — that build (plus the serialized
                // copy) is the 10 GiB-pod OOM. Clean error instead of a pod
                // kill; the chunked GetDesignStream RPC serves these designs.
                // (Cached bytes served above are for designs pre-serialized
                // under this same budget, so they cannot be over it.)
                const auto monolithicBudget = m_designCache->getMonolithicWireBudget();
                if (monolithicBudget != 0 &&
                    design->EstimateWireSizeBytes(includeNormalizedLists) > monolithicBudget)
                {
                    return {grpc::StatusCode::RESOURCE_EXHAUSTED,
                        "Design \"" + designName + "\" exceeds the monolithic GetDesign serve budget (" +
                        std::to_string(monolithicBudget) + " estimated wire bytes); use the GetDesignStream RPC"};
                }

                // Cold path: serialize directly for this one response (the
                // status-quo cost — exactly one tree build, on this thread).
                // Cache population happens ONLY on the background
                // pre-serialization worker scheduled at load completion —
                // populating here as well meant two threads deep-building
                // the full protobuf tree concurrently, which thrashed memory
                // on large designs. The worker may land while we convert;
                // either way the next request takes the cached-bytes path.
                //
                // include_normalized_lists responses are always served cold (the
                // pre-serialization worker caches only the default pruned flavor),
                // so opting in pays the full tree build per request.
                *response = *(design->to_protobuf(includeNormalizedLists));

                loginfo("[ConnTrace] GetDesign ok: design_name=\"" + request->design_name() +
                    "\" approx_bytes=" + std::to_string(response->ByteSizeLong()));

                // Log component height data in gRPC response for traced components
                if (response->has_filemodel())
                {
                    const auto& fileModel = response->filemodel();
                    for (const auto& kvStep : fileModel.stepsbyname())
                    {
                        const auto& step = kvStep.second;
                        for (const auto& kvLayer : step.layersbyname())
                        {
                            const auto& layer = kvLayer.second;
                            if (layer.has_components())
                            {
                                const auto& componentsFile = layer.components();
                                std::vector<std::string> attributeNames;
                                for (const auto& attrName : componentsFile.attributenames())
                                {
                                    attributeNames.push_back(attrName);
                                }

                                for (const auto& compRecord : componentsFile.componentrecords())
                                {
                                    std::map<std::string, std::string> lookupTable;
                                    for (const auto& kv : compRecord.attributelookuptable())
                                    {
                                        lookupTable[kv.first] = kv.second;
                                    }

									Odb::Lib::FileModel::Design::ComponentHeightTracer::instance().logGrpcResponse(
                                        compRecord.compname(),
                                        compRecord.pkgref(),
                                        lookupTable,
                                        attributeNames);
                                }
                            }
                        }
                    }
                }

                return grpc::Status::OK;
            }
            catch (const std::exception &e)
            {
                std::string error = "Internal server error: " + FormatExceptionForStatus(e, m_designCache);
                return {grpc::StatusCode::INTERNAL, error};
            }
        }

        grpc::Status OdbDesignServiceImpl::GetDesignStream(
            grpc::ServerContext* context,
            const Odb::Grpc::GetDesignRequest* request,
            grpc::ServerWriter<Odb::Grpc::DesignChunk>* writer)
        {
            try
            {
                // Return the burst's freed arena pages on every exit (see
                // StreamHeapTrimGuard — F9 root-cause fix).
                const StreamHeapTrimGuard heapTrimOnExit;

                const auto& designName = request->design_name();
                const auto includeNormalizedLists = request->include_normalized_lists();
                loginfo("[ConnTrace] GetDesignStream start: design_name=\"" + designName +
                    "\" include_normalized_lists=" + (includeNormalizedLists ? "true" : "false"));

                if (!m_config->enable_design_streaming)
                {
                    return {grpc::StatusCode::UNIMPLEMENTED, "Design streaming is not enabled"};
                }

                // Read the response generation BEFORE fetching the design:
                // an invalidation landing between the fetch and the
                // generation read would otherwise hand the cold fill a
                // stale Design published under the NEW generation — the
                // commit-time re-check below compares against
                // generationAtStart, so it cannot catch a bump that predates
                // its read. Reading first makes any invalidation in the
                // window abort the publish: the safe direction (the
                // streaming client still gets its content; the next request
                // refills).
                const auto generationAtStart = m_designCache->GetResponseGeneration(designName);

                // Resolve the design (parse + product-model build; the parse
                // fits the pod budget by design — it is the monolithic
                // serialization this RPC replaces that does not).
                const auto design = m_designCache->GetDesign(designName);
                if (design == nullptr)
                {
                    return {grpc::StatusCode::NOT_FOUND, "Design not found: " + designName};
                }

                // Warm spool (default flavour only — the normalized flavour is
                // never cached, mirroring the monolithic response cache).
                // Identity is (design name, response-cache generation); a
                // generation bump (re-upload/invalidation/eviction) drops it.
                if (!includeNormalizedLists)
                {
                    const auto generation = m_designCache->GetResponseGeneration(designName);
                    StreamSpoolCache::Reader reader;
                    if (m_streamSpool->TryOpenReader(designName, generation, reader))
                    {
                        Odb::Grpc::DesignChunk chunk;
                        while (reader.Next(chunk))
                        {
                            if (context->IsCancelled())
                            {
                                loginfo("[ConnTrace] GetDesignStream client_disconnected (warm): design_name=\"" +
                                    designName + "\" records=" + std::to_string(reader.RecordsRead()));
                                return grpc::Status::OK;
                            }
                            if (!writer->Write(chunk))
                            {
                                // Truncation without a cancelling client must
                                // not end in a clean OK trailer — chunk count
                                // is the only completion signal M6.4 clients
                                // have (see the cold path below).
                                logerror("[ConnTrace] GetDesignStream write failed (warm): design_name=\"" +
                                    designName + "\" records=" + std::to_string(reader.RecordsRead()));
                                return {grpc::StatusCode::INTERNAL,
                                    "Internal server error: GetDesignStream write failed (warm, truncated)"};
                            }
                            chunk.Clear();
                        }
                        if (reader.Failed() || reader.Truncated())
                        {
                            // Read error, OR a clean EOF short of the committed
                            // record count (truncation at a record boundary /
                            // emptied file — framing alone cannot distinguish
                            // that from a legitimate end-of-spool): either way
                            // the client would get a clean trailer after a
                            // partial chunk sequence. INTERNAL, and drop the
                            // damaged spool.
                            logerror("[ConnTrace] GetDesignStream spool read failed: design_name=\"" + designName +
                                "\" failed=" + (reader.Failed() ? "true" : "false") +
                                " recordsRead=" + std::to_string(reader.RecordsRead()) +
                                " recordsExpected=" + std::to_string(reader.ExpectedRecords()));
                            m_streamSpool->Drop(designName);
                            return {grpc::StatusCode::INTERNAL,
                                "Internal server error: cached stream spool read failure (truncated)"};
                        }
                        loginfo("[ConnTrace] GetDesignStream ok (warm spool): design_name=\"" + designName +
                            "\" records=" + std::to_string(reader.RecordsRead()));
                        return grpc::Status::OK;
                    }
                }

                // Cold fill: walk the product model chunk-by-chunk. Over-budget
                // designs (the ones this RPC exists for) tee every chunk to the
                // disk spool while writing it to the wire, so the NEXT request
                // is served warm from page cache with no product-model walk.
                const auto monolithicBudget = m_designCache->getMonolithicWireBudget();
                const bool overBudget = monolithicBudget != 0 &&
                    design->EstimateWireSizeBytes(/*includeNormalizedLists=*/false) > monolithicBudget;

                // Spool outcome for the done-log, tracked at each transition
                // so the label reports what actually happened. The previous
                // expression printed "spool=aborted" for normalized-flavour
                // requests (no spool write is ever attempted for them) and
                // "spool=committed" for fills that aborted on client
                // cancellation or a generation bump.
                enum class SpoolOutcome { NoneAttempted, OpenFailed, Aborted, Committed };
                auto spoolOutcome = SpoolOutcome::NoneAttempted;

                StreamSpoolCache::Writer spoolWriter;
                bool spooling = false;
                if (!includeNormalizedLists && overBudget)
                {
                    spooling = m_streamSpool->BeginWrite(designName, generationAtStart, spoolWriter);
                    // An active fill publishes only on full success; Aborted
                    // is the default until Commit() says otherwise.
                    spoolOutcome = spooling ? SpoolOutcome::Aborted : SpoolOutcome::OpenFailed;
                }

                DesignStreamWalker::Stats stats;
                const auto sink = [&](const Odb::Grpc::DesignChunk& chunk) -> bool
                {
                    if (context->IsCancelled())
                    {
                        return false;
                    }
                    if (!writer->Write(chunk))
                    {
                        return false;
                    }
                    if (spooling && !spoolWriter.Append(chunk))
                    {
                        // The wire response is unaffected by spool I/O trouble
                        // (disk full, etc.): drop the spool, keep streaming.
                        logerror("[ConnTrace] GetDesignStream spool append failed; continuing without spool");
                        spoolWriter.Abort();
                        spooling = false;
                    }
                    return true;
                };

                const bool completed = DesignStreamWalker::Walk(
                    *design, includeNormalizedLists, m_streamOptions, sink, &stats);

                if (spooling)
                {
                    // Publish only a complete, still-current fill: an aborted
                    // walk (client gone) or an invalidation that raced the fill
                    // (generation bumped) must not poison the warm path.
                    const bool generationUnchanged =
                        m_designCache->GetResponseGeneration(designName) == generationAtStart;
                    if (completed && generationUnchanged)
                    {
                        // Commit() reports whether the spool was actually
                        // published: a flush/close failure (ENOSPC surfacing
                        // at flush time) deletes the incomplete file instead.
                        spoolOutcome = spoolWriter.Commit()
                            ? SpoolOutcome::Committed
                            : SpoolOutcome::Aborted;
                    }
                    else
                    {
                        spoolWriter.Abort();
                    }
                }

                const char* spoolLabel =
                    spoolOutcome == SpoolOutcome::Committed ? " spool=committed" :
                    spoolOutcome == SpoolOutcome::Aborted ? " spool=aborted" :
                    spoolOutcome == SpoolOutcome::OpenFailed ? " spool=open-failed" : "";
                loginfo("[ConnTrace] GetDesignStream done: design_name=\"" + designName +
                    "\" completed=" + (completed ? "true" : "false") +
                    " chunks=" + std::to_string(stats.chunks) +
                    " wire_bytes=" + std::to_string(stats.wireBytes) +
                    spoolLabel);

                if (!completed && !context->IsCancelled())
                {
                    // The sink aborted for a reason other than client
                    // cancellation (writer->Write failed — e.g. flow control
                    // or a broken connection without a propagated cancel).
                    // Returning OK here would hand the client a clean trailer
                    // after a truncated chunk sequence, and the chunk count is
                    // the only completion signal M6.4 clients have.
                    logerror("[ConnTrace] GetDesignStream write failed (cold): design_name=\"" + designName +
                        "\" chunks=" + std::to_string(stats.chunks));
                    return {grpc::StatusCode::INTERNAL,
                        "Internal server error: GetDesignStream write failed (cold, truncated)"};
                }
                return grpc::Status::OK;
            }
            catch (const std::exception& e)
            {
                std::string error = "Internal server error: " + FormatExceptionForStatus(e, m_designCache);
                return {grpc::StatusCode::INTERNAL, error};
            }
        }

        grpc::Status OdbDesignServiceImpl::GetLayerFeaturesStream(
            grpc::ServerContext *context,
            const Odb::Grpc::GetLayerFeaturesRequest *request,
            grpc::ServerWriter<Odb::Lib::Protobuf::FeaturesFile::FeatureRecord> *writer)
        {
            try
            {
                loginfo("[ConnTrace] GetLayerFeaturesStream start: design=\"" + request->design_name() +
                    "\" step=\"" + request->step_name() + "\" layer=\"" + request->layer_name() + "\"");
                const auto fileArchive = m_designCache->GetFileArchive(request->design_name());
                if (fileArchive == nullptr)
                {
                    return {grpc::StatusCode::NOT_FOUND, "Design not found: " + request->design_name()};
                }

                const auto pStep = fileArchive->GetStepDirectory(request->step_name());
                if (pStep == nullptr)
                {
                    return {grpc::StatusCode::NOT_FOUND, "Step not found: " + request->step_name()};
                }

                const auto pLayersByName = pStep->GetLayersByName();
                const auto layerIt = pLayersByName.find(request->layer_name());
                if (layerIt == pLayersByName.end())
                {
                    return {grpc::StatusCode::NOT_FOUND, "Layer not found: " + request->layer_name()};
                }

                const auto &featuresFile = layerIt->second->GetFeaturesFile();
                const auto &featureRecords = featuresFile.GetFeatureRecords();

                // Completeness contract (service.proto): pre-count the records
                // a COMPLETE stream delivers (cheap pass, no serialization) so
                // the "x-total-records" trailer is exact on every exit,
                // including the truncated-INTERNAL path where the client
                // learns how many SHOULD have arrived. A defensive
                // to_protobuf() failure decrements the count — that record is
                // never emitted on any run.
                std::uint64_t totalToSend = 0;
                for (const auto &featureRecord : featureRecords)
                {
                    if (featureRecord)
                        ++totalToSend;
                }

                // Reuse a single protobuf message instance to avoid per-iteration heap allocations.
                Odb::Lib::Protobuf::FeaturesFile::FeatureRecord featureRecordMsg;

                size_t sentCount = 0;
                for (const auto &featureRecord : featureRecords)
                {
                    if (!featureRecord)
                        continue;

                    // Populate reused message: obtain per-feature proto and swap into reusable instance.
                    auto pFeatureRecordMsg = featureRecord->to_protobuf();
                    if (pFeatureRecordMsg != nullptr)
                    {
                        featureRecordMsg.Swap(pFeatureRecordMsg.get()); // Efficient move of fields.
                    }
                    else
                    {
                        --totalToSend; // conversion failed: never emits on any run
                        continue; // Skip if conversion failed or returned nullptr.
                    }

                    if (!writer->Write(featureRecordMsg))
                    {
                        // Fail loud (Option A): a write failure the transport
                        // did NOT attribute to this client's cancellation
                        // truncates the stream — mirror GetDesignStream and
                        // end INTERNAL with the sent count; returning OK here
                        // would hand a still-connected client a clean trailer
                        // over a truncated record sequence. A cancel observed
                        // at the failure is not a server error (GetDesignStream
                        // semantics): return OK and let the client-side
                        // CANCELLED speak.
                        if (context->IsCancelled())
                        {
                            loginfo("[ConnTrace] GetLayerFeaturesStream client_cancelled: design=\"" + request->design_name() +
                                "\" step=\"" + request->step_name() + "\" layer=\"" + request->layer_name() +
                                "\" sent=" + std::to_string(sentCount));
                            AddTotalRecordsTrailer(context, totalToSend);
                            return grpc::Status::OK;
                        }
                        logerror("[ConnTrace] GetLayerFeaturesStream write failed: design=\"" + request->design_name() +
                            "\" step=\"" + request->step_name() + "\" layer=\"" + request->layer_name() +
                            "\" sent=" + std::to_string(sentCount) + " total=" + std::to_string(totalToSend));
                        AddTotalRecordsTrailer(context, totalToSend);
                        return {grpc::StatusCode::INTERNAL,
                            "layer-feature stream write failed after " + std::to_string(sentCount) +
                            " of " + std::to_string(totalToSend) + " records"};
                    }

                    ++sentCount;

                    // Clear for reuse while retaining allocated capacity.
                    featureRecordMsg.Clear();
                }

                loginfo("[ConnTrace] GetLayerFeaturesStream done: design=\"" + request->design_name() +
                    "\" step=\"" + request->step_name() + "\" layer=\"" + request->layer_name() +
                    "\" sent=" + std::to_string(sentCount));
                AddTotalRecordsTrailer(context, totalToSend);
                return grpc::Status::OK;
            }
            catch (const std::exception &e)
            {
                std::string error = "Internal server error: " + FormatExceptionForStatus(e, m_designCache);
                return {grpc::StatusCode::INTERNAL, error};
            }
        }

        grpc::Status OdbDesignServiceImpl::GetLayerFeaturesBatchStream(
            grpc::ServerContext *context,
            const Odb::Grpc::GetLayerFeaturesRequest *request,
            grpc::ServerWriter<Odb::Grpc::FeatureRecordBatch> *writer)
        {
            try
            {
                loginfo("[ConnTrace] GetLayerFeaturesBatchStream start: design=\"" + request->design_name() +
                    "\" step=\"" + request->step_name() + "\" layer=\"" + request->layer_name() + "\"");
                // Feature flag check: return UNIMPLEMENTED if batch streaming is disabled
                if (!m_config->enable_batch_streaming)
                {
                    loginfo("[ConnTrace] GetLayerFeaturesBatchStream disabled: returning UNIMPLEMENTED");
                    return {grpc::StatusCode::UNIMPLEMENTED, "Batch streaming is not enabled"};
                }

                // Reuse validation logic from GetLayerFeaturesStream
                const auto fileArchive = m_designCache->GetFileArchive(request->design_name());
                if (fileArchive == nullptr)
                {
                    return {grpc::StatusCode::NOT_FOUND, "Design not found: " + request->design_name()};
                }

                const auto pStep = fileArchive->GetStepDirectory(request->step_name());
                if (pStep == nullptr)
                {
                    return {grpc::StatusCode::NOT_FOUND, "Step not found: " + request->step_name()};
                }

                const auto pLayersByName = pStep->GetLayersByName();
                const auto layerIt = pLayersByName.find(request->layer_name());
                if (layerIt == pLayersByName.end())
                {
                    return {grpc::StatusCode::NOT_FOUND, "Layer not found: " + request->layer_name()};
                }

                const auto &featuresFile = layerIt->second->GetFeaturesFile();
                const auto &featureRecords = featuresFile.GetFeatureRecords();

                // Completeness contract (service.proto): pre-count the records
                // a COMPLETE stream delivers so the "x-total-records" trailer
                // and the FINAL batch's total_records are exact on every
                // exit — including the truncated-INTERNAL path, where they
                // tell the client how many SHOULD have arrived. A defensive
                // to_protobuf() failure does NOT decrement: it fails the
                // stream INTERNAL below, because already-written batches
                // snapshotted this total and decrementing would break the
                // completeness contract mid-stream.
                std::uint64_t totalToSend = 0;
                for (const auto &featureRecord : featureRecords)
                {
                    if (featureRecord)
                        ++totalToSend;
                }

                // Reuse a single protobuf message instance to avoid per-iteration heap allocations.
                Odb::Lib::Protobuf::FeaturesFile::FeatureRecord featureRecordMsg;
                Odb::Grpc::FeatureRecordBatch batch;

                const int batchSize = m_config->batch_size;
                int currentBatchCount = 0;
                size_t batchesSent = 0;
                size_t featuresSent = 0;

                for (const auto &featureRecord : featureRecords)
                {
                    // Check for cancellation (truncation exit: trailer is
                    // best-effort — a cancelled client may not receive it)
                    if (context->IsCancelled())
                    {
                        AddTotalRecordsTrailer(context, totalToSend);
                        return {grpc::StatusCode::CANCELLED, "Request cancelled"};
                    }

                    if (!featureRecord)
                        continue;

                    // Populate reused message: obtain per-feature proto and swap into reusable instance.
                    auto pFeatureRecordMsg = featureRecord->to_protobuf();
                    if (pFeatureRecordMsg != nullptr)
                    {
                        featureRecordMsg.Swap(pFeatureRecordMsg.get()); // Efficient move of fields.
                    }
                    else
                    {
                        // Fail loud (Option A): a conversion failure is a
                        // data-integrity anomaly, and silently decrementing
                        // totalToSend here would invalidate the totals that
                        // ALREADY-WRITTEN batches snapshotted (each batch
                        // carries the whole-stream total at its write time),
                        // breaking sum(received) == last_batch.total_records
                        // == x-total-records on what would otherwise end as a
                        // complete OK stream. Ending INTERNAL keeps the
                        // completeness contract scoped to complete OK streams.
                        logerror("[ConnTrace] GetLayerFeaturesBatchStream to_protobuf failed: design=\"" + request->design_name() +
                            "\" step=\"" + request->step_name() + "\" layer=\"" + request->layer_name() +
                            "\" batches=" + std::to_string(batchesSent) + " features=" + std::to_string(featuresSent));
                        AddTotalRecordsTrailer(context, totalToSend);
                        return {grpc::StatusCode::INTERNAL,
                            "layer-feature batch stream record conversion failed after " +
                            std::to_string(featuresSent) + " of " + std::to_string(totalToSend) + " records"};
                    }

                    // Add feature to current batch
                    batch.add_features()->CopyFrom(featureRecordMsg);
                    currentBatchCount++;
                    featuresSent++;

                    // Clear for reuse while retaining allocated capacity.
                    featureRecordMsg.Clear();

                    // Send batch when it reaches the configured size
                    if (currentBatchCount >= batchSize)
                    {
                        // Check for cancellation before writing
                        if (context->IsCancelled())
                        {
                            AddTotalRecordsTrailer(context, totalToSend);
                            return {grpc::StatusCode::CANCELLED, "Request cancelled"};
                        }

                        // Completeness contract: EVERY batch carries the
                        // whole-stream record total — including full batches
                        // written in-loop, because when the layer's record
                        // count is an exact multiple of the batch size the
                        // stream ENDS on a full batch and the final-partial
                        // branch never runs. The last batch a client receives
                        // must always carry the total.
                        batch.set_total_records(totalToSend);

                        if (!writer->Write(batch))
                        {
                            // Fail loud (Option A): a write failure the
                            // transport did NOT attribute to this client's
                            // cancellation truncates the stream — mirror
                            // GetDesignStream and end INTERNAL with the
                            // delivered-of-total counts; returning OK here
                            // would hand a still-connected client a clean
                            // trailer over a truncated batch sequence. A
                            // cancel observed at the failure is not a server
                            // error (GetDesignStream semantics): return OK
                            // and let the client-side CANCELLED speak.
                            const auto delivered = featuresSent - static_cast<size_t>(currentBatchCount);
                            if (context->IsCancelled())
                            {
                                loginfo("[ConnTrace] GetLayerFeaturesBatchStream client_cancelled: design=\"" + request->design_name() +
                                    "\" step=\"" + request->step_name() + "\" layer=\"" + request->layer_name() +
                                    "\" batches=" + std::to_string(batchesSent) + " features=" + std::to_string(delivered));
                                AddTotalRecordsTrailer(context, totalToSend);
                                return grpc::Status::OK;
                            }
                            logerror("[ConnTrace] GetLayerFeaturesBatchStream write failed: design=\"" + request->design_name() +
                                "\" step=\"" + request->step_name() + "\" layer=\"" + request->layer_name() +
                                "\" batches=" + std::to_string(batchesSent) + " features=" + std::to_string(delivered) +
                                " total=" + std::to_string(totalToSend));
                            AddTotalRecordsTrailer(context, totalToSend);
                            return {grpc::StatusCode::INTERNAL,
                                "layer-feature batch stream write failed after " + std::to_string(delivered) +
                                " of " + std::to_string(totalToSend) + " records (" +
                                std::to_string(batchesSent) + " complete batches sent)"};
                        }
                        batchesSent++;
                        batch.Clear();
                        currentBatchCount = 0;
                    }
                }

                // Send final batch if there are remaining features
                if (currentBatchCount > 0)
                {
                    // Check for cancellation before writing final batch
                    if (context->IsCancelled())
                    {
                        AddTotalRecordsTrailer(context, totalToSend);
                        return {grpc::StatusCode::CANCELLED, "Request cancelled"};
                    }

                    // Completeness contract: the final (partial) batch also
                    // carries the whole-stream record total.
                    batch.set_total_records(totalToSend);

                    if (!writer->Write(batch))
                    {
                        // Fail loud: same contract as the full-batch write
                        // failure above.
                        const auto delivered = featuresSent - static_cast<size_t>(currentBatchCount);
                        if (context->IsCancelled())
                        {
                            loginfo("[ConnTrace] GetLayerFeaturesBatchStream client_cancelled(final): design=\"" + request->design_name() +
                                "\" step=\"" + request->step_name() + "\" layer=\"" + request->layer_name() +
                                "\" batches=" + std::to_string(batchesSent) + " features=" + std::to_string(delivered));
                            AddTotalRecordsTrailer(context, totalToSend);
                            return grpc::Status::OK;
                        }
                        logerror("[ConnTrace] GetLayerFeaturesBatchStream write failed(final): design=\"" + request->design_name() +
                            "\" step=\"" + request->step_name() + "\" layer=\"" + request->layer_name() +
                            "\" batches=" + std::to_string(batchesSent) + " features=" + std::to_string(delivered) +
                            " total=" + std::to_string(totalToSend));
                        AddTotalRecordsTrailer(context, totalToSend);
                        return {grpc::StatusCode::INTERNAL,
                            "layer-feature batch stream write failed after " + std::to_string(delivered) +
                            " of " + std::to_string(totalToSend) + " records (final batch, " +
                            std::to_string(batchesSent) + " complete batches sent)"};
                    }
                    batchesSent++;
                }

                // Stream completion is indicated by normal gRPC end-of-stream semantics
                loginfo("[ConnTrace] GetLayerFeaturesBatchStream done: design=\"" + request->design_name() +
                    "\" step=\"" + request->step_name() + "\" layer=\"" + request->layer_name() +
                    "\" batches=" + std::to_string(batchesSent) + " features=" + std::to_string(featuresSent) +
                    " batch_size=" + std::to_string(batchSize));
                AddTotalRecordsTrailer(context, totalToSend);
                return grpc::Status::OK;
            }
            catch (const std::exception &e)
            {
                std::string error = "Internal server error: " + FormatExceptionForStatus(e, m_designCache);
                return {grpc::StatusCode::INTERNAL, error};
            }
        }

        grpc::Status OdbDesignServiceImpl::GetLayerSymbols(
            grpc::ServerContext* context,
            const Odb::Grpc::GetLayerSymbolsRequest* request,
            Odb::Grpc::GetLayerSymbolsResponse* response)
        {
            try
            {
                loginfo("[ConnTrace] GetLayerSymbols start: design=\"" + request->design_name() +
                    "\" step=\"" + request->step_name() + "\" layer=\"" + request->layer_name() + "\"");
                const auto fileArchive = m_designCache->GetFileArchive(request->design_name());
                if (fileArchive == nullptr)
                {
                    return { grpc::StatusCode::NOT_FOUND, "Design not found" };
                }

                const auto pStep = fileArchive->GetStepDirectory(request->step_name());
                if (pStep == nullptr)
                {
                    return { grpc::StatusCode::NOT_FOUND, "Step not found" };
                }

                const auto& layersByName = pStep->GetLayersByName();
                const auto layerIt = layersByName.find(request->layer_name());
                if (layerIt == layersByName.end())
                {
                    return { grpc::StatusCode::NOT_FOUND, "Layer not found" };
                }

                const auto& featuresFile = layerIt->second->GetFeaturesFile();
                auto unitsInfo = normalize_units(featuresFile.GetUnits());
                if (!unitsInfo.ok)
                {
                    return { grpc::StatusCode::FAILED_PRECONDITION, unitsInfo.error };
                }

                response->set_sym_num_base(0);
                response->set_units(unitsInfo.units);
                response->set_units_to_mm(unitsInfo.unitsToMm);

                loginfo("[ConnTrace] GetLayerSymbols units: layer=\"" + request->layer_name() + "\" units=\"" +
                    unitsInfo.units + "\" units_to_mm=" + std::to_string(unitsInfo.unitsToMm));

                const auto symbols = Odb::Lib::FileModel::Design::collect_symbols(featuresFile);
                const auto& featureRecords = featuresFile.GetFeatureRecords();

                // Strict contract enforcement (S2): symbol unit types must match the layer units.
                const auto expectedSymbolUnitType = expected_symbol_unit_type_from_normalized_units(unitsInfo.units);
                int metricCount = 0;
                int imperialCount = 0;
                int noneCount = 0;
                for (const auto& sym : symbols)
                {
                    if (!sym) continue;
                    switch (sym->GetUnitType())
                    {
                    case Odb::Lib::UnitType::Metric: metricCount++; break;
                    case Odb::Lib::UnitType::Imperial: imperialCount++; break;
                    case Odb::Lib::UnitType::None: noneCount++; break;
                    }
                }

                const bool hasMixedSymbolUnitTypes = metricCount > 0 && imperialCount > 0;
                // Spec: if the symbol record omits its unit, it inherits the enclosing features file unit system.
                // So UnitType::None is treated as compatible with the layer units.
                const bool hasMismatchVsLayerUnits =
                    (expectedSymbolUnitType == Odb::Lib::UnitType::Metric && imperialCount > 0) ||
                    (expectedSymbolUnitType == Odb::Lib::UnitType::Imperial && metricCount > 0);

                if (hasMixedSymbolUnitTypes || hasMismatchVsLayerUnits)
                {
                    std::string msg =
                        "symbol UnitType mismatch vs layer units (strict): layer_units=" + unitsInfo.units +
                        ", symbol_counts(metric=" + std::to_string(metricCount) +
                        ", imperial=" + std::to_string(imperialCount) +
                        ", none=" + std::to_string(noneCount) + ")";
                    return { grpc::StatusCode::FAILED_PRECONDITION, msg };
                }

                // Sanity check: limit symbol indices to avoid excessive memory allocation or logic errors due to invalid/corrupted data.
                // 10,000,000 is chosen as a very high upper bound, far exceeding any realistic symbol count in production designs.
                // If a valid symbol index exceeds this limit, it will be ignored, which may cause rendering or data issues.
                // Adjust this value with caution and ensure all code using symbol indices is reviewed if changed.
                constexpr int kMaxReasonableIndex = 10'000'000;
                int maxSymRef = -1;
                // Single pass to validate pad contracts and capture the max referenced symbol id without extra traversals.
                for (const auto& fr : featureRecords)
                {
                    if (!fr) continue;

                    // Strict contract enforcement (S1): Pads must reference symbols via FeatureRecord.sym_num.
                    if (fr->type == Odb::Lib::FileModel::Design::FeaturesFile::FeatureRecord::Type::Pad &&
                        fr->apt_def_symbol_num >= 0 && fr->sym_num != fr->apt_def_symbol_num)
                    {
                        return { grpc::StatusCode::FAILED_PRECONDITION, "pad sym_num does not match apt_def_symbol_num (contract violation)" };
                    }

                    if (fr->sym_num >= 0 && fr->sym_num < kMaxReasonableIndex)
                    {
                        maxSymRef = std::max(maxSymRef, fr->sym_num);
                    }
                    if (fr->apt_def_symbol_num >= 0 && fr->apt_def_symbol_num < kMaxReasonableIndex)
                    {
                        maxSymRef = std::max(maxSymRef, fr->apt_def_symbol_num);
                    }
                }

                int resultSize = maxSymRef + 1;
                if (resultSize < 0) resultSize = 0;

                std::vector<std::shared_ptr<Odb::Lib::FileModel::Design::SymbolName>> ordered(static_cast<size_t>(resultSize), nullptr);

                // Ordering strategy:
                // 1) Place symbols that declare explicit indices; keep the first occurrence on duplicates.
                // 2) Fill remaining gaps with symbols lacking indices in deterministic input order.
                // This preserves stable ordering for callers that rely on sym_num alignment.
                int maxIndex = -1;
                for (const auto& sym : symbols)
                {
                    if (!sym) continue;
                    const auto idx = sym->GetIndex();
                    maxIndex = std::max(maxIndex, idx);
                    if (idx < 0) continue;
                    const auto idxSize = static_cast<size_t>(idx);
                    if (idx >= static_cast<int>(ordered.size()))
                    {
                        ordered.resize(idxSize + 1, nullptr);
                    }
                    if (!ordered[idxSize])
                    {
                        ordered[idxSize] = sym;
                    }
                }

                // Then, fill remaining slots with symbols lacking indices in deterministic order.
                // Precompute available slots for O(n) filling instead of O(n²) linear search.
                std::vector<size_t> availableSlots;
                for (size_t i = 0; i < ordered.size(); ++i)
                {
                    if (!ordered[i])
                    {
                        availableSlots.push_back(i);
                    }
                }
                size_t slotIdx = 0;
                for (const auto& sym : symbols)
                {
                    if (!sym) continue;
                    if (sym->GetIndex() >= 0) continue;

                    if (slotIdx < availableSlots.size())
                    {
                        ordered[availableSlots[slotIdx]] = sym;
                        ++slotIdx;
                    }
                    else
                    {
                        ordered.push_back(sym);
                    }
                }

                // Pad to cover all referenced sym_num values.
                const int requiredSize = std::max(maxSymRef, maxIndex) + 1;
                if (requiredSize > static_cast<int>(ordered.size()))
                {
                    ordered.resize(static_cast<size_t>(requiredSize), nullptr);
                }

                Odb::Lib::Protobuf::SymbolName placeholder;
                placeholder.set_name("");
                placeholder.set_unittype(Odb::Lib::Protobuf::UnitType::None);

                for (const auto& sym : ordered)
                {
                    if (sym)
                    {
                        auto pb = sym->to_protobuf();
                        if (pb && pb->unittype() == Odb::Lib::Protobuf::UnitType::None)
                        {
                            pb->set_unittype(static_cast<Odb::Lib::Protobuf::UnitType>(expectedSymbolUnitType));
                        }
                        response->add_symbol_names()->CopyFrom(*pb);
                    }
                    else
                    {
                        response->add_symbol_names()->CopyFrom(placeholder);
                    }
                }

                loginfo("[ConnTrace] GetLayerSymbols done: design=\"" + request->design_name() +
                    "\" step=\"" + request->step_name() + "\" layer=\"" + request->layer_name() +
                    "\" symbol_names=" + std::to_string(response->symbol_names_size()));

                return grpc::Status::OK;
            }
            catch (const std::exception& e)
            {
                // Through the same formatter as every other handler: a raw
                // what() can carry the extracted archive's path.
                std::string error = "Internal server error: " + FormatExceptionForStatus(e, m_designCache);
                return { grpc::StatusCode::INTERNAL, error };
            }
        }

        grpc::Status OdbDesignServiceImpl::GetStandardFonts(
            grpc::ServerContext *context,
            const Odb::Grpc::GetStandardFontsRequest *request,
            Odb::Lib::Protobuf::StandardFontsFile *response)
        {
            try
            {
                loginfo("[ConnTrace] GetStandardFonts start: design_name=\"" + request->design_name() + "\"");

                const auto fileArchive = m_designCache->GetFileArchive(request->design_name());
                if (fileArchive == nullptr)
                {
                    return {grpc::StatusCode::NOT_FOUND, "Design not found: " + request->design_name()};
                }

                auto fontsFilePb = fileArchive->GetStandardFontsFile().to_protobuf();
                if (fontsFilePb == nullptr)
                {
                    return {grpc::StatusCode::INTERNAL, "Failed to serialize standard fonts file"};
                }
                response->CopyFrom(*fontsFilePb);

                loginfo("[ConnTrace] GetStandardFonts done: design_name=\"" + request->design_name() +
                    "\" characters=" + std::to_string(response->m_characterblocks_size()));

                return grpc::Status::OK;
            }
            catch (const std::exception &e)
            {
                // Log the full details server-side only: e.what() can embed
                // filesystem paths, which must not reach clients of a server
                // that runs with insecure credentials and no authentication.
                logerror(std::string("[ConnTrace] GetStandardFonts failed: ") + e.what());
                return {grpc::StatusCode::INTERNAL, "Internal server error"};
            }
        }

        grpc::Status OdbDesignServiceImpl::RequestLoadDesign(
            grpc::ServerContext *context,
            const Odb::Grpc::RequestLoadDesignRequest *request,
            Odb::Grpc::RequestLoadDesignResponse *response)
        {
            try
            {
                loginfo("[ConnTrace] RequestLoadDesign: design_name=\"" + request->design_name() + "\"");
                response->set_design_name(request->design_name());
                response->set_status(ComputeRequestLoadStatus(*m_designCache, request->design_name()));
                return grpc::Status::OK;
            }
            catch (const std::exception &e)
            {
                std::string error = "Internal server error: " + FormatExceptionForStatus(e, m_designCache);
                return {grpc::StatusCode::INTERNAL, error};
            }
        }

        grpc::Status OdbDesignServiceImpl::HealthCheck(
            grpc::ServerContext *context,
            const Odb::Grpc::HealthCheckRequest *request,
            Odb::Grpc::HealthCheckResponse *response)
        {
            try
            {
                // Optionally, check the service name from the request
                if (!request->service().empty() && request->service() != "OdbDesignService")
                {
                    response->set_status(Odb::Grpc::HealthCheckResponse::NOT_SERVING);
                    return grpc::Status::OK;
                }

                response->set_status(Odb::Grpc::HealthCheckResponse::SERVING);
                return grpc::Status::OK;
            }
            catch (const std::exception &e)
            {
                std::string error = "Internal server error: " + FormatExceptionForStatus(e, m_designCache);
                return {grpc::StatusCode::INTERNAL, error};
            }
        }

    } // namespace Services
} // namespace OdbDesignServer
