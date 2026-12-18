#include "ns3/applications-module.h"
#include "ns3/core-module.h"
#include "ns3/internet-module.h"
#include "ns3/network-module.h"
#include "ns3/point-to-point-module.h"

#include "ns3/client-application.h"
#include "ns3/cdn-helper.h"
#include "ns3/cdn-overhead-observer.h"
#include "ns3/cdn-network-metric.h"
#include "ns3/content-trace-generator.h"
#include "ns3/popularity-trace.h"
#include "cdn-satellite-service-observer.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <numeric>
#include <sstream>
#include <string>
#include <vector>

using namespace ns3;

namespace
{

void
WriteCacheNotificationSummary(const std::filesystem::path& resultDir,
                              const std::vector<Ptr<ClientApplication>>& clients)
{
    using Member = uint64_t CacheMissNotificationStats::*;
    const std::vector<std::pair<std::string, Member>> fields = {
        {"completedRequests", &CacheMissNotificationStats::completedRequests},
        {"completedMisses", &CacheMissNotificationStats::completedMisses},
        {"observedCompletedRequests", &CacheMissNotificationStats::observedCompletedRequests},
        {"observedCompletedMisses", &CacheMissNotificationStats::observedCompletedMisses},
        {"notificationRelatedMisses", &CacheMissNotificationStats::notificationRelatedMisses},
        {"unreportedLiveCopyMisses", &CacheMissNotificationStats::unreportedLiveCopyMisses},
        {"staleSelectionMisses", &CacheMissNotificationStats::staleSelectionMisses},
        {"noReplicaMisses", &CacheMissNotificationStats::noReplicaMisses},
        {"otherMisses", &CacheMissNotificationStats::otherMisses},
        {"unobservedMisses", &CacheMissNotificationStats::unobservedMisses},
        {"missesWithStaleSelectedEntries", &CacheMissNotificationStats::missesWithStaleSelectedEntries},
        {"originConnectionAttempts", &CacheMissNotificationStats::originConnectionAttempts},
        {"originAliasReplies", &CacheMissNotificationStats::originAliasReplies},
        {"duplicateOriginAttemptRequests", &CacheMissNotificationStats::duplicateOriginAttemptRequests},
        {"cacheMissResponses", &CacheMissNotificationStats::cacheMissResponses},
        {"cacheCandidateTimeouts", &CacheMissNotificationStats::cacheCandidateTimeouts},
    };
    CacheMissNotificationStats total;
    for (const auto& client : clients)
        for (const auto& [name, member] : fields)
            total.*member += client->GetCacheMissNotificationStats().*member;
    NS_ABORT_MSG_IF(total.completedMisses != total.notificationRelatedMisses + total.noReplicaMisses +
                        total.otherMisses + total.unobservedMisses,
                    "Cache notification miss categories must partition completed misses");
    const auto ratio = [](uint64_t n, uint64_t d) { return d ? double(n) / double(d) : 0.0; };
    std::ofstream out(resultDir / "cache-notification-summary.txt");
    std::ofstream summary(resultDir / "cache-summary.txt", std::ios::app);
    out << "measurementVersion 1\nscope completed_transfers\nsnapshotTime dns_resolution\n";
    summary << "section cacheNotificationMisses\n";
    for (const auto& [name, member] : fields)
    {
        out << name << " " << total.*member << "\n";
        summary << "notification_" << name << " " << total.*member << "\n";
    }
    for (const auto& [name, value] : std::vector<std::pair<std::string, double>>{
        {"notificationRelatedMissFractionOfMisses", ratio(total.notificationRelatedMisses, total.completedMisses)},
        {"notificationRelatedMissFractionOfCompleted", ratio(total.notificationRelatedMisses, total.completedRequests)},
        {"observationCoverage", ratio(total.observedCompletedRequests, total.completedRequests)}})
    {
        out << std::setprecision(10) << name << " " << value << "\n";
        summary << std::setprecision(10) << "notification_" << name << " " << value << "\n";
    }
    std::cout << "Cache notification-related misses: " << total.notificationRelatedMisses
              << "/" << total.completedMisses << " completed misses ("
              << 100.0 * ratio(total.notificationRelatedMisses, total.completedMisses) << "%)\n";
}

using ContentRange = ContentCatalogRange;

constexpr uint64_t kTcpIpv4HeaderBytes = 40;

struct SchemeModules
{
    bool firstAvailableCacheSelection = false;
    bool metricAwareNetworkState = false;
    bool metricAwareCacheConfidence = false;
    bool weightedDijkstra = false;
    bool orderedCandidateSelection = false;
    bool adaptiveCandidateSelection = false;
    bool accessDelayOffset = false;
    bool immediateCacheUpdates = false;
    bool fastNetworkStateUpdates = false;
    bool polygonResourceAware = false;
    bool ocrRouting = false;
    std::string metricFunction = "ShortestBottleneck";
};

SchemeModules
GetSchemeModules(const std::string& testScheme)
{
    if (testScheme == "OCR")
    {
        SchemeModules modules;
        modules.ocrRouting = true;
        modules.immediateCacheUpdates = false; // 15-second batched cache reports
        modules.metricFunction = "OCRPotentialGainMEO15sPopularitySnapshot";
        return modules;
    }
    if (testScheme == "Polygon")
    {
        SchemeModules modules;
        modules.metricAwareNetworkState = true;
        modules.polygonResourceAware = true;
        modules.metricFunction = "PolygonDelayBandwidthDemandAware";
        return modules;
    }
    if (testScheme == "MetricAware")
    {
        SchemeModules modules;
        modules.metricAwareNetworkState = true;
        modules.orderedCandidateSelection = true;
        modules.adaptiveCandidateSelection = true;
        modules.accessDelayOffset = true;
        modules.immediateCacheUpdates = false; // Only CUI reports immediately
        modules.metricFunction = "MetricAwareRealtimeDelayPredictedQueueDijkstra";
        return modules;
    }
    if (testScheme == "OFN" || testScheme == "Baseline1")
    {
        SchemeModules modules;
        modules.firstAvailableCacheSelection = true;
        return modules;
    }
    if (testScheme == "SIE" || testScheme == "Baseline2")
    {
        SchemeModules modules;
        modules.weightedDijkstra = true;
        modules.metricFunction = "WeightedDijkstra";
        return modules;
    }
    if (testScheme == "CUI" || testScheme == "Baseline3")
    {
        SchemeModules modules;
        modules.weightedDijkstra = true;
        modules.immediateCacheUpdates = true;
        modules.metricFunction = "WeightedDijkstra";
        return modules;
    }
    if (testScheme == "Ablation1")
    {
        SchemeModules modules;
        modules.metricAwareNetworkState = true;
        modules.metricFunction = "Ablation1DynamicNetworkPredictionSingleBestFct";
        return modules;
    }
    if (testScheme == "Ablation2")
    {
        SchemeModules modules;
        modules.metricAwareNetworkState = true;
        modules.accessDelayOffset = true;
        modules.immediateCacheUpdates = true;
        modules.metricFunction = "Ablation2PredictedNetworkStateCacheConfidenceDijkstra";
        return modules;
    }
    if (testScheme == "Ablation3")
    {
        SchemeModules modules;
        modules.weightedDijkstra = true;
        modules.orderedCandidateSelection = true;
        modules.adaptiveCandidateSelection = true;
        modules.metricFunction = "Ablation3SnapshotFctMultiCandidate";
        return modules;
    }

    NS_FATAL_ERROR("Unsupported testScheme: " << testScheme);
    return {};
}

struct CacheHitStats
{
    std::string prefix;
    uint32_t contentSizeBytes;
    uint64_t scheduledRequests = 0;
    uint64_t completedRequests = 0;
    uint64_t cacheHits = 0;
    uint64_t cacheMisses = 0;
    uint64_t totalContentBytes = 0;
    uint64_t cacheHitContentBytes = 0;
    double totalFlowCompletionTime = 0.0;
};

void
WriteCacheHitSummary(const std::filesystem::path& requestOutputPath,
                     const std::filesystem::path& summaryOutputPath,
                     uint32_t largeContentSize,
                     uint32_t mediumContentSize,
                     uint32_t smallContentSize,
                     const std::string& testScheme,
                     uint64_t cacheCapacityBytes,
                     uint64_t effectiveCacheCapacityBytes,
                     double virtualCacheRequestRate,
                     uint32_t satelliteCount,
                     const CdnControlPlaneOverheadStats& cdnStats,
                     uint64_t networkStateCollectionLogicalPackets,
                     uint64_t networkStateCollectionLogicalBytes)
{
    std::ifstream in(requestOutputPath);
    std::string line;
    CacheHitStats allStats{"", 0};
    std::array<CacheHitStats, 3> classStats = {{
        {"largeContent", largeContentSize},
        {"mediumContent", mediumContentSize},
        {"smallContent", smallContentSize},
    }};

    auto findClassStats = [&](uint64_t contentSizeBytes) -> CacheHitStats* {
        for (auto& stats : classStats)
        {
            if (contentSizeBytes == stats.contentSizeBytes)
            {
                return &stats;
            }
        }
        return nullptr;
    };

    auto addScheduledRequest = [&](uint64_t contentSizeBytes) {
        ++allStats.scheduledRequests;
        if (auto* stats = findClassStats(contentSizeBytes))
        {
            ++stats->scheduledRequests;
        }
    };

    auto addCompletedRequest = [&](CacheHitStats& stats,
                                   uint64_t contentSizeBytes,
                                   bool cacheHit,
                                   double flowCompletionTime) {
        ++stats.completedRequests;
        stats.totalContentBytes += contentSizeBytes;
        stats.totalFlowCompletionTime += flowCompletionTime;
        if (cacheHit)
        {
            ++stats.cacheHits;
            stats.cacheHitContentBytes += contentSizeBytes;
        }
        else
        {
            ++stats.cacheMisses;
        }
    };

    std::getline(in, line);
    while (std::getline(in, line))
    {
        if (line.empty())
        {
            continue;
        }

        std::istringstream iss(line);
        uint32_t requestId;
        uint32_t userId;
        double scheduledTime;
        std::string serviceNode;
        uint32_t cacheHit;
        uint32_t contentId;
        uint64_t contentSizeBytes;
        uint64_t receivedBytes;
        double completeTime;
        double rtt;
        double transferDelay;
        if (iss >> requestId >> userId >> scheduledTime >> serviceNode >> cacheHit >> contentId >>
            contentSizeBytes >> receivedBytes >> completeTime >> rtt >> transferDelay)
        {
            bool wasCacheHit = cacheHit != 0;
            // The file contains completed transfers only, so all summary denominators
            // are derived from these rows rather than attempted requests.
            addScheduledRequest(contentSizeBytes);
            addCompletedRequest(allStats, contentSizeBytes, wasCacheHit, transferDelay);
            if (auto* stats = findClassStats(contentSizeBytes))
            {
                addCompletedRequest(*stats, contentSizeBytes, wasCacheHit, transferDelay);
            }
        }
    }

    auto cacheHitRate = [](const CacheHitStats& stats) {
        return stats.completedRequests == 0
                   ? 0.0
                   : static_cast<double>(stats.cacheHits) / stats.completedRequests;
    };
    auto cacheByteHitRate = [](const CacheHitStats& stats) {
        return stats.totalContentBytes == 0
                   ? 0.0
                   : static_cast<double>(stats.cacheHitContentBytes) / stats.totalContentBytes;
    };
    auto averageFlowCompletionTime = [](const CacheHitStats& stats) {
        return stats.completedRequests == 0
                   ? 0.0
                   : stats.totalFlowCompletionTime / stats.completedRequests;
    };
    std::ofstream out(summaryOutputPath);
    out << "testScheme " << testScheme << "\n";
    out << "cacheCapacityBytes " << cacheCapacityBytes << "\n";
    out << "effectiveCacheCapacityBytes " << effectiveCacheCapacityBytes << "\n";
    out << "virtualCacheRequestRate " << virtualCacheRequestRate << "\n";
    out << "satelliteCount " << satelliteCount << "\n";
    auto makeKey = [](const CacheHitStats& stats, const std::string& suffix) {
        if (stats.prefix.empty())
        {
            return suffix;
        }
        std::string classSuffix = suffix;
        if (!classSuffix.empty() && classSuffix[0] >= 'a' && classSuffix[0] <= 'z')
        {
            classSuffix[0] = static_cast<char>(classSuffix[0] - 'a' + 'A');
        }
        return stats.prefix + classSuffix;
    };
    auto writeStats = [&](const CacheHitStats& stats) {
        out << makeKey(stats, "scheduledRequests") << " " << stats.scheduledRequests << "\n";
        out << makeKey(stats, "completedRequests") << " " << stats.completedRequests << "\n";
        out << makeKey(stats, "cacheHits") << " " << stats.cacheHits << "\n";
        out << makeKey(stats, "cacheMisses") << " " << stats.cacheMisses << "\n";
        out << makeKey(stats, "totalContentBytes") << " " << stats.totalContentBytes << "\n";
        out << makeKey(stats, "cacheHitContentBytes") << " " << stats.cacheHitContentBytes << "\n";
        out << makeKey(stats, "cacheHitRate") << " " << cacheHitRate(stats) << "\n";
        out << makeKey(stats, "cacheByteHitRate") << " " << cacheByteHitRate(stats) << "\n";
        out << makeKey(stats, "averageFlowCompletionTime") << " "
            << averageFlowCompletionTime(stats) << "\n";
    };

    writeStats(allStats);
    for (const auto& stats : classStats)
    {
        writeStats(stats);
    }
    out << "section controlOverhead\n";
    out << "networkStateCollectionLogicalPackets " << networkStateCollectionLogicalPackets << "\n";
    out << "networkStateCollectionLogicalBytes " << networkStateCollectionLogicalBytes << "\n";
    out << "cacheUpdateCommunicationPackets " << cdnStats.cacheUpdateTxPackets << "\n";
    out << "cacheUpdateCommunicationBytes "
        << cdnStats.cacheUpdateTxBytes +
               cdnStats.cacheUpdateTxPackets * kTcpIpv4HeaderBytes
        << "\n";

    std::cout << "CDN cache summary: scheme=" << testScheme
              << " cacheCapacityBytes=" << cacheCapacityBytes
              << " effectiveCacheCapacityBytes=" << effectiveCacheCapacityBytes
              << " cacheCapacityGiB="
              << static_cast<double>(cacheCapacityBytes) / (1024.0 * 1024.0 * 1024.0)
              << " virtualCacheRequestRate=" << virtualCacheRequestRate << "req/s"
              << " satelliteCount=" << satelliteCount
              << " scheduled=" << allStats.scheduledRequests
              << " completed=" << allStats.completedRequests
              << " hits=" << allStats.cacheHits
              << " misses=" << allStats.cacheMisses
              << " hitRate=" << cacheHitRate(allStats)
              << " byteHitRate=" << cacheByteHitRate(allStats)
              << " avgFct=" << averageFlowCompletionTime(allStats) << "s" << std::endl;
    for (const auto& stats : classStats)
    {
        std::cout << "  " << stats.prefix
                  << ": scheduled=" << stats.scheduledRequests
                  << " completed=" << stats.completedRequests
                  << " hits=" << stats.cacheHits
                  << " misses=" << stats.cacheMisses
                  << " hitRate=" << cacheHitRate(stats)
                  << " byteHitRate=" << cacheByteHitRate(stats)
                  << " avgFct=" << averageFlowCompletionTime(stats) << "s" << std::endl;
    }
}

void
WriteCommunicationOverheadSummary(const std::filesystem::path& overheadOutputPath,
                                  const std::string& testScheme,
                                  bool cacheUpdateAnnouncementsEnabled,
                                  const std::string& cacheUpdateAnnouncementMode,
                                  const CdnControlPlaneOverheadStats& cdnStats,
                                  const std::vector<Ptr<ClientApplication>>& clientApps,
                                  uint64_t networkStateCollectionLogicalPackets,
                                  uint64_t networkStateCollectionLogicalBytes)
{
    uint64_t clientDnsQueryTxPackets = cdnStats.clientDnsQueryTxPackets;
    uint64_t clientDnsQueryTxBytes = cdnStats.clientDnsQueryTxBytes;
    uint64_t clientDnsReplyRxPackets = cdnStats.clientDnsReplyRxPackets;
    uint64_t clientDnsReplyRxBytes = cdnStats.clientDnsReplyRxBytes;

    for (const auto& app : clientApps)
    {
        clientDnsQueryTxPackets += app->GetDnsQueryTxPackets();
        clientDnsQueryTxBytes += app->GetDnsQueryTxBytes();
        clientDnsReplyRxPackets += app->GetDnsReplyRxPackets();
        clientDnsReplyRxBytes += app->GetDnsReplyRxBytes();
    }

    uint64_t serviceDnsTxPackets = clientDnsQueryTxPackets + cdnStats.dnsReplyTxPackets;
    uint64_t serviceDnsTxBytes = clientDnsQueryTxBytes + cdnStats.dnsReplyTxBytes;
    uint64_t serviceDnsObservedPackets = serviceDnsTxPackets + clientDnsReplyRxPackets +
                                         cdnStats.dnsQueryRxPackets;
    uint64_t serviceDnsObservedBytes = serviceDnsTxBytes + clientDnsReplyRxBytes +
                                       cdnStats.dnsQueryRxBytes;
    uint64_t cacheUpdateObservedPackets = cdnStats.cacheUpdateTxPackets +
                                          cdnStats.cacheUpdateRxPackets;
    uint64_t cacheUpdateObservedBytes = cdnStats.cacheUpdateTxBytes +
                                        cdnStats.cacheUpdateRxBytes;
    uint64_t totalCommunicationTxPackets = serviceDnsTxPackets + cdnStats.cacheUpdateTxPackets;
    uint64_t totalCommunicationTxBytes = serviceDnsTxBytes + cdnStats.cacheUpdateTxBytes;
    uint64_t totalObservedCommunicationPackets = serviceDnsObservedPackets +
                                                 cacheUpdateObservedPackets;
    uint64_t totalObservedCommunicationBytes = serviceDnsObservedBytes +
                                               cacheUpdateObservedBytes;
    uint64_t serviceDnsTxTcpIpv4HeaderBytes = serviceDnsTxPackets * kTcpIpv4HeaderBytes;
    uint64_t serviceDnsObservedTcpIpv4HeaderBytes =
        serviceDnsObservedPackets * kTcpIpv4HeaderBytes;
    uint64_t cacheUpdateTxTcpIpv4HeaderBytes =
        cdnStats.cacheUpdateTxPackets * kTcpIpv4HeaderBytes;
    uint64_t cacheUpdateObservedTcpIpv4HeaderBytes =
        cacheUpdateObservedPackets * kTcpIpv4HeaderBytes;
    uint64_t totalCommunicationTxTcpIpv4HeaderBytes =
        serviceDnsTxTcpIpv4HeaderBytes + cacheUpdateTxTcpIpv4HeaderBytes;
    uint64_t totalObservedCommunicationTcpIpv4HeaderBytes =
        serviceDnsObservedTcpIpv4HeaderBytes + cacheUpdateObservedTcpIpv4HeaderBytes;

    std::ofstream out(overheadOutputPath);
    out << "testScheme " << testScheme << "\n";
    out << "cacheUpdateAnnouncementsEnabled " << (cacheUpdateAnnouncementsEnabled ? 1 : 0) << "\n";
    out << "cacheUpdateAnnouncementMode " << cacheUpdateAnnouncementMode << "\n";
    out << "section serviceDnsResolution\n";
    out << "clientDnsQueryTxPackets " << clientDnsQueryTxPackets << "\n";
    out << "clientDnsQueryTxBytes " << clientDnsQueryTxBytes << "\n";
    out << "dnsQueryRxPackets " << cdnStats.dnsQueryRxPackets << "\n";
    out << "dnsQueryRxBytes " << cdnStats.dnsQueryRxBytes << "\n";
    out << "dnsReplyTxPackets " << cdnStats.dnsReplyTxPackets << "\n";
    out << "dnsReplyTxBytes " << cdnStats.dnsReplyTxBytes << "\n";
    out << "clientDnsReplyRxPackets " << clientDnsReplyRxPackets << "\n";
    out << "clientDnsReplyRxBytes " << clientDnsReplyRxBytes << "\n";
    out << "serviceDnsTxPackets " << serviceDnsTxPackets << "\n";
    out << "serviceDnsTxBytes " << serviceDnsTxBytes << "\n";
    out << "serviceDnsTxTcpIpv4HeaderBytes " << serviceDnsTxTcpIpv4HeaderBytes << "\n";
    out << "serviceDnsTxBytesWithTcpIpv4Headers "
        << serviceDnsTxBytes + serviceDnsTxTcpIpv4HeaderBytes << "\n";
    out << "serviceDnsObservedPackets " << serviceDnsObservedPackets << "\n";
    out << "serviceDnsObservedBytes " << serviceDnsObservedBytes << "\n";
    out << "serviceDnsObservedTcpIpv4HeaderBytes "
        << serviceDnsObservedTcpIpv4HeaderBytes << "\n";
    out << "serviceDnsObservedBytesWithTcpIpv4Headers "
        << serviceDnsObservedBytes + serviceDnsObservedTcpIpv4HeaderBytes << "\n";
    out << "section cacheStateUpdate\n";
    out << "cacheUpdateTxPackets " << cdnStats.cacheUpdateTxPackets << "\n";
    out << "cacheUpdateTxBytes " << cdnStats.cacheUpdateTxBytes << "\n";
    out << "cacheUpdateTxTcpIpv4HeaderBytes " << cacheUpdateTxTcpIpv4HeaderBytes << "\n";
    out << "cacheUpdateTxBytesWithTcpIpv4Headers "
        << cdnStats.cacheUpdateTxBytes + cacheUpdateTxTcpIpv4HeaderBytes << "\n";
    out << "cacheUpdateRxPackets " << cdnStats.cacheUpdateRxPackets << "\n";
    out << "cacheUpdateRxBytes " << cdnStats.cacheUpdateRxBytes << "\n";
    out << "cacheUpdateObservedPackets " << cacheUpdateObservedPackets << "\n";
    out << "cacheUpdateObservedBytes " << cacheUpdateObservedBytes << "\n";
    out << "cacheUpdateObservedTcpIpv4HeaderBytes "
        << cacheUpdateObservedTcpIpv4HeaderBytes << "\n";
    out << "cacheUpdateObservedBytesWithTcpIpv4Headers "
        << cacheUpdateObservedBytes + cacheUpdateObservedTcpIpv4HeaderBytes << "\n";
    out << "section networkStateCollection\n";
    out << "networkStateCollectionLogicalPackets " << networkStateCollectionLogicalPackets << "\n";
    out << "networkStateCollectionLogicalBytes " << networkStateCollectionLogicalBytes << "\n";
    out << "section totals\n";
    out << "totalCommunicationTxPackets " << totalCommunicationTxPackets << "\n";
    out << "totalCommunicationTxBytes " << totalCommunicationTxBytes << "\n";
    out << "totalCommunicationTxTcpIpv4HeaderBytes "
        << totalCommunicationTxTcpIpv4HeaderBytes << "\n";
    out << "totalCommunicationTxBytesWithTcpIpv4Headers "
        << totalCommunicationTxBytes + totalCommunicationTxTcpIpv4HeaderBytes << "\n";
    out << "totalObservedCommunicationPackets " << totalObservedCommunicationPackets << "\n";
    out << "totalObservedCommunicationBytes " << totalObservedCommunicationBytes << "\n";
    out << "totalObservedCommunicationTcpIpv4HeaderBytes "
        << totalObservedCommunicationTcpIpv4HeaderBytes << "\n";
    out << "totalObservedCommunicationBytesWithTcpIpv4Headers "
        << totalObservedCommunicationBytes + totalObservedCommunicationTcpIpv4HeaderBytes << "\n";
    out << "totalCommunicationTxPlusNetworkStatePackets "
        << totalCommunicationTxPackets + networkStateCollectionLogicalPackets << "\n";
    out << "totalCommunicationTxPlusNetworkStateBytes "
        << totalCommunicationTxBytes + networkStateCollectionLogicalBytes << "\n";
    out << "totalCommunicationTxPlusNetworkStateBytesWithTcpIpv4Headers "
        << totalCommunicationTxBytes + totalCommunicationTxTcpIpv4HeaderBytes +
               networkStateCollectionLogicalBytes
        << "\n";

    std::cout << "CDN communication overhead: scheme=" << testScheme
              << " serviceDnsTxBytes=" << serviceDnsTxBytes
              << " cacheUpdateTxPackets=" << cdnStats.cacheUpdateTxPackets
              << " cacheUpdateTxBytes=" << cdnStats.cacheUpdateTxBytes
              << " cacheUpdateTxBytesWithTcpIpv4Headers="
              << cdnStats.cacheUpdateTxBytes + cacheUpdateTxTcpIpv4HeaderBytes
              << " networkStateLogicalBytes=" << networkStateCollectionLogicalBytes
              << std::endl;
}

std::filesystem::path
CreateResultDirectory(const std::string& testScheme, const std::filesystem::path& resultsRoot)
{
    auto now = std::chrono::system_clock::now();
    std::time_t nowTime = std::chrono::system_clock::to_time_t(now);
    std::tm localTime = *std::localtime(&nowTime);

    std::string schemeName = testScheme;
    for (char& ch : schemeName)
    {
        bool isAlphaNumeric = (ch >= '0' && ch <= '9') ||
                              (ch >= 'A' && ch <= 'Z') ||
                              (ch >= 'a' && ch <= 'z');
        if (!isAlphaNumeric && ch != '-' && ch != '_')
        {
            ch = '_';
        }
    }

    std::ostringstream name;
    name << schemeName << "-" << std::put_time(&localTime, "%Y%m%d-%H%M%S");

    std::filesystem::create_directories(resultsRoot);

    std::filesystem::path resultDir = resultsRoot / name.str();
    uint32_t suffix = 1;
    while (std::filesystem::exists(resultDir))
    {
        std::ostringstream suffixedName;
        suffixedName << name.str() << "-" << suffix++;
        resultDir = resultsRoot / suffixedName.str();
    }
    std::filesystem::create_directories(resultDir);
    return resultDir;
}

} // namespace

int
main(int argc, char* argv[])
{
    uint32_t seed = 1;
    uint32_t tcpBufferBytes = 2 * 1024 * 1024;
    uint32_t tcpSegmentBytes = 1448;
    uint64_t run = 1;
    uint32_t largeContentCount = 60000;
    uint32_t mediumContentCount = 120000;
    uint32_t smallContentCount = 120000;
    uint32_t largeContentSize = 100U * 1024U * 1024U;
    uint32_t mediumContentSize = 10U * 1024U * 1024U;
    uint32_t smallContentSize = 1U * 1024U * 1024U;
    uint64_t cacheCapacityBytes = 40ULL * 1024 * 1024 * 1024;
    double zipfAlpha = 1.0;
    double popularityUpdateInterval = 15;
    double cacheUpdateNotificationInterval = -1.0;
    std::string cacheUpdateAnnouncementModeOverride = "SchemeDefault";
    uint32_t popularityCenterShift = 1000;
    std::string cacheReplacementPolicy = "LRU";
    bool enableVirtualCacheRequests = true;
    double virtualCacheRequestRate = 10.0;
    uint32_t virtualCacheRequestBatchSize = 10;
    double simulationStopTime = 200.0;
    bool measureControlOverhead = false;
    bool writeDetailedStateLogs = true;
    bool writeDnsResolutionLog = true;
    bool measureSatelliteService = false;
    std::string resultRootPath = "./results";
    std::string testScheme = "MetricAware";
    // std::string testScheme = "Polygon";          // 按内容大小选择时延或带宽最优缓存节点（TCP）
    // std::string testScheme = "OCR";              // ICN机会式内容感知路由：MEO每15秒流行度表、势能收益决策
    // std::string testScheme = "OFN";        // 返回第一个查询到的缓存节点
    // std::string testScheme = "SIE";        // 收集静态信息解析
    // std::string testScheme = "CUI";        // 缓存更新后向 DNS 发送内容通告
    // std::string testScheme = "Ablation1";        // Baseline1 + 动态网络状态预测 FCT，返回单个最优节点
    // std::string testScheme = "Ablation3";        // Baseline1 + 15 秒带宽快照 FCT，多最优节点回复
    bool enableInterSatelliteBandwidthJitter = false;
    bool enableVirtualQueue = true;
    double baseline3AccessBandwidthMbps = 50.0;
    double baseline3CandidateGrowthThreshold = 0.25;
    uint32_t baseline3MaxReplyAddresses = 3;
    uint32_t fixedParallelRequests = 0;
    double baseline3NetworkStateUpdateInterval = 1.0;
    // Queue delay is injected into the physical ISL delay and the DNS metric.
    double virtualQueueMinUtilization = 0.10;
    double virtualQueueMaxUtilization = 0.70;
    double virtualQueueMeanReversion = 0.12;
    double virtualQueueInnovationAmplitude = 0.12;
    double virtualQueueBaseDelayMs = 21.0;
    double interSatelliteBandwidthMbps = 100000.0;
    double groundSatelliteBandwidthMbps = 100.0;
    double groundSatelliteDelayMs = 60.0;
    double userSatelliteBandwidthMbps = 1000.0;
    double interSatellitePacketLossRate = 0.0001;
    double groundSatellitePacketLossRate = 0.001;
    bool enableIslBackgroundTraffic = true;
    double islBackgroundMinLoadGbps = 20.0;
    double islBackgroundMaxLoadGbps = 60.0;
    double metricAwareQueuePredictionWindow = 15.0;
    double metricAwareCacheConfidenceMin = 0.8;
    uint32_t polygonBandwidthSensitiveThresholdBytes = 10 * 1024 * 1024;
    double adaptiveSelectionUncertaintyAlpha = 1.0;
    uint32_t gridRows = 3;
    uint32_t gridColumns = 3;

    CommandLine cmd(__FILE__);
    cmd.AddValue("measureSatelliteService", "Record per-content physical links for satellite service accounting",
                 measureSatelliteService);
    cmd.AddValue("tcpBufferBytes", "TCP send and receive buffer bytes", tcpBufferBytes);
    cmd.AddValue("tcpSegmentBytes", "TCP MSS bytes", tcpSegmentBytes);
    cmd.AddValue("seed", "Random seed for the simulation", seed);
    cmd.AddValue("gridRows", "Number of satellite rows in the mesh", gridRows);
    cmd.AddValue("gridColumns", "Number of satellite columns in the mesh", gridColumns);
    cmd.AddValue("run", "Random run number for the simulation", run);
    cmd.AddValue("largeContentCount", "Number of large contents in the origin catalog", largeContentCount);
    cmd.AddValue("mediumContentCount", "Number of medium contents in the origin catalog", mediumContentCount);
    cmd.AddValue("smallContentCount", "Number of small contents in the origin catalog", smallContentCount);
    cmd.AddValue("largeContentSize", "Large content size in bytes", largeContentSize);
    cmd.AddValue("mediumContentSize", "Medium content size in bytes", mediumContentSize);
    cmd.AddValue("smallContentSize", "Small content size in bytes", smallContentSize);
    cmd.AddValue("cacheCapacityBytes", "Storage capacity in bytes for each cache satellite", cacheCapacityBytes);
    cmd.AddValue("zipfAlpha", "Zipf alpha used for cache preloading", zipfAlpha);
    cmd.AddValue("popularityUpdateInterval",
                 "Popularity vector update interval in seconds",
                 popularityUpdateInterval);
    cmd.AddValue("cacheUpdateNotificationInterval",
                 "Deferred cache announcement flush interval in seconds, including fractions (-1: MetricAware 1s, others 15s)",
                 cacheUpdateNotificationInterval);
    cmd.AddValue("cacheUpdateAnnouncementMode",
                 "Cache announcement mode: SchemeDefault, Immediate, or Deferred",
                 cacheUpdateAnnouncementModeOverride);
    cmd.AddValue("popularityCenterShift",
                 "Symmetric Zipf center offset applied at each popularity update",
                 popularityCenterShift);
    cmd.AddValue("cacheReplacementPolicy", "Cache replacement policy name", cacheReplacementPolicy);
    cmd.AddValue("enableVirtualCacheRequests",
                 "Enable locally generated virtual requests on each cache satellite",
                 enableVirtualCacheRequests);
    cmd.AddValue("virtualCacheRequestRate",
                 "Virtual request batch rate generated by each cache satellite in batches per second",
                 virtualCacheRequestRate);
    cmd.AddValue("virtualCacheRequestBatchSize",
                 "Number of content requests generated in each virtual request batch",
                 virtualCacheRequestBatchSize);
    cmd.AddValue("simulationStopTime", "Simulation stop time in seconds", simulationStopTime);
    cmd.AddValue("measureControlOverhead", "Passively measure DNS/control IPv4 transmissions", measureControlOverhead);
    cmd.AddValue("writeDetailedStateLogs", "Write bulky cache/link/metric diagnostic traces", writeDetailedStateLogs);
    cmd.AddValue("writeDnsResolutionLog",
                 "Record cache replica counts for every DNS decision, including unfinished transfers",
                 writeDnsResolutionLog);
    cmd.AddValue("resultRootPath", "Directory where this run writes its result directory", resultRootPath);
    cmd.AddValue("testScheme",
                 "DNS selection test scheme: MetricAware, Polygon, OCR, OFN, SIE, CUI, Ablation1, Ablation2, or Ablation3 (legacy Baseline1/2/3 aliases accepted)",
                 testScheme);
    cmd.AddValue("enableInterSatelliteBandwidthJitter",
                 "Deprecated compatibility flag; ISL bandwidth is fixed at 100Gbps",
                 enableInterSatelliteBandwidthJitter);
    cmd.AddValue("enableVirtualQueue",
                 "Enable per-second virtual queue/background load model",
                 enableVirtualQueue);
    cmd.AddValue("baseline3AccessBandwidthMbps",
                 "Baseline3 user-access bandwidth in Mbps used to offset cache metrics",
                 baseline3AccessBandwidthMbps);
    cmd.AddValue("baseline3CandidateGrowthThreshold",
                 "Ordered DNS selection relative growth threshold for extra reply addresses",
                 baseline3CandidateGrowthThreshold);
    cmd.AddValue("baseline3MaxReplyAddresses",
                 "Ordered DNS selection maximum number of DNS reply addresses",
                 baseline3MaxReplyAddresses);
    cmd.AddValue("orderedSelectionCandidateGrowthThreshold",
                 "Alias for baseline3CandidateGrowthThreshold used by MetricAware, Baseline3, and Ablation3",
                 baseline3CandidateGrowthThreshold);
    cmd.AddValue("orderedSelectionMaxReplyAddresses",
                 "Alias for baseline3MaxReplyAddresses used by MetricAware, Baseline3, and Ablation3",
                 baseline3MaxReplyAddresses);
    cmd.AddValue("fixedParallelRequests",
                 "MetricAware experiment: return the top N known content caches without adaptive filtering (0 keeps normal selection; fewer if unavailable)",
                 fixedParallelRequests);
    cmd.AddValue("baseline3NetworkStateUpdateInterval",
                 "Baseline3 network state collection interval in seconds",
                 baseline3NetworkStateUpdateInterval);
    cmd.AddValue("virtualQueueMinUtilization",
                 "Minimum virtual queue utilization",
                 virtualQueueMinUtilization);
    cmd.AddValue("virtualQueueMaxUtilization",
                 "Maximum virtual queue utilization",
                 virtualQueueMaxUtilization);
    cmd.AddValue("virtualQueueMeanReversion",
                 "AR(1) mean reversion strength for virtual queue utilization",
                 virtualQueueMeanReversion);
    cmd.AddValue("virtualQueueInnovationAmplitude",
                 "Bounded AR(1) innovation amplitude for virtual queue utilization",
                 virtualQueueInnovationAmplitude);
    cmd.AddValue("virtualQueueBaseDelayMs",
                 "Base virtual queue delay in milliseconds",
                 virtualQueueBaseDelayMs);
    cmd.AddValue("metricAwareQueuePredictionWindow",
                 "MetricAware queue prediction mean-reversion window in seconds",
                 metricAwareQueuePredictionWindow);
    cmd.AddValue("interSatelliteBandwidthMbps",
                 "Physical bandwidth of each inter-satellite link in Mbps",
                 interSatelliteBandwidthMbps);
    cmd.AddValue("userSatelliteBandwidthMbps",
                 "Physical bandwidth of each user-to-satellite access link in Mbps",
                 userSatelliteBandwidthMbps);
    cmd.AddValue("interSatellitePacketLossRate",
                 "Per-packet loss rate of each ISL",
                 interSatellitePacketLossRate);
    cmd.AddValue("groundSatellitePacketLossRate",
                 "Per-packet loss rate of each satellite-to-ground link",
                 groundSatellitePacketLossRate);
    cmd.AddValue("groundSatelliteBandwidthMbps",
                 "Physical bandwidth of each satellite-to-ground link in Mbps",
                 groundSatelliteBandwidthMbps);
    cmd.AddValue("groundSatelliteDelayMs",
                 "One-way satellite-to-ground propagation delay in milliseconds",
                 groundSatelliteDelayMs);
    cmd.AddValue("enableIslBackgroundTraffic",
                 "Enable the linearly varying fluid background load on every ISL",
                 enableIslBackgroundTraffic);
    cmd.AddValue("islBackgroundMinLoadGbps",
                 "Minimum 15-second fluid-background target load per ISL direction in Gbps",
                 islBackgroundMinLoadGbps);
    cmd.AddValue("islBackgroundMaxLoadGbps",
                 "Maximum 15-second fluid-background target load per ISL direction in Gbps",
                 islBackgroundMaxLoadGbps);
    cmd.AddValue("polygonBandwidthSensitiveThresholdBytes",
                 "Polygon: objects larger than this use the bandwidth metric",
                 polygonBandwidthSensitiveThresholdBytes);
    cmd.AddValue("metricAwareCacheConfidenceMin",
                 "Minimum scaled cache confidence used by MetricAware",
                 metricAwareCacheConfidenceMin);
    cmd.AddValue("adaptiveSelectionUncertaintyAlpha",
                 "Candidate is returned when its FCT gap is within this many combined prediction-error standard deviations",
                 adaptiveSelectionUncertaintyAlpha);
    cmd.Parse(argc, argv);
    if (cacheUpdateNotificationInterval == -1)
    {
        cacheUpdateNotificationInterval = testScheme == "MetricAware" ? 1 : 15;
    }
    NS_ABORT_MSG_IF(!std::isfinite(cacheUpdateNotificationInterval) ||
                        cacheUpdateNotificationInterval <= 0,
                    "cacheUpdateNotificationInterval must be positive");
    const Time cacheUpdateNotificationPeriod = Seconds(cacheUpdateNotificationInterval);
    NS_ABORT_MSG_IF(cacheUpdateNotificationPeriod.GetTimeStep() <= 0,
                    "cacheUpdateNotificationInterval is below the simulator time resolution");
    NS_ABORT_MSG_IF(cacheUpdateAnnouncementModeOverride != "SchemeDefault" &&
                        cacheUpdateAnnouncementModeOverride != "Immediate" &&
                        cacheUpdateAnnouncementModeOverride != "Deferred",
                    "cacheUpdateAnnouncementMode must be SchemeDefault, Immediate, or Deferred");
    const bool wholeSecondCacheNotificationPeriod =
        cacheUpdateNotificationPeriod.GetTimeStep() % Seconds(1).GetTimeStep() == 0;
    NS_ABORT_MSG_IF(gridRows < 2 || gridColumns < 2,
                    "gridRows and gridColumns must both be at least 2");
    NS_ABORT_MSG_IF(std::abs(popularityUpdateInterval - 15.0) > 1.0e-9,
                    "popularityUpdateInterval is fixed at 15 seconds for the completion-driven workload");
    NS_ABORT_MSG_IF(userSatelliteBandwidthMbps <= 0.0 || groundSatelliteBandwidthMbps <= 0.0,
                    "Access and ground-satellite bandwidths must be positive");
    NS_ABORT_MSG_IF(interSatellitePacketLossRate < 0.0 || interSatellitePacketLossRate >= 1.0 ||
                        groundSatellitePacketLossRate < 0.0 || groundSatellitePacketLossRate >= 1.0,
                    "ISL and ground-satellite packet loss rates must be in [0, 1)");

    NS_ABORT_MSG_IF(!std::isfinite(groundSatelliteDelayMs) || groundSatelliteDelayMs < 0.0,
                    "groundSatelliteDelayMs must be finite and non-negative");

    Config::SetDefault("ns3::TcpL4Protocol::SocketType", StringValue("ns3::TcpBbr"));
    Config::SetDefault("ns3::TcpSocket::SndBufSize", UintegerValue(tcpBufferBytes));
    Config::SetDefault("ns3::TcpSocket::RcvBufSize", UintegerValue(tcpBufferBytes));
    Config::SetDefault("ns3::TcpSocket::SegmentSize", UintegerValue(tcpSegmentBytes));

    NS_ABORT_MSG_IF(testScheme != "MetricAware" &&
                        testScheme != "Polygon" &&
                        testScheme != "OCR" &&
                        testScheme != "OFN" &&
                        testScheme != "SIE" &&
                        testScheme != "CUI" &&
                        testScheme != "Baseline1" &&
                        testScheme != "Baseline2" &&
                        testScheme != "Baseline3" &&
                        testScheme != "Ablation1" &&
                        testScheme != "Ablation2" &&
                        testScheme != "Ablation3",
                    "Unsupported testScheme: " << testScheme);
    NS_ABORT_MSG_IF(virtualQueueMinUtilization < 0.0 ||
                        virtualQueueMaxUtilization >= 1.0 ||
                        virtualQueueMinUtilization > virtualQueueMaxUtilization,
                    "Invalid virtual queue utilization range");
    NS_ABORT_MSG_IF(virtualCacheRequestBatchSize == 0,
                    "virtualCacheRequestBatchSize must be positive");
    NS_ABORT_MSG_IF(baseline3AccessBandwidthMbps <= 0.0,
                    "baseline3AccessBandwidthMbps must be positive");
    NS_ABORT_MSG_IF(baseline3MaxReplyAddresses == 0,
                    "baseline3MaxReplyAddresses must be positive");
    NS_ABORT_MSG_IF(baseline3NetworkStateUpdateInterval <= 0.0,
                    "baseline3NetworkStateUpdateInterval must be positive");
    NS_ABORT_MSG_IF(metricAwareQueuePredictionWindow <= 0.0,
                    "metricAwareQueuePredictionWindow must be positive");
    NS_ABORT_MSG_IF(groundSatelliteBandwidthMbps <= 0.0,
                    "groundSatelliteBandwidthMbps must be positive");
    NS_ABORT_MSG_IF(interSatelliteBandwidthMbps < 100000.0 ||
                        islBackgroundMinLoadGbps < 0.0 ||
                        islBackgroundMaxLoadGbps < islBackgroundMinLoadGbps ||
                        islBackgroundMaxLoadGbps * 1000.0 >= interSatelliteBandwidthMbps,
                    "ISL bandwidth must be at least 100 Gbps; fluid-background target range must be valid and below ISL bandwidth");
    NS_ABORT_MSG_IF(metricAwareCacheConfidenceMin < 0.0 || metricAwareCacheConfidenceMin > 1.0,
                    "metricAwareCacheConfidenceMin must be in [0, 1]");
    NS_ABORT_MSG_IF(adaptiveSelectionUncertaintyAlpha < 0.0,
                    "adaptiveSelectionUncertaintyAlpha must be non-negative");
    SchemeModules schemeModules = GetSchemeModules(testScheme);
    NS_ABORT_MSG_IF(fixedParallelRequests > 0 && testScheme != "MetricAware",
                    "fixedParallelRequests is only supported for MetricAware");
    if (fixedParallelRequests > 0)
    {
        baseline3MaxReplyAddresses = fixedParallelRequests;
        baseline3CandidateGrowthThreshold = std::numeric_limits<double>::infinity();
        schemeModules.adaptiveCandidateSelection = false;
    }
    const uint64_t effectiveCacheCapacityBytes =
        schemeModules.ocrRouting ? cacheCapacityBytes * 80ULL / 100ULL : cacheCapacityBytes;
    std::string cacheUpdateAnnouncementMode =
        cacheUpdateAnnouncementModeOverride == "SchemeDefault"
            ? (schemeModules.immediateCacheUpdates ? "Immediate" : "Deferred")
            : cacheUpdateAnnouncementModeOverride;
    bool enableCacheUpdateAnnouncementsForScheme = cacheUpdateAnnouncementMode != "Disabled";
    std::cout << "CDN test scheme: " << testScheme << std::endl;

    Time::SetResolution(Time::NS);
    RngSeedManager::SetSeed(seed);
    RngSeedManager::SetRun(run);

    std::vector<ContentClassConfig> contentClasses = {
        {largeContentCount, largeContentSize},
        {mediumContentCount, mediumContentSize},
        {smallContentCount, smallContentSize},
    };
    std::vector<ContentRange> originCatalog =
        ContentTraceGenerator::CreateRandomizedCatalog(contentClasses);
    const uint32_t catalogSize = ContentTraceGenerator::GetCatalogSize(originCatalog);
    PopularityTraceConfig popularityConfig;
    popularityConfig.catalogSize = catalogSize;
    popularityConfig.zipfAlpha = zipfAlpha;
    popularityConfig.updateIntervalSeconds = popularityUpdateInterval;
    popularityConfig.centerShift = popularityCenterShift;
    popularityConfig.baseCenter = (catalogSize + 1) / 2;
    PopularityTraceModel popularity(popularityConfig);
    std::cout << "Client workload: every user samples the current popularity vector after each completed transfer"
              << std::endl;

    std::filesystem::path resultDir = CreateResultDirectory(testScheme, resultRootPath);
    std::filesystem::path cacheOutputPath = resultDir / "cache-contents.txt";
    std::filesystem::path requestOutputPath = resultDir / "request-results.txt";
    std::filesystem::path linkOutputPath = resultDir / "link-states.txt";
    std::filesystem::path queueOutputPath = resultDir / "queue-states.txt";
    std::filesystem::path cacheMetricOutputPath = resultDir / "cache-metrics.txt";
    std::filesystem::path summaryOutputPath = resultDir / "cache-summary.txt";
    std::filesystem::path overheadOutputPath = resultDir / "communication-overhead.txt";

    std::ofstream cacheOutput(writeDetailedStateLogs ? cacheOutputPath : std::filesystem::path("/dev/null"));
    std::ofstream requestOutput(requestOutputPath);
    std::ofstream dnsResolutionOutput(writeDnsResolutionLog
        ? resultDir / "dns-resolution-replicas.csv" : std::filesystem::path("/dev/null"));
    uint64_t dnsResolutionObservations = 0;
    std::ofstream linkOutput(writeDetailedStateLogs ? linkOutputPath : std::filesystem::path("/dev/null"));
    std::ofstream queueOutput(writeDetailedStateLogs ? queueOutputPath : std::filesystem::path("/dev/null"));
    std::ofstream cacheMetricOutput(writeDetailedStateLogs ? cacheMetricOutputPath : std::filesystem::path("/dev/null"));

    requestOutput << "requestId userId scheduledTime serviceNode cacheHit contentId contentSizeBytes receivedBytes "
                  << "completeTime rtt transferDelay dnsSeconds fallbackSeconds connectSeconds firstByteSeconds bodySeconds "
                  << "dnsObservationValid dnsResolutionTime actualCacheReplicas dnsCacheReplicas liveDnsCacheReplicas "
                  << "selectedCacheCandidates selectedLiveCandidates selectedStaleCandidates directoryMissToOrigin "
                  << "originAttempts originAliasReplies cacheMissResponses cacheCandidateTimeout notificationMissReason\n";
    requestOutput.flush();
    dnsResolutionOutput << "resolutionId,timeSeconds,userId,requestId,clientIpv4,contentId,"
                           "contentSizeBytes,requestedParallelRequests,actualCacheReplicas,"
                           "dnsCacheReplicas,liveDnsCacheReplicas,selectedCacheCandidates,"
                           "selectedLiveCandidates,selectedStaleCandidates,directoryMissToOrigin\n";
    dnsResolutionOutput.flush();
    linkOutput << "format: updateTime updateType linkLabel bandwidthMbps delayMs "
               << "packetLossRate delayChangeRateMsPerSecond fluidBackgroundLoadGbps "
               << "fluidBackgroundTargetGbps\n";
    linkOutput.flush();
    queueOutput << "format: updateTime linkLabel meanUtilization varianceUtilization "
                << "changeRatePerSecond currentUtilization predictionErrorUtilization trendR2 "
                << "queueDelayMs availableBandwidthMbps\n";
    queueOutput.flush();
    cacheMetricOutput << "format: updateId updateTime updateType metricFunction accessSatellite "
                      << "contentId contentSizeBytes cacheIndex satelliteId cacheConfidence "
                      << "metricSeconds predictionUncertaintySeconds\n";
    cacheMetricOutput.flush();

    

    // =============================
    // 1. 创建节点
    // =============================
    const uint32_t satelliteCount = gridRows * gridColumns;
    const uint32_t userCount = satelliteCount;
    std::vector<uint32_t> userAccessSatellites(satelliteCount);
    std::iota(userAccessSatellites.begin(), userAccessSatellites.end(), 0);
    const uint32_t dnsSatelliteId =
        (gridRows / 2) * gridColumns + (gridColumns / 2);

    NodeContainer userNodes;
    userNodes.Create(userCount);
    Ptr<Node> groundNode = CreateObject<Node>(); // 地面基站，同时作为源服务器

    NodeContainer satelliteNodes;
    satelliteNodes.Create(satelliteCount);
    std::cout << "CDN experiment config:"
              << " cacheCapacityBytes=" << cacheCapacityBytes
              << " cacheCapacityGiB="
              << static_cast<double>(cacheCapacityBytes) / (1024.0 * 1024.0 * 1024.0)
              << " virtualCacheRequestRate=" << virtualCacheRequestRate << "req/s"
              << " satelliteCount=" << satelliteCount
              << std::endl;

    NodeContainer cacheNodes;
    for (uint32_t i = 0; i < satelliteNodes.GetN(); ++i)
    {
        if (i != dnsSatelliteId) // 几何中心卫星作为 DNS/MEO，其余卫星作为缓存卫星
        {
            cacheNodes.Add(satelliteNodes.Get(i));
        }
    }

    NodeContainer clientNodes(userNodes);
    NodeContainer dnsNodes(satelliteNodes.Get(dnsSatelliteId));
    NodeContainer originNodes(groundNode);

    // =============================
    // 2. 安装网络设备和 P2P 信道
    // =============================
    PointToPointHelper p2p;
    p2p.SetDeviceAttribute("DataRate", StringValue("50Mbps"));
    p2p.SetChannelAttribute("Delay", StringValue("2ms"));

    InternetStackHelper internet;
    internet.Install(userNodes);
    internet.Install(groundNode);
    internet.Install(satelliteNodes);

    Ipv4AddressHelper address;
    uint32_t subnetId = 1;
    const double userSatelliteDelaySeconds = 0.004;
    const double userSatelliteBandwidthBps = userSatelliteBandwidthMbps * 1000.0 * 1000.0;
    const double groundSatelliteDelaySeconds = groundSatelliteDelayMs / 1000.0;
    const double groundSatelliteBandwidthBps = groundSatelliteBandwidthMbps * 1000.0 * 1000.0;
    const double interSatelliteBaseDelayMs = 5.0;
    const double interSatelliteInitialDelaySeconds = interSatelliteBaseDelayMs / 1000.0;
    const double interSatelliteInitialBandwidthBps = interSatelliteBandwidthMbps * 1000 * 1000;
    const double interSatelliteDelayRateUpdateIntervalSeconds = 15.0;
    const double fluidBackgroundTargetIntervalSeconds =
        interSatelliteDelayRateUpdateIntervalSeconds;
    const double interSatelliteMaxDelayRateMsPerSecond = 0.2;
    std::vector<std::vector<LinkMetric>> satelliteGraph(satelliteCount);
    std::vector<DynamicLink> dynamicLinks;
    std::vector<std::vector<double>> satelliteLinkDelayChangeRatesMsPerSecond(
        satelliteCount, std::vector<double>(satelliteCount, 0.0));
    std::vector<double> satelliteQueueDelaysSeconds(satelliteCount, 0.0);
    const double virtualQueueInitialUtilization =
        (virtualQueueMinUtilization + virtualQueueMaxUtilization) / 2.0;

    auto installLink = [&](Ptr<Node> a,
                           Ptr<Node> b,
                           const std::string& label,
                           double delaySeconds,
                           double bandwidthBps,
                           bool isSatelliteLink = false,
                           uint32_t satelliteA = 0,
                           uint32_t satelliteB = 0,
                           double packetLossRate = 0.0) {
        NetDeviceContainer devices = p2p.Install(a, b);
        Ptr<Channel> channel = devices.Get(0)->GetChannel();
        devices.Get(0)->SetAttribute("DataRate", DataRateValue(DataRate(bandwidthBps)));
        devices.Get(1)->SetAttribute("DataRate", DataRateValue(DataRate(bandwidthBps)));
        channel->SetAttribute("Delay", TimeValue(Seconds(delaySeconds)));

        if (packetLossRate > 0.0)
        {
            Ptr<RateErrorModel> errorModelA = CreateObject<RateErrorModel>();
            errorModelA->SetAttribute("ErrorRate", DoubleValue(packetLossRate));
            errorModelA->SetAttribute("ErrorUnit", EnumValue(RateErrorModel::ERROR_UNIT_PACKET));
            Ptr<RateErrorModel> errorModelB = CreateObject<RateErrorModel>();
            errorModelB->SetAttribute("ErrorRate", DoubleValue(packetLossRate));
            errorModelB->SetAttribute("ErrorUnit", EnumValue(RateErrorModel::ERROR_UNIT_PACKET));
            devices.Get(0)->SetAttribute("ReceiveErrorModel", PointerValue(errorModelA));
            devices.Get(1)->SetAttribute("ReceiveErrorModel", PointerValue(errorModelB));
        }

        std::ostringstream subnet;
        subnet << "10.10." << subnetId++ << ".0";
        address.SetBase(subnet.str().c_str(), "255.255.255.0");
        address.Assign(devices);

        DynamicLink link;
        link.devices = devices;
        link.channel = channel;
        link.isSatelliteLink = isSatelliteLink;
        link.satelliteA = satelliteA;
        link.satelliteB = satelliteB;
        link.label = label;
        link.propagationDelaySeconds = delaySeconds;
        link.delaySeconds = delaySeconds;
        link.baseBandwidthBps = bandwidthBps;
        link.bandwidthBps = bandwidthBps;
        double initialFluidBackgroundLoadBps =
            isSatelliteLink
                ? 0.5 * (islBackgroundMinLoadGbps + islBackgroundMaxLoadGbps) *
                      1000.0 * 1000.0 * 1000.0
                : 0.0;
        link.fluidBackgroundLoadBps = initialFluidBackgroundLoadBps;
        link.fluidBackgroundSegmentStartBps = initialFluidBackgroundLoadBps;
        link.fluidBackgroundTargetBps = initialFluidBackgroundLoadBps;
        link.fluidBackgroundTargetUpdateTimeSeconds = 0.0;
        link.collectedFluidBackgroundLoadBps = initialFluidBackgroundLoadBps;
        link.collectedFluidBackgroundTargetBps = initialFluidBackgroundLoadBps;
        link.collectedBandwidthBps = bandwidthBps - initialFluidBackgroundLoadBps;
        link.packetLossRate = packetLossRate;
        link.queueUtilization = virtualQueueInitialUtilization;
        link.queueDelaySeconds = 0.0;
        link.queuePeriodStartUtilization = virtualQueueInitialUtilization;
        link.queueUtilizationSum = 0.0;
        link.queueUtilizationSquaredSum = 0.0;
        link.queueSampleCount = 0;
        link.hasCollectedQueueState = true;
        link.collectedQueueUpdateTimeSeconds = 0.0;
        link.collectedQueueMeanUtilization = virtualQueueInitialUtilization;
        link.collectedQueueVarianceUtilization = 0.0;
        link.collectedQueueChangeRatePerSecond = 0.0;
        link.collectedQueueUtilization = virtualQueueInitialUtilization;
        link.collectedQueuePredictionError = 0.0;
        link.collectedQueueTrendR2 = 0.0;
        link.queueSampleTimeSum = 0.0;
        link.queueSampleTimeSquaredSum = 0.0;
        link.queueSampleUtilizationTimeSum = 0.0;
        link.hasCollectedLinkDelayState = true;
        link.collectedLinkDelayUpdateTimeSeconds = 0.0;
        link.collectedLinkDelaySeconds = delaySeconds;
        link.collectedLinkDelayChangeRateMsPerSecond = 0.0;
        dynamicLinks.push_back(link);
    };

    auto installSatelliteLink = [&](uint32_t a, uint32_t b) {
        std::ostringstream label;
        label << "satellite-" << a << "<->satellite-" << b;
        installLink(satelliteNodes.Get(a),
                    satelliteNodes.Get(b),
                    label.str(),
                    interSatelliteInitialDelaySeconds,
                    interSatelliteInitialBandwidthBps,
                    true,
                    a,
                    b,
                    interSatellitePacketLossRate);
        satelliteGraph[a].push_back(
            {b, interSatelliteInitialDelaySeconds, interSatelliteInitialBandwidthBps});
        satelliteGraph[b].push_back(
            {a, interSatelliteInitialDelaySeconds, interSatelliteInitialBandwidthBps});
    };

    // --- 9 个用户分别接入对应编号的 9 颗卫星 ---
    for (uint32_t userId = 0; userId < userNodes.GetN(); ++userId)
    {
        uint32_t accessSatellite = userAccessSatellites[userId];
        std::ostringstream userAccessLabel;
        userAccessLabel << "user-" << userId << "<->satellite-" << accessSatellite;
        installLink(userNodes.Get(userId),
                    satelliteNodes.Get(accessSatellite),
                    userAccessLabel.str(),
                    userSatelliteDelaySeconds,
                    userSatelliteBandwidthBps);
    }

    // --- 9 颗卫星按 3x3 棋盘网格互连：水平 + 垂直相邻链路 ---
    for (uint32_t row = 0; row < gridRows; ++row)
    {
        for (uint32_t col = 0; col < gridColumns; ++col)
        {
            uint32_t index = row * gridColumns + col;
            if (col + 1 < gridColumns)
            {
                installSatelliteLink(index, index + 1);
            }
            if (row + 1 < gridRows)
            {
                installSatelliteLink(index, index + gridColumns);
            }
        }
    }

    // --- 所有卫星都接入地面基站 / 源服务器 ---
    for (uint32_t i = 0; i < satelliteNodes.GetN(); ++i)
    {
        std::ostringstream label;
        label << "satellite-" << i << "<->ground";
        installLink(satelliteNodes.Get(i),
                    groundNode,
                    label.str(),
                    groundSatelliteDelaySeconds,
                    groundSatelliteBandwidthBps,
                    false,
                    0,
                    0,
                    groundSatellitePacketLossRate);
    }

    Ipv4GlobalRoutingHelper::PopulateRoutingTables();
    CdnOverheadObserver controlObserver;
    if (measureControlOverhead)
    {
        NodeContainer observedNodes;
        observedNodes.Add(satelliteNodes);
        observedNodes.Add(userNodes);
        observedNodes.Add(groundNode);
        controlObserver.Attach(observedNodes, userNodes);
    }

    // =============================
    // 3. 安装 CDN 应用
    // =============================
    CdnHelper cdn(dnsNodes, cacheNodes, originNodes, clientNodes);
    cdn.SetDnsSelectionPolicy(testScheme);
    cdn.SetCacheReplacementPolicy(cacheReplacementPolicy);
    cdn.SetCacheUpdateAnnouncementMode("Disabled");
    cdn.SetVirtualCacheRequests(enableVirtualCacheRequests,
                                virtualCacheRequestRate,
                                virtualCacheRequestBatchSize,
                                zipfAlpha,
                                catalogSize,
                                popularityUpdateInterval,
                                popularityCenterShift);

    // DNS 端口 5000
    cdn.InstallDnsServer(5000);
    cdn.SetDnsOrderedCandidateSelection(schemeModules.orderedCandidateSelection);
    cdn.SetDnsMultiReplyConfig(baseline3MaxReplyAddresses,
                               baseline3CandidateGrowthThreshold);
    cdn.SetDnsAdaptiveCandidateSelection(schemeModules.adaptiveCandidateSelection,
                                         adaptiveSelectionUncertaintyAlpha);

    // Cache 容量外部可输入，默认每颗缓存卫星 50 GB，端口从 6000 开始
    cdn.InstallCacheServers(effectiveCacheCapacityBytes, 6000);

    // 源服务器内容库：3000 个内容，100 MB / 50 MB / 10 MB 三类大小随机分布
    cdn.InstallOriginCatalog(originCatalog);

    auto getSatelliteIdFromCacheIndex = [dnsSatelliteId](uint32_t cacheIndex) {
        return cacheIndex < dnsSatelliteId ? cacheIndex : cacheIndex + 1;
    };
    auto getCacheIndexFromSatelliteId = [dnsSatelliteId](uint32_t satelliteId) {
        NS_ABORT_MSG_IF(satelliteId == dnsSatelliteId, "DNS/MEO satellite is not a cache node");
        return satelliteId < dnsSatelliteId ? satelliteId : satelliteId - 1;
    };
    for (uint32_t cacheIndex = 0; cacheIndex < cacheNodes.GetN(); ++cacheIndex)
    {
        uint32_t satelliteId = getSatelliteIdFromCacheIndex(cacheIndex);
        std::ostringstream label;
        label << "satellite-" << satelliteId;
        cdn.SetCacheNodeLabel(cacheIndex, label.str());
        cdn.SetCacheVirtualRequestRegion(cacheIndex, satelliteId);
    }
    cdn.SetDefaultCacheNode(
        getCacheIndexFromSatelliteId(userAccessSatellites[0]));

    uint32_t metricContentId = 1;
    uint64_t networkStateCollectionLogicalPackets = 0;
    uint64_t networkStateCollectionLogicalBytes = 0;
    uint64_t cacheMetricUpdateId = 0;
    constexpr uint32_t networkStateSatelliteIdBytes = sizeof(uint32_t);
    constexpr uint32_t networkStateNeighborCountBytes = sizeof(uint32_t);
    // mean, variance, trend, current queue, prediction error, R_Q^2
    constexpr uint32_t networkStateQueueBytes = 6 * sizeof(double);
    constexpr uint32_t networkStateLinkRecordBytes = sizeof(uint32_t) + 5 * sizeof(double);
    auto countNetworkStateCollectionLogicalReports = [&]() {
        for (uint32_t satelliteId = 0; satelliteId < satelliteNodes.GetN(); ++satelliteId)
        {
            if (satelliteId == dnsSatelliteId) continue; // Local state has no uplink cost.
            uint32_t neighborCount = 0;
            for (const auto& link : dynamicLinks)
            {
                if (!link.isSatelliteLink)
                {
                    continue;
                }

                if (link.satelliteA == satelliteId || link.satelliteB == satelliteId)
                {
                    ++neighborCount;
                }
            }

            uint64_t payloadBytes = networkStateSatelliteIdBytes +
                                    networkStateNeighborCountBytes +
                                    networkStateQueueBytes +
                                    static_cast<uint64_t>(neighborCount) *
                                        networkStateLinkRecordBytes;
            ++networkStateCollectionLogicalPackets;
            networkStateCollectionLogicalBytes += payloadBytes + kTcpIpv4HeaderBytes;
        }
    };

    auto utilizationToQueueDelaySeconds = [&](double utilization) {
        if (!enableVirtualQueue)
        {
            return 0.0;
        }

        double boundedUtilization =
            std::clamp(utilization, virtualQueueMinUtilization, virtualQueueMaxUtilization);
        return (virtualQueueBaseDelayMs / 1000.0) * boundedUtilization /
               (1.0 - boundedUtilization);
    };

    auto predictQueueUtilization = [&](const DynamicLink& link, double predictionTime) {
        if (!link.hasCollectedQueueState)
        {
            return link.queueUtilization;
        }

        double elapsedSeconds =
            std::max(0.0, predictionTime - link.collectedQueueUpdateTimeSeconds);
        double periodFraction = std::min(1.0, elapsedSeconds / metricAwareQueuePredictionWindow);
        double meanPrediction = link.collectedQueueUtilization +
                                periodFraction *
                                    (link.collectedQueueMeanUtilization -
                                     link.collectedQueueUtilization);
        double trendPrediction = link.collectedQueueUtilization +
                                 link.collectedQueueChangeRatePerSecond * elapsedSeconds;
        double trendWeight = std::clamp(link.collectedQueueTrendR2, 0.0, 1.0);
        double predictedUtilization =
            (1.0 - trendWeight) * meanPrediction + trendWeight * trendPrediction;
        return std::clamp(predictedUtilization,
                          virtualQueueMinUtilization,
                          virtualQueueMaxUtilization);
    };

    auto computeMetricAwarePredictedSatelliteQueueDelays = [&](double predictionTime) {
        std::vector<double> predictedQueueDelaysSeconds(satelliteNodes.GetN(), 0.0);
        if (!enableVirtualQueue)
        {
            return predictedQueueDelaysSeconds;
        }

        for (const auto& link : dynamicLinks)
        {
            if (!link.isSatelliteLink)
            {
                continue;
            }

            double predictedUtilization = predictQueueUtilization(link, predictionTime);
            double predictedQueueDelaySeconds =
                utilizationToQueueDelaySeconds(predictedUtilization);
            predictedQueueDelaysSeconds[link.satelliteA] =
                std::max(predictedQueueDelaysSeconds[link.satelliteA],
                         predictedQueueDelaySeconds);
            predictedQueueDelaysSeconds[link.satelliteB] =
                std::max(predictedQueueDelaysSeconds[link.satelliteB],
                         predictedQueueDelaySeconds);
        }
        return predictedQueueDelaysSeconds;
    };

    auto computeMetricAwareSatelliteQueueUncertainties = [&]() {
        std::vector<double> uncertainties(satelliteNodes.GetN(), 0.0);
        if (!enableVirtualQueue)
        {
            return uncertainties;
        }
        for (const auto& link : dynamicLinks)
        {
            if (!link.isSatelliteLink)
            {
                continue;
            }
            // Convert the fitted queue residual (utilization) to a delay error.
            double utilization = std::clamp(link.collectedQueueUtilization,
                                            virtualQueueMinUtilization,
                                            virtualQueueMaxUtilization);
            double derivative = (virtualQueueBaseDelayMs / 1000.0) /
                                std::pow(1.0 - utilization, 2.0);
            double uncertainty = derivative * link.collectedQueuePredictionError;
            uncertainties[link.satelliteA] = std::max(uncertainties[link.satelliteA], uncertainty);
            uncertainties[link.satelliteB] = std::max(uncertainties[link.satelliteB], uncertainty);
        }
        return uncertainties;
    };

    auto computeMetricAwareRealtimeSatelliteGraph = [&](double predictionTime) {
        std::vector<std::vector<LinkMetric>> realtimeGraph(satelliteCount);
        for (const auto& link : dynamicLinks)
        {
            if (!link.isSatelliteLink)
            {
                continue;
            }

            double delaySeconds = link.propagationDelaySeconds;
            double bandwidthBps = link.bandwidthBps;
            if (link.hasCollectedLinkDelayState)
            {
                double elapsedSeconds =
                    std::max(0.0, predictionTime - link.collectedLinkDelayUpdateTimeSeconds);
                double predictedDelayMs =
                    link.collectedLinkDelaySeconds * 1000.0 +
                    link.collectedLinkDelayChangeRateMsPerSecond * elapsedSeconds;
                delaySeconds = std::max(0.0, predictedDelayMs) / 1000.0;
            }

            if (link.hasCollectedLinkDelayState)
            {
                double backgroundFraction = std::clamp(
                    (predictionTime - link.collectedLinkDelayUpdateTimeSeconds) /
                        fluidBackgroundTargetIntervalSeconds,
                    0.0,
                    1.0);
                double predictedBackgroundLoadBps =
                    link.collectedFluidBackgroundLoadBps +
                    backgroundFraction * (link.collectedFluidBackgroundTargetBps -
                                          link.collectedFluidBackgroundLoadBps);
                bandwidthBps = std::max(1.0, link.baseBandwidthBps - predictedBackgroundLoadBps);
            }
            realtimeGraph[link.satelliteA].push_back(
                {link.satelliteB, delaySeconds, bandwidthBps});
            realtimeGraph[link.satelliteB].push_back(
                {link.satelliteA, delaySeconds, bandwidthBps});
        }
        return realtimeGraph;
    };

    auto applyDnsMetricsForContent = [&](uint32_t accessSatellite, bool countLogicalOverhead) {
        uint32_t contentSize = ContentTraceGenerator::GetContentSize(metricContentId, originCatalog);
        std::vector<uint32_t> candidateCacheIndexes;
        std::vector<uint32_t> candidateSatellites;
        for (uint32_t cacheIndex = 0; cacheIndex < cacheNodes.GetN(); ++cacheIndex)
        {
            if (!schemeModules.ocrRouting && !cdn.CacheHasContent(cacheIndex, metricContentId))
            {
                continue;
            }

            uint32_t satelliteId = getSatelliteIdFromCacheIndex(cacheIndex);
            candidateCacheIndexes.push_back(cacheIndex);
            candidateSatellites.push_back(satelliteId);
        }

        if (candidateCacheIndexes.empty())
        {
            return;
        }

        std::vector<double> metricAwareQueueDelaysSeconds =
            computeMetricAwarePredictedSatelliteQueueDelays(Simulator::Now().GetSeconds());
        std::vector<double> metricAwareQueueUncertaintiesSeconds =
            computeMetricAwareSatelliteQueueUncertainties();
        std::vector<std::vector<LinkMetric>> metricAwareRealtimeGraph =
            computeMetricAwareRealtimeSatelliteGraph(Simulator::Now().GetSeconds());
        std::vector<double> completionTimes =
            schemeModules.ocrRouting
                ? ComputeWeightedDijkstraCompletionTimesToTargets(metricAwareRealtimeGraph,
                                                                  accessSatellite,
                                                                  contentSize,
                                                                  candidateSatellites,
                                                                  metricAwareQueueDelaysSeconds)
                : schemeModules.metricAwareNetworkState
                ? ComputeWeightedDijkstraCompletionTimesToTargets(metricAwareRealtimeGraph,
                                                                  accessSatellite,
                                                                  contentSize,
                                                                  candidateSatellites,
                                                                  metricAwareQueueDelaysSeconds)
                : schemeModules.weightedDijkstra
                      ? ComputeWeightedDijkstraCompletionTimesToTargets(
                            satelliteGraph,
                            accessSatellite,
                            contentSize,
                            candidateSatellites,
                            satelliteQueueDelaysSeconds)
                      : ComputeShortestCompletionTimes(satelliteGraph,
                                                       accessSatellite,
                                                       contentSize);
        std::vector<double> ocrControlCompletionTimes;
        if (schemeModules.ocrRouting)
        {
            ocrControlCompletionTimes = ComputeWeightedDijkstraCompletionTimesToTargets(
                metricAwareRealtimeGraph, accessSatellite, 64, candidateSatellites,
                metricAwareQueueDelaysSeconds);
            const double originRoundTripSeconds = 2.0 *
                (groundSatelliteDelaySeconds +
                 static_cast<double>(contentSize) * 8.0 / groundSatelliteBandwidthBps);
            for (uint32_t cacheIndex : candidateCacheIndexes)
            {
                uint32_t satelliteId = getSatelliteIdFromCacheIndex(cacheIndex);
                cdn.SetOcrRouteMetric(cacheIndex,
                                      2.0 * completionTimes[satelliteId],
                                      2.0 * ocrControlCompletionTimes[satelliteId],
                                      originRoundTripSeconds);
            }
        }
        std::vector<double> polygonDelayTimes;
        std::vector<double> polygonBandwidthTimes;
        if (schemeModules.polygonResourceAware)
        {
            polygonDelayTimes = ComputeWeightedDijkstraCompletionTimesToTargets(
                metricAwareRealtimeGraph, accessSatellite, 1, candidateSatellites, metricAwareQueueDelaysSeconds);
            polygonBandwidthTimes = ComputeWeightedDijkstraCompletionTimesToTargets(
                metricAwareRealtimeGraph, accessSatellite, 100 * 1024 * 1024, candidateSatellites, metricAwareQueueDelaysSeconds);
            cdn.SetContentBandwidthSensitive(metricContentId, contentSize > polygonBandwidthSensitiveThresholdBytes);
        }

        double baseline3AccessDelay =
            static_cast<double>(contentSize) * 8.0 / (baseline3AccessBandwidthMbps * 1000.0 * 1000.0);
        uint64_t updateId = ++cacheMetricUpdateId;
        std::string updateType = countLogicalOverhead ? "networkCollection" : "requestOrInitial";
        for (uint32_t cacheIndex : candidateCacheIndexes)
        {
            uint32_t satelliteId = getSatelliteIdFromCacheIndex(cacheIndex);
            double metricSeconds = completionTimes[satelliteId];
            if (schemeModules.accessDelayOffset)
            {
                metricSeconds += baseline3AccessDelay;
            }
            if (schemeModules.polygonResourceAware)
            {
                cdn.SetCachePolygonMetrics(cacheIndex, polygonDelayTimes[satelliteId],
                                           polygonBandwidthTimes[satelliteId]);
            }
            double cacheConfidence =
                schemeModules.metricAwareCacheConfidence
                    ? cdn.GetCacheContentConfidence(cacheIndex,
                                                    metricContentId,
                                                    metricAwareCacheConfidenceMin)
                    : 1.0;
            if (schemeModules.metricAwareCacheConfidence)
            {
                metricSeconds /= std::max(cacheConfidence, 1.0e-9);
            }
            cdn.SetCacheSelectionMetric(cacheIndex, metricSeconds);
            double predictionUncertaintySeconds = 0.0;
            if (schemeModules.adaptiveCandidateSelection)
            {
                // The 3x3 topology has a direct Manhattan hop estimate; using
                // it here avoids a second path reconstruction solely for sigma.
                uint32_t rowDistance = std::abs(static_cast<int>(accessSatellite / gridColumns) -
                                                static_cast<int>(satelliteId / gridColumns));
                uint32_t columnDistance = std::abs(static_cast<int>(accessSatellite % gridColumns) -
                                                   static_cast<int>(satelliteId % gridColumns));
                uint32_t hops = std::max(1u, rowDistance + columnDistance);
                predictionUncertaintySeconds =
                    hops * std::max(metricAwareQueueUncertaintiesSeconds[accessSatellite],
                                    metricAwareQueueUncertaintiesSeconds[satelliteId]);
            }
            cdn.SetCacheSelectionUncertainty(cacheIndex, predictionUncertaintySeconds);
            cacheMetricOutput << updateId << " "
                              << Simulator::Now().GetSeconds() << " "
                              << updateType << " "
                              << schemeModules.metricFunction << " "
                              << accessSatellite << " "
                              << metricContentId << " "
                              << contentSize << " "
                              << cacheIndex << " "
                              << satelliteId << " "
                              << cacheConfidence << " "
                              << metricSeconds << " "
                              << predictionUncertaintySeconds << "\n";
        }
        cacheMetricOutput.flush();
    };
    if (!schemeModules.firstAvailableCacheSelection)
    {
        applyDnsMetricsForContent(userAccessSatellites[0], false);
    }

    // 8 个缓存卫星按 Zipf 分布独立预缓存，遇到下一个内容无法放入时停止
    cdn.PreloadCachesByZipf(effectiveCacheCapacityBytes, popularity, originCatalog, cacheOutput);
    cdn.SetCacheUpdateAnnouncementMode(cacheUpdateAnnouncementMode);
    bool immediateUpdatePerPacket = cacheUpdateAnnouncementMode == "Immediate";
    if (immediateUpdatePerPacket)
    {
        for (auto node = cacheNodes.Begin(); node != cacheNodes.End(); ++node)
        {
            auto cache = DynamicCast<CacheApplication>((*node)->GetApplication(0));
            BooleanValue strictPacketization;
            cache->GetAttribute("ImmediateUpdatePerPacket", strictPacketization);
            immediateUpdatePerPacket = immediateUpdatePerPacket && strictPacketization.Get();
        }
    }
    const uint32_t immediateUpdateSegmentBytes = immediateUpdatePerPacket ? 24 : tcpSegmentBytes;

    // 地面基站作为 Origin，端口 7000
    cdn.InstallOriginServers(7000);
    cdn.SetOriginFallbackForCacheMiss();

    uint64_t ocrPopularityRefreshes = 0;
    uint64_t ocrPopularityVectorBytes = 0;
    uint64_t ocrCollectionPayloadBytes = 0;
    uint64_t ocrDistributionPayloadBytes = 0;
    std::function<void()> refreshOcrPopularityTables;
    if (schemeModules.ocrRouting)
    {
        refreshOcrPopularityTables = [&]() {
            const double snapshotTime = Simulator::Now().GetSeconds();
            const uint32_t popularityEpoch = popularity.GetUpdateIndex(snapshotTime);
            const double requestRatePerSecond =
                virtualCacheRequestRate * static_cast<double>(virtualCacheRequestBatchSize);
            uint64_t epochPayloadBytes = 0;
            for (uint32_t cacheIndex = 0; cacheIndex < cacheNodes.GetN(); ++cacheIndex)
            {
                const uint32_t satelliteId = getSatelliteIdFromCacheIndex(cacheIndex);
                cdn.RefreshOcrPopularityTable(cacheIndex,
                                               popularity.GetPopularityVector(satelliteId, popularityEpoch),
                                               requestRatePerSecond,
                                               snapshotTime);
                ++ocrPopularityRefreshes;
                ocrPopularityVectorBytes += static_cast<uint64_t>(catalogSize) * sizeof(double);
                // node ID + vector length + request rate + timestamp + full vector.
                epochPayloadBytes += 24 + static_cast<uint64_t>(catalogSize) * sizeof(double);
            }
            ocrCollectionPayloadBytes += epochPayloadBytes;
            // Each cache receives ALL regional tables and the DNS cache directory.
            // Directory record: cache ID, content ID, size (3 x uint32_t).
            // Cache uplinks are already counted by actual cache announcements.
            ocrDistributionPayloadBytes += static_cast<uint64_t>(cacheNodes.GetN()) *
                (epochPayloadBytes + 12 * cdn.GetDnsCachedContentRecordCount());
            Simulator::Schedule(Seconds(popularityUpdateInterval), refreshOcrPopularityTables);
        };
        refreshOcrPopularityTables();
    }

    auto getAddressOnSharedNetwork = [](Ptr<Node> target, Ptr<Node> peer) {
        Ptr<Ipv4> targetIpv4 = target->GetObject<Ipv4>();
        Ptr<Ipv4> peerIpv4 = peer->GetObject<Ipv4>();

        for (uint32_t ti = 0; ti < targetIpv4->GetNInterfaces(); ++ti)
        {
            for (uint32_t tj = 0; tj < targetIpv4->GetNAddresses(ti); ++tj)
            {
                Ipv4InterfaceAddress targetIf = targetIpv4->GetAddress(ti, tj);
                Ipv4Address targetAddress = targetIf.GetLocal();
                if (targetAddress.IsLocalhost() || targetAddress.IsAny())
                {
                    continue;
                }

                Ipv4Mask targetMask = targetIf.GetMask();
                Ipv4Address targetNetwork = targetAddress.CombineMask(targetMask);
                for (uint32_t pi = 0; pi < peerIpv4->GetNInterfaces(); ++pi)
                {
                    for (uint32_t pj = 0; pj < peerIpv4->GetNAddresses(pi); ++pj)
                    {
                        Ipv4InterfaceAddress peerIf = peerIpv4->GetAddress(pi, pj);
                        Ipv4Address peerAddress = peerIf.GetLocal();
                        if (peerAddress.IsLocalhost() || peerAddress.IsAny())
                        {
                            continue;
                        }

                        if (peerAddress.CombineMask(targetMask) == targetNetwork)
                        {
                            return targetAddress;
                        }
                    }
                }
            }
        }

        return GetFirstNonLoopbackAddress(target);
    };

    // Each user keeps one request in flight.  A new content ID is sampled only
    // after the preceding transfer completed, from the then-current popularity epoch.
    Ipv4Address dnsIp = GetFirstNonLoopbackAddress(dnsNodes.Get(0));
    std::vector<Ptr<ClientApplication>> requestApps;
    std::map<Ipv4Address, Ptr<ClientApplication>> requestAppsByAddress;
    std::map<Ipv4Address, uint32_t> requestUserIdsByAddress;
    Ptr<UniformRandomVariable> dnsAccessCacheRv = CreateObject<UniformRandomVariable>();
    for (uint32_t userId = 0; userId < userCount; ++userId)
    {
        Ptr<ClientApplication> app = CreateObject<ClientApplication>();
        app->SetAttribute("Local", AddressValue(InetSocketAddress(Ipv4Address::GetAny(), 0)));
        app->SetDnsServer(InetSocketAddress(dnsIp, 5000));
        // Reserve an ID range per user; the request sequence is assigned at run time.
        app->SetResultOutput(requestOutputPath.string(), userId * 100000000U, 0.0, userId);
        for (uint32_t cacheIndex = 0; cacheIndex < cacheNodes.GetN(); ++cacheIndex)
        {
            uint32_t satelliteId = getSatelliteIdFromCacheIndex(cacheIndex);
            std::ostringstream serviceLabel;
            serviceLabel << "satellite-" << satelliteId;
            app->SetServiceNodeLabel(cdn.GetCacheAddress(cacheIndex), serviceLabel.str());
        }
        for (uint32_t satelliteId = 0; satelliteId < satelliteNodes.GetN(); ++satelliteId)
        {
            Ipv4Address originIp =
                getAddressOnSharedNetwork(originNodes.Get(0), satelliteNodes.Get(satelliteId));
            app->SetServiceNodeLabel(InetSocketAddress(originIp, 7000), "ground");
            app->RegisterOriginEndpoint(InetSocketAddress(originIp, 7000));
        }

        uint32_t accessSatellite = userAccessSatellites[userId];
        Ipv4Address originFallbackIp =
            getAddressOnSharedNetwork(originNodes.Get(0), satelliteNodes.Get(accessSatellite));
        app->SetOriginFallback(InetSocketAddress(originFallbackIp, 7000));
        cdn.SetClientOriginFallback(userId, InetSocketAddress(originFallbackIp, 7000));
        Ptr<UniformRandomVariable> userRequestRv = CreateObject<UniformRandomVariable>();
        app->SetDynamicContentRequestCallback(
            [&, userId, userRequestRv]() {
                return popularity.SampleContentId(Simulator::Now().GetSeconds(),
                                                  userAccessSatellites[userId],
                                                  userRequestRv);
            });
        app->SetRequestStartCallback(
            [&, app, userId](uint32_t contentId) {
                uint32_t requestAccessSatellite = userAccessSatellites[userId];
                uint32_t defaultCacheIndex = requestAccessSatellite == dnsSatelliteId
                    ? dnsAccessCacheRv->GetInteger(0, cacheNodes.GetN() - 1)
                    : getCacheIndexFromSatelliteId(requestAccessSatellite);
                cdn.SetDefaultCacheNode(defaultCacheIndex);
                app->SetCacheFillTarget(cdn.GetCacheAddress(defaultCacheIndex));
                // This models the access satellite forwarding the origin stream.
                // The cache stores ID/size metadata only and becomes usable after completion.
                app->SetInPathCacheFillCallbacks(
                    [&, defaultCacheIndex](uint32_t completedContentId, uint32_t contentSize) {
                        cdn.BeginInPathCacheFill(defaultCacheIndex, completedContentId, contentSize);
                    },
                    [&, defaultCacheIndex](uint32_t completedContentId, uint32_t contentSize) {
                        cdn.PreloadCacheContent(defaultCacheIndex, completedContentId, contentSize);
                    });

                if (!schemeModules.firstAvailableCacheSelection)
                {
                    metricContentId = contentId;
                    applyDnsMetricsForContent(requestAccessSatellite, false);
                }
            });
        userNodes.Get(userId)->AddApplication(app);
        requestApps.push_back(app);
        auto userIpv4 = userNodes.Get(userId)->GetObject<Ipv4>();
        for (uint32_t i = 0; i < userIpv4->GetNInterfaces(); ++i)
            for (uint32_t j = 0; j < userIpv4->GetNAddresses(i); ++j)
            {
                const auto ip = userIpv4->GetAddress(i, j).GetLocal();
                if (!ip.IsLocalhost() && !ip.IsAny())
                {
                    requestAppsByAddress[ip] = app;
                    requestUserIdsByAddress[ip] = userId;
                }
            }
        app->SetStartTime(Seconds(0.0));
        app->SetStopTime(Seconds(simulationStopTime));
    }

    CdnSatelliteServiceObserver satelliteServiceObserver;
    if (measureSatelliteService)
    {
        satelliteServiceObserver.Attach(satelliteNodes, userNodes, groundNode, requestApps,
            [&](uint32_t id) { return ContentTraceGenerator::GetContentSize(id, originCatalog); });
    }
    cdn.SetDnsResolutionObserver(
        [&](Ipv4Address client, uint32_t contentId, const CacheResolutionObservation& observation) {
            const auto it = requestAppsByAddress.find(client);
            NS_ABORT_MSG_IF(it == requestAppsByAddress.end(), "DNS observation has no matching client");
            it->second->SetCacheResolutionObservation(contentId, observation);
            ++dnsResolutionObservations;
            if (writeDnsResolutionLog)
            {
                // This is the resolver's existing passive snapshot. Logging
                // does not access LRU state again or influence endpoint choice.
                dnsResolutionOutput << dnsResolutionObservations << ','
                    << std::setprecision(12) << observation.resolutionTimeSeconds << ','
                    << requestUserIdsByAddress.at(client) << ','
                    << it->second->GetCurrentRequestId() << ',' << client << ','
                    << contentId << ',' << ContentTraceGenerator::GetContentSize(contentId, originCatalog) << ','
                    << fixedParallelRequests << ',' << observation.actualReplicas << ','
                    << observation.directoryReplicas << ',' << observation.liveDirectoryReplicas << ','
                    << observation.selectedCaches << ',' << observation.selectedLiveCaches << ','
                    << observation.selectedStaleDirectoryCaches << ','
                    << observation.directoryMissToOrigin << '\n';
                dnsResolutionOutput.flush();
            }
        });

    Ptr<UniformRandomVariable> delayRateRv = CreateObject<UniformRandomVariable>();
    Ptr<UniformRandomVariable> queueInnovationRv = CreateObject<UniformRandomVariable>();
    Ptr<UniformRandomVariable> fluidBackgroundTargetRv = CreateObject<UniformRandomVariable>();

    auto updateVirtualQueueDelay = [&](DynamicLink& link) {
        if (!link.isSatelliteLink || !enableVirtualQueue)
        {
            link.queueDelaySeconds = 0.0;
            return;
        }

        link.queueDelaySeconds = utilizationToQueueDelaySeconds(link.queueUtilization);
    };

    auto applyLinkState = [&](DynamicLink& link, double physicalBandwidthBps) {
        updateVirtualQueueDelay(link);
        double fluidLoadBps = link.isSatelliteLink && enableIslBackgroundTraffic
                                  ? link.fluidBackgroundLoadBps
                                  : 0.0;
        double effectiveBandwidthBps = physicalBandwidthBps - fluidLoadBps;
        link.bandwidthBps = std::max(1.0, effectiveBandwidthBps);
        // The virtual queue now changes the physical ISL channel delay as well.
        link.delaySeconds = link.propagationDelaySeconds + link.queueDelaySeconds;
        link.devices.Get(0)->SetAttribute("DataRate", DataRateValue(DataRate(link.bandwidthBps)));
        link.devices.Get(1)->SetAttribute("DataRate", DataRateValue(DataRate(link.bandwidthBps)));
        link.channel->SetAttribute("Delay", TimeValue(Seconds(link.delaySeconds)));
    };

    auto calculateInterSatelliteDelaySeconds =
        [&](const DynamicLink& link, double elapsedSeconds) {
            double currentDelayMs = link.propagationDelaySeconds * 1000.0;
            double delayRateMsPerSecond =
                satelliteLinkDelayChangeRatesMsPerSecond[link.satelliteA][link.satelliteB];
            return std::max(0.0, currentDelayMs + delayRateMsPerSecond * elapsedSeconds) / 1000.0;
        };

    auto refreshInterSatelliteDelayRate = [&](const DynamicLink& link) {
        double rateMagnitudeMsPerSecond =
            delayRateRv->GetValue(0.0, interSatelliteMaxDelayRateMsPerSecond);
        double currentDelayMs = link.propagationDelaySeconds * 1000.0;
        double signedRateMsPerSecond =
            currentDelayMs >= interSatelliteBaseDelayMs ? -rateMagnitudeMsPerSecond
                                                        : rateMagnitudeMsPerSecond;
        satelliteLinkDelayChangeRatesMsPerSecond[link.satelliteA][link.satelliteB] =
            signedRateMsPerSecond;
        satelliteLinkDelayChangeRatesMsPerSecond[link.satelliteB][link.satelliteA] =
            signedRateMsPerSecond;
    };

    auto collectLinkDelayStateForDns = [&](DynamicLink& link, double updateTime) {
        if (!link.isSatelliteLink)
        {
            return;
        }

        link.hasCollectedLinkDelayState = true;
        link.collectedLinkDelayUpdateTimeSeconds = updateTime;
        link.collectedLinkDelaySeconds = link.propagationDelaySeconds;
        link.collectedLinkDelayChangeRateMsPerSecond =
            satelliteLinkDelayChangeRatesMsPerSecond[link.satelliteA][link.satelliteB];
        link.collectedBandwidthBps = link.bandwidthBps;
        link.collectedFluidBackgroundLoadBps = link.fluidBackgroundLoadBps;
        link.collectedFluidBackgroundTargetBps = link.fluidBackgroundTargetBps;
    };

    auto addQueueSample = [](DynamicLink& link, double sampleTimeSeconds) {
        link.queueUtilizationSum += link.queueUtilization;
        link.queueUtilizationSquaredSum += link.queueUtilization * link.queueUtilization;
        link.queueSampleTimeSum += sampleTimeSeconds;
        link.queueSampleTimeSquaredSum += sampleTimeSeconds * sampleTimeSeconds;
        link.queueSampleUtilizationTimeSum += sampleTimeSeconds * link.queueUtilization;
        ++link.queueSampleCount;
    };

    auto updateSatelliteQueueDelays = [&]() {
        std::fill(satelliteQueueDelaysSeconds.begin(), satelliteQueueDelaysSeconds.end(), 0.0);
        for (const auto& link : dynamicLinks)
        {
            if (!link.isSatelliteLink)
            {
                continue;
            }

            satelliteQueueDelaysSeconds[link.satelliteA] =
                std::max(satelliteQueueDelaysSeconds[link.satelliteA], link.queueDelaySeconds);
            satelliteQueueDelaysSeconds[link.satelliteB] =
                std::max(satelliteQueueDelaysSeconds[link.satelliteB], link.queueDelaySeconds);
        }
    };

    auto rebuildSatelliteGraph = [&]() {
        for (auto& edges : satelliteGraph)
        {
            edges.clear();
        }

        for (const auto& link : dynamicLinks)
        {
            if (!link.isSatelliteLink)
            {
                continue;
            }
            satelliteGraph[link.satelliteA].push_back(
                {link.satelliteB, link.propagationDelaySeconds, link.bandwidthBps});
            satelliteGraph[link.satelliteB].push_back(
                {link.satelliteA, link.propagationDelaySeconds, link.bandwidthBps});
        }
    };

    auto updateDnsMetrics = [&]() {
        if (!schemeModules.firstAvailableCacheSelection)
        {
            countNetworkStateCollectionLogicalReports();
            applyDnsMetricsForContent(userAccessSatellites[0], true);
        }
    };

    std::function<void()> updateBaseline3NetworkState;
    updateBaseline3NetworkState = [&]() {
        updateSatelliteQueueDelays();
        rebuildSatelliteGraph();
        updateDnsMetrics();
        Simulator::Schedule(Seconds(baseline3NetworkStateUpdateInterval),
                            updateBaseline3NetworkState);
    };

    auto collectQueueStatsForDns = [&](double updateTime) {
        if (!enableVirtualQueue)
        {
            return;
        }

        for (auto& link : dynamicLinks)
        {
            if (!link.isSatelliteLink || link.queueSampleCount == 0)
            {
                continue;
            }

            double meanUtilization =
                link.queueUtilizationSum / static_cast<double>(link.queueSampleCount);
            double meanSquareUtilization =
                link.queueUtilizationSquaredSum / static_cast<double>(link.queueSampleCount);
            double varianceUtilization =
                std::max(0.0, meanSquareUtilization - meanUtilization * meanUtilization);
            double sampleCount = static_cast<double>(link.queueSampleCount);
            double denominator = sampleCount * link.queueSampleTimeSquaredSum -
                                 link.queueSampleTimeSum * link.queueSampleTimeSum;
            double changeRatePerSecond =
                denominator > 1.0e-12
                    ? (sampleCount * link.queueSampleUtilizationTimeSum -
                       link.queueSampleTimeSum * link.queueUtilizationSum) /
                          denominator
                    : 0.0;
            double totalVariation = link.queueUtilizationSquaredSum -
                                    link.queueUtilizationSum * link.queueUtilizationSum / sampleCount;
            double explainedVariation = denominator > 1.0e-12
                                           ? changeRatePerSecond * changeRatePerSecond * denominator /
                                                 sampleCount
                                           : 0.0;
            double trendR2 = totalVariation > 1.0e-12
                                 ? std::clamp(explainedVariation / totalVariation, 0.0, 1.0)
                                 : 0.0;
            double residualVariance = std::max(0.0, totalVariation - explainedVariation) / sampleCount;
            double predictionError = std::sqrt(residualVariance);

            link.hasCollectedQueueState = true;
            link.collectedQueueUpdateTimeSeconds = updateTime;
            link.collectedQueueMeanUtilization = meanUtilization;
            link.collectedQueueVarianceUtilization = varianceUtilization;
            link.collectedQueueChangeRatePerSecond = changeRatePerSecond;
            link.collectedQueueUtilization = link.queueUtilization;
            link.collectedQueuePredictionError = predictionError;
            link.collectedQueueTrendR2 = trendR2;

            queueOutput << updateTime << " " << link.label << " "
                        << meanUtilization << " "
                        << varianceUtilization << " "
                        << changeRatePerSecond << " "
                        << link.queueUtilization << " "
                        << predictionError << " "
                        << trendR2 << " "
                        << link.queueDelaySeconds * 1000.0 << " "
                        << link.bandwidthBps / 1000.0 / 1000.0 << "\n";

            link.queuePeriodStartUtilization = link.queueUtilization;
            link.queueUtilizationSum = 0.0;
            link.queueUtilizationSquaredSum = 0.0;
            link.queueSampleTimeSum = 0.0;
            link.queueSampleTimeSquaredSum = 0.0;
            link.queueSampleUtilizationTimeSum = 0.0;
            link.queueSampleCount = 0;
        }
        queueOutput.flush();
    };

    double cacheUpdateLastPeriodicFlushTime = 0.0;
    uint64_t cacheUpdatePeriodicFlushCalls = 0;
    auto flushCacheAnnouncements = [&]() {
        cdn.FlushCacheUpdateAnnouncements();
        cacheUpdateLastPeriodicFlushTime = Simulator::Now().GetSeconds();
        ++cacheUpdatePeriodicFlushCalls;
    };

    std::function<void()> updateFastLinkDynamics;
    updateFastLinkDynamics = [&]() {
        double updateTime = Simulator::Now().GetSeconds();
        uint32_t wholeSeconds = static_cast<uint32_t>(updateTime + 0.5);

        for (auto& link : dynamicLinks)
        {
            if (!link.isSatelliteLink)
            {
                continue;
            }

            if (enableIslBackgroundTraffic)
            {
                if (wholeSeconds > 0 &&
                    wholeSeconds % static_cast<uint32_t>(fluidBackgroundTargetIntervalSeconds) == 0)
                {
                    link.fluidBackgroundSegmentStartBps = link.fluidBackgroundLoadBps;
                    link.fluidBackgroundTargetBps =
                        fluidBackgroundTargetRv->GetValue(islBackgroundMinLoadGbps,
                                                          islBackgroundMaxLoadGbps) *
                        1000.0 * 1000.0 * 1000.0;
                    link.fluidBackgroundTargetUpdateTimeSeconds = updateTime;
                }
                double interpolation = std::clamp(
                    (updateTime - link.fluidBackgroundTargetUpdateTimeSeconds) /
                        fluidBackgroundTargetIntervalSeconds,
                    0.0,
                    1.0);
                link.fluidBackgroundLoadBps =
                    link.fluidBackgroundSegmentStartBps +
                    interpolation * (link.fluidBackgroundTargetBps -
                                     link.fluidBackgroundSegmentStartBps);
            }
            else
            {
                link.fluidBackgroundLoadBps = 0.0;
                link.fluidBackgroundSegmentStartBps = 0.0;
                link.fluidBackgroundTargetBps = 0.0;
            }

            if (enableVirtualQueue)
            {
                double targetUtilization =
                    (virtualQueueMinUtilization + virtualQueueMaxUtilization) / 2.0;
                double innovation =
                    queueInnovationRv->GetValue(-virtualQueueInnovationAmplitude,
                                                 virtualQueueInnovationAmplitude);
                link.queueUtilization +=
                    virtualQueueMeanReversion * (targetUtilization - link.queueUtilization) +
                    innovation;
                link.queueUtilization =
                    std::clamp(link.queueUtilization,
                               virtualQueueMinUtilization,
                               virtualQueueMaxUtilization);
                addQueueSample(link, updateTime);
            }

            link.propagationDelaySeconds = calculateInterSatelliteDelaySeconds(link, 1.0);
            applyLinkState(link, link.baseBandwidthBps);
            linkOutput << updateTime << " fast " << link.label << " "
                       << link.bandwidthBps / 1000.0 / 1000.0 << " "
                       << link.delaySeconds * 1000.0 << " "
                       << link.packetLossRate << " "
                       << satelliteLinkDelayChangeRatesMsPerSecond[link.satelliteA][link.satelliteB]
                       << " " << link.fluidBackgroundLoadBps / 1000.0 / 1000.0 / 1000.0
                       << " " << link.fluidBackgroundTargetBps / 1000.0 / 1000.0 / 1000.0
                       << "\n";
        }
        linkOutput.flush();

        if (wholeSeconds % static_cast<uint32_t>(interSatelliteDelayRateUpdateIntervalSeconds) == 0)
        {
            for (auto& link : dynamicLinks)
            {
                if (link.isSatelliteLink)
                {
                    refreshInterSatelliteDelayRate(link);
                    collectLinkDelayStateForDns(link, updateTime);
                    applyLinkState(link, link.baseBandwidthBps);
                }

                linkOutput << updateTime << " base " << link.label << " "
                           << link.bandwidthBps / 1000.0 / 1000.0 << " "
                           << link.delaySeconds * 1000.0 << " "
                           << link.packetLossRate << " "
                           << (link.isSatelliteLink
                                   ? satelliteLinkDelayChangeRatesMsPerSecond[link.satelliteA]
                                                                             [link.satelliteB]
                                   : 0.0)
                           << " " << link.fluidBackgroundLoadBps / 1000.0 / 1000.0 / 1000.0
                           << " " << link.fluidBackgroundTargetBps / 1000.0 / 1000.0 / 1000.0
                           << "\n";
            }
            linkOutput.flush();

            collectQueueStatsForDns(updateTime);
            updateSatelliteQueueDelays();
            rebuildSatelliteGraph();
            if (!schemeModules.fastNetworkStateUpdates)
            {
                updateDnsMetrics();
            }
        }
        // Retain the existing ordering relative to link updates for whole-second
        // periods, so historical integer-period runs remain comparable.
        if (wholeSecondCacheNotificationPeriod &&
            Simulator::Now().GetTimeStep() % cacheUpdateNotificationPeriod.GetTimeStep() == 0)
        {
            flushCacheAnnouncements();
        }

        Simulator::Schedule(Seconds(1.0), updateFastLinkDynamics);
    };

    Simulator::Schedule(Seconds(1.0), updateFastLinkDynamics);
    std::function<void()> updateFractionalCacheAnnouncements;
    if (!wholeSecondCacheNotificationPeriod)
    {
        // A separate timer supports subsecond periods without speeding up the
        // network-state update loop or accumulating floating-point time error.
        updateFractionalCacheAnnouncements = [&]() {
            flushCacheAnnouncements();
            Simulator::Schedule(cacheUpdateNotificationPeriod, updateFractionalCacheAnnouncements);
        };
        Simulator::Schedule(cacheUpdateNotificationPeriod, updateFractionalCacheAnnouncements);
    }
    if (schemeModules.fastNetworkStateUpdates)
    {
        Simulator::Schedule(Seconds(baseline3NetworkStateUpdateInterval),
                            updateBaseline3NetworkState);
    }

    // =============================
    // 4. 启动仿真
    // =============================
    Simulator::Stop(Seconds(simulationStopTime));
    Simulator::Run();
    if (measureSatelliteService)
    {
        std::ofstream flows(resultDir / "content-flows.csv");
        std::ofstream links(resultDir / "content-flow-links.csv");
        std::ofstream topology(resultDir / "service-topology.csv");
        satelliteServiceObserver.Write(flows, links, topology);
    }
    {
        std::ofstream counts(resultDir / "parallel-request-counts.txt");
        counts << "# userId cacheCandidateCount dnsReplies (0 means direct origin)\n";
        for (uint32_t userId = 0; userId < requestApps.size(); ++userId)
        {
            for (const auto& [count, replies] : requestApps[userId]->GetCacheCandidateCounts())
            {
                counts << userId << " " << count << " " << replies << "\n";
            }
        }
        std::ofstream config(resultDir / "parallel-request-config.txt");
        config << "testScheme " << testScheme << "\n"
               << "fixedParallelRequests " << fixedParallelRequests << "\n"
               << "maxReplyAddresses " << baseline3MaxReplyAddresses << "\n"
               << "adaptiveCandidateSelection " << schemeModules.adaptiveCandidateSelection << "\n"
               << "seed " << seed << "\nrun " << run << "\n"
               << "simulationStopTime " << simulationStopTime << "\n";
        config << "gridRows " << gridRows << "\ngridColumns " << gridColumns
               << "\nsatelliteCount " << satelliteCount << "\ncacheNodeCount " << cacheNodes.GetN()
               << "\nuserCount " << userCount << "\ncacheUpdateNotificationInterval "
               << cacheUpdateNotificationInterval << "\ndnsResolutionLogEnabled " << writeDnsResolutionLog
               << "\ndnsResolutionObservations " << dnsResolutionObservations << "\n";
        config << "dnsResolutionJournalVersion 1\ndnsQueriesUseRegisteredClientRoles 1\n";
        std::ofstream workload(resultDir / "virtual-request-config.txt");
        workload << "testScheme " << testScheme << "\n"
                 << "virtualCacheRequestRate " << virtualCacheRequestRate << "\n"
                 << "virtualCacheRequestBatchSize " << virtualCacheRequestBatchSize << "\n"
                 << "effectiveVirtualRequestsPerSecondPerCache "
                 << virtualCacheRequestRate * virtualCacheRequestBatchSize << "\n"
                 << "cacheCapacityBytes " << cacheCapacityBytes << "\n"
                 << "effectiveCacheCapacityBytes " << effectiveCacheCapacityBytes << "\n"
                 << "cacheUpdateAnnouncementMode " << cacheUpdateAnnouncementMode << "\n"
                 << "cacheUpdateAnnouncementModeOverride " << cacheUpdateAnnouncementModeOverride << "\n"
                 << "immediateUpdatePerPacket " << immediateUpdatePerPacket << "\n"
                 << "immediateUpdateSegmentBytes " << immediateUpdateSegmentBytes << "\n"
                 << "cacheUpdateNotificationInterval " << cacheUpdateNotificationInterval << "\n"
                 << "cacheUpdateLastPeriodicFlushTime " << std::setprecision(12)
                 << cacheUpdateLastPeriodicFlushTime << "\n"
                 << "cacheUpdatePeriodicFlushCalls " << cacheUpdatePeriodicFlushCalls << "\n"
                 << "popularityCenterShift " << popularityCenterShift << "\n"
                 << "popularityUpdateInterval " << popularityUpdateInterval << "\n"
                 << "simulationStopTime " << simulationStopTime << "\n"
                 << "seed " << seed << "\nrun " << run << "\n"
                 << "fixedParallelRequests " << fixedParallelRequests << "\n";
        workload << "gridRows " << gridRows << "\ngridColumns " << gridColumns
                 << "\nsatelliteCount " << satelliteCount << "\ncacheNodeCount " << cacheNodes.GetN()
                 << "\nuserCount " << userCount << "\n";
    }
    if (measureControlOverhead)
    {
        std::ofstream wire(resultDir / "control-ip-overhead.csv");
        controlObserver.Write(wire);
        std::ofstream accounting(resultDir / "overhead-accounting.txt");
        accounting << "simulationSeconds " << simulationStopTime << '\n'
                   << "accountingVersion 2\n"
                   << "observerVersion 2\n"
                   << "immediateUpdatePerPacket " << immediateUpdatePerPacket << '\n'
                   << "immediateUpdateSegmentBytes " << immediateUpdateSegmentBytes << '\n'
                   << "networkInformationAccounting model_generic\n"
                   << "networkInformationPacketsImplemented 0\n"
                   << "ocrTableDistributionPacketsImplemented 0\n"
                   << "ocrFullVectorAccountingAssumption dense_full_vectors_k_copies\n"
                   << "cacheUpdateAnnouncementMode " << cacheUpdateAnnouncementMode << '\n'
                   << "cacheUpdateNotificationInterval " << cacheUpdateNotificationInterval << '\n'
                   << "cacheUpdateLastPeriodicFlushTime " << std::setprecision(12)
                   << cacheUpdateLastPeriodicFlushTime << '\n'
                   << "cacheUpdatePeriodicFlushCalls " << cacheUpdatePeriodicFlushCalls << '\n'
                   << "networkStateCollectionInterval "
                   << (schemeModules.fastNetworkStateUpdates
                           ? baseline3NetworkStateUpdateInterval
                           : interSatelliteDelayRateUpdateIntervalSeconds)
                   << '\n'
                   << "cacheNodeCount " << cacheNodes.GetN() << '\n'
                   << "catalogSize " << catalogSize << '\n'
                   << "ocrPopularityRefreshes " << ocrPopularityRefreshes << '\n'
                   << "ocrPopularityVectorBytesInMemory " << ocrPopularityVectorBytes << '\n'
                   << "ocrCollectionPayloadBytes " << ocrCollectionPayloadBytes << '\n'
                   << "ocrDistributionPayloadBytes " << ocrDistributionPayloadBytes << '\n';
    }
    CdnControlPlaneOverheadStats cdnOverheadStats = cdn.GetControlPlaneOverheadStats();
    WriteCommunicationOverheadSummary(overheadOutputPath,
                                      testScheme,
                                      enableCacheUpdateAnnouncementsForScheme,
                                      cacheUpdateAnnouncementMode,
                                      cdnOverheadStats,
                                      requestApps,
                                      networkStateCollectionLogicalPackets,
                                      networkStateCollectionLogicalBytes);
    WriteCacheHitSummary(requestOutputPath,
                         summaryOutputPath,
                         largeContentSize,
                         mediumContentSize,
                         smallContentSize,
                         testScheme,
                         cacheCapacityBytes,
                         effectiveCacheCapacityBytes,
                         virtualCacheRequestRate,
                         satelliteCount,
                         cdnOverheadStats,
                         networkStateCollectionLogicalPackets,
                         networkStateCollectionLogicalBytes);
    WriteCacheNotificationSummary(resultDir, requestApps);
    Simulator::Destroy();

    return 0;
}
