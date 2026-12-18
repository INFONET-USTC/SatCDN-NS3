#include "ns3/applications-module.h"
#include "ns3/core-module.h"
#include "ns3/internet-module.h"
#include "ns3/network-module.h"
#include "ns3/point-to-point-module.h"
#include "ns3/cdn-helper.h"

#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>

using namespace ns3;

namespace {

enum class Scenario { Alias, Contexts, Unreported, Flushed, StaleSelection,
                      NoReplica, PolicyOrigin, LaterEviction, Hit };

std::string
OriginalColumns(const std::filesystem::path& path)
{
    std::ifstream in(path);
    std::ostringstream out;
    std::string line;
    while (std::getline(in, line))
    {
        std::istringstream row(line);
        for (uint32_t i = 0; i < 16; ++i)
        {
            std::string field;
            NS_ABORT_MSG_IF(!(row >> field), "Incomplete regression transfer row");
            out << field << " ";
        }
        out << "\n";
    }
    return out.str();
}

void
RunScenario(Scenario scenario, const std::filesystem::path& directory, bool observe = true)
{
    RngSeedManager::SetSeed(1);
    RngSeedManager::SetRun(1);
    NodeContainer users, dns, caches, origin;
    users.Create(2); dns.Create(1); caches.Create(2); origin.Create(1);
    InternetStackHelper internet;
    internet.Install(users); internet.Install(dns); internet.Install(caches); internet.Install(origin);
    PointToPointHelper p2p;
    p2p.SetDeviceAttribute("DataRate", StringValue("1Gbps"));
    p2p.SetChannelAttribute("Delay", StringValue("1ms"));
    uint32_t subnet = 1;
    auto connect = [&](Ptr<Node> leaf) {
        const auto devices = p2p.Install(leaf, dns.Get(0));
        Ipv4AddressHelper address;
        std::ostringstream base;
        base << "10.71." << subnet++ << ".0";
        address.SetBase(base.str().c_str(), "255.255.255.0");
        return address.Assign(devices).GetAddress(0);
    };
    std::vector<Ipv4Address> userIps;
    for (auto node = users.Begin(); node != users.End(); ++node) userIps.push_back(connect(*node));
    for (auto node = caches.Begin(); node != caches.End(); ++node) connect(*node);
    const InetSocketAddress originA(connect(origin.Get(0)), 7000);
    const InetSocketAddress originB(connect(origin.Get(0)), 7000);
    Ipv4GlobalRoutingHelper::PopulateRoutingTables();
    CdnHelper cdn(dns, caches, origin, users);
    cdn.SetDnsSelectionPolicy(scenario == Scenario::PolicyOrigin ? "OCR" : "OFN");
    cdn.SetCacheUpdateAnnouncementMode("Disabled");
    cdn.InstallDnsServer(5000);
    cdn.InstallCacheServers(4096, 6000);
    cdn.SetOriginCatalog(3, 4096);
    cdn.InstallOriginServers(7000);
    cdn.SetOriginFallbackAddress(originA);
    auto cache0 = DynamicCast<CacheApplication>(caches.Get(0)->GetApplication(0));
    if (scenario == Scenario::StaleSelection || scenario == Scenario::NoReplica ||
        scenario == Scenario::LaterEviction || scenario == Scenario::Hit)
        cdn.PreloadCacheContent(0, 1, 4096);
    if (scenario == Scenario::StaleSelection || scenario == Scenario::LaterEviction)
        cdn.PreloadCacheContent(1, 1, 4096);
    cdn.SetCacheUpdateAnnouncementMode("Deferred");
    // Apply changes after the cache->DNS handshake, which flushes any pending
    // startup updates. These cases test delayed notifications during operation.
    if (scenario == Scenario::Unreported || scenario == Scenario::Flushed || scenario == Scenario::PolicyOrigin)
        Simulator::Schedule(MilliSeconds(20), [cache0]() { cache0->PreloadContent(1, 4096); });
    if (scenario == Scenario::Flushed)
        Simulator::Schedule(MilliSeconds(30), [&cdn]() { cdn.FlushCacheUpdateAnnouncements(); });
    if (scenario == Scenario::StaleSelection || scenario == Scenario::NoReplica)
        Simulator::Schedule(MilliSeconds(20), [cache0]() { cache0->PreloadContent(2, 4096); });

    std::filesystem::create_directories(directory);
    std::vector<Ptr<ClientApplication>> apps;
    std::map<Ipv4Address, Ptr<ClientApplication>> byAddress;
    const uint32_t count = scenario == Scenario::Contexts ? 2 : 1;
    for (uint32_t i = 0; i < count; ++i)
    {
        auto app = CreateObject<ClientApplication>();
        app->SetAttribute("Local", AddressValue(InetSocketAddress(Ipv4Address::GetAny(), 0)));
        app->SetDnsServer(InetSocketAddress(dns.Get(0)->GetObject<Ipv4>()->GetAddress(1, 0).GetLocal(), 5000));
        // Alias test deliberately receives originA while preferring originB.
        const auto preferred = (scenario == Scenario::Alias || i == 1) ? originB : originA;
        app->SetOriginFallback(preferred);
        app->RegisterOriginEndpoint(originA);
        app->RegisterOriginEndpoint(originB);
        app->SetRequestList({1});
        auto path = directory / ("user-" + std::to_string(i) + ".txt");
        std::ofstream(path).close();
        app->SetResultOutput(path.string(), i * 100, 0, i);
        users.Get(i)->AddApplication(app);
        app->SetStartTime(MilliSeconds(50));
        app->SetStopTime(Seconds(1));
        if (scenario != Scenario::Alias) cdn.SetClientOriginFallback(i, preferred);
        apps.push_back(app);
        byAddress[userIps[i]] = app;
    }
    // Changing a legacy global fallback must not overwrite registered clients.
    if (scenario == Scenario::Contexts)
        Simulator::Schedule(MilliSeconds(51), [&cdn, originB]() { cdn.SetOriginFallbackAddress(originB); });
    if (observe)
        cdn.SetDnsResolutionObserver([&](Ipv4Address client, uint32_t content,
                                        const CacheResolutionObservation& observation) {
            byAddress.at(client)->SetCacheResolutionObservation(content, observation);
            if (scenario == Scenario::LaterEviction)
                Simulator::ScheduleNow([cache0]() { cache0->PreloadContent(2, 4096); });
        });
    else
        cdn.SetDnsResolutionObserver({});
    Simulator::Stop(Seconds(.5));
    Simulator::Run();
    for (uint32_t i = 0; i < apps.size(); ++i)
    {
        const auto& stats = apps[i]->GetCacheMissNotificationStats();
        NS_ABORT_MSG_IF(stats.completedRequests != 1, "Regression request did not complete");
        NS_ABORT_MSG_IF(stats.duplicateOriginAttemptRequests != 0, "Duplicate origin connection");
        if (scenario == Scenario::Hit || scenario == Scenario::Flushed)
            NS_ABORT_MSG_IF(stats.completedMisses != 0 || stats.originConnectionAttempts != 0,
                            "Available notified cache was not used");
        else
            NS_ABORT_MSG_IF(stats.completedMisses != 1 || stats.originConnectionAttempts != 1,
                            "Origin miss did not use exactly one origin connection");
        if (scenario == Scenario::Alias)
            NS_ABORT_MSG_IF(stats.originAliasReplies != 1 || stats.cacheMissResponses != 0 ||
                            apps[i]->GetCacheCandidateCounts().count(0) != 1,
                            "Origin alias was misclassified as a cache");
        if (scenario == Scenario::Contexts)
            NS_ABORT_MSG_IF(stats.originAliasReplies != 0, "DNS ignored per-client origin context");
        if (observe)
        {
            NS_ABORT_MSG_IF(stats.observedCompletedRequests != 1, "Missing DNS observation");
            NS_ABORT_MSG_IF(stats.notificationRelatedMisses !=
                               (scenario == Scenario::Unreported || scenario == Scenario::StaleSelection),
                            "Incorrect notification-related miss attribution");
            if (scenario == Scenario::Unreported)
                NS_ABORT_MSG_IF(stats.unreportedLiveCopyMisses != 1, "Unreported insertion not counted");
            if (scenario == Scenario::StaleSelection)
                NS_ABORT_MSG_IF(stats.staleSelectionMisses != 1, "Stale selection not counted");
            if (scenario == Scenario::NoReplica)
                NS_ABORT_MSG_IF(stats.noReplicaMisses != 1 || stats.missesWithStaleSelectedEntries != 1,
                                "Unavoidable miss confused with stale-directory overhead");
            if (scenario == Scenario::PolicyOrigin || scenario == Scenario::LaterEviction)
                NS_ABORT_MSG_IF(stats.otherMisses != 1, "Policy or post-resolution miss misattributed");
        }
    }
    Simulator::Destroy();
    std::cout << "PASS " << directory.filename() << "\n";
}

void
RunQueryFramingScenario(const std::filesystem::path& directory)
{
    RngSeedManager::SetSeed(1);
    RngSeedManager::SetRun(1);
    NodeContainer users, dns, caches, origin;
    users.Create(1); dns.Create(1); caches.Create(1); origin.Create(1);
    InternetStackHelper internet;
    internet.Install(users); internet.Install(dns); internet.Install(caches); internet.Install(origin);
    PointToPointHelper p2p;
    p2p.SetDeviceAttribute("DataRate", StringValue("1Gbps"));
    p2p.SetChannelAttribute("Delay", StringValue("1ms"));
    uint32_t subnet = 1;
    auto connect = [&](Ptr<Node> leaf) {
        auto devices = p2p.Install(leaf, dns.Get(0));
        Ipv4AddressHelper address;
        std::ostringstream base;
        base << "10.72." << subnet++ << ".0";
        address.SetBase(base.str().c_str(), "255.255.255.0");
        return address.Assign(devices);
    };
    connect(users.Get(0));
    // Use the user's second interface to cover helper registration of every
    // interface, independently of per-client origin fallback registration.
    auto userSecondLink = connect(users.Get(0));
    connect(caches.Get(0));
    const InetSocketAddress originAddress(connect(origin.Get(0)).GetAddress(0), 7000);
    Ipv4GlobalRoutingHelper::PopulateRoutingTables();
    CdnHelper cdn(dns, caches, origin, users);
    cdn.SetDnsSelectionPolicy("OFN");
    cdn.SetCacheUpdateAnnouncementMode("Disabled");
    cdn.InstallDnsServer(5000);
    cdn.InstallCacheServers(3 * 4096, 6000);
    cdn.SetOriginCatalog(800, 4096);
    cdn.InstallOriginServers(7000);
    cdn.SetOriginFallbackAddress(originAddress);
    cdn.PreloadCacheContent(0, 254, 4096);
    cdn.SetCacheUpdateAnnouncementMode("Immediate");
    auto cache = DynamicCast<CacheApplication>(caches.Get(0)->GetApplication(0));
    // Both cache updates carry the 0xfe update tag while the client reuses its
    // persistent query stream for content IDs with the same first byte.
    Simulator::Schedule(MilliSeconds(25), [cache]() { cache->PreloadContent(510, 4096); });
    Simulator::Schedule(MilliSeconds(35), [cache]() { cache->PreloadContent(766, 4096); });
    std::filesystem::create_directories(directory);
    auto output = directory / "requests.txt";
    std::ofstream(output).close();
    auto app = CreateObject<ClientApplication>();
    app->SetAttribute("Local", AddressValue(InetSocketAddress(userSecondLink.GetAddress(0), 0)));
    app->SetDnsServer(InetSocketAddress(userSecondLink.GetAddress(1), 5000));
    app->SetOriginFallback(originAddress);
    app->SetRequestList({254, 510, 766, 1});
    app->SetResultOutput(output.string(), 0, 0, 0);
    users.Get(0)->AddApplication(app);
    app->SetStartTime(MilliSeconds(20));
    app->SetStopTime(Seconds(1));
    std::vector<uint32_t> observedContents;
    cdn.SetDnsResolutionObserver(
        [&](Ipv4Address client, uint32_t content, const CacheResolutionObservation& observation) {
            NS_ABORT_MSG_IF(client != userSecondLink.GetAddress(0),
                            "Query did not use the registered secondary client interface");
            observedContents.push_back(content);
            app->SetCacheResolutionObservation(content, observation);
        });
    Simulator::Stop(Seconds(.5));
    Simulator::Run();
    const auto& stats = app->GetCacheMissNotificationStats();
    const auto overhead = cdn.GetControlPlaneOverheadStats();
    NS_ABORT_MSG_IF(stats.completedRequests != 4 || stats.observedCompletedRequests != 4,
                    "0xfe-prefixed query sequence stalled or lost an observation");
    NS_ABORT_MSG_IF(observedContents != std::vector<uint32_t>({254, 510, 766, 1}),
                    "DNS query IDs were interpreted as cache-update messages");
    NS_ABORT_MSG_IF(app->GetDnsQueryTxPackets() != 4 || app->GetDnsQueryTxBytes() != 16 ||
                        overhead.dnsQueryRxPackets != 4 || overhead.dnsQueryRxBytes != 16 ||
                        overhead.dnsReplyTxPackets != 4 || overhead.dnsReplyTxBytes != 28,
                    "DNS query/reply wire framing or counts changed");
    NS_ABORT_MSG_IF(overhead.cacheUpdateTxPackets != 2 || overhead.cacheUpdateTxBytes != 48 ||
                        overhead.cacheUpdateRxPackets != 2 || overhead.cacheUpdateRxBytes != 48,
                    "Concurrent 24-byte cache updates were misinterpreted as queries");
    NS_ABORT_MSG_IF(!cdn.CacheHasContent(0, 510) || !cdn.CacheHasContent(0, 766),
                    "Cache insertion did not preserve the actual content");
    auto dnsApp = DynamicCast<DnsServerApplication>(dns.Get(0)->GetApplication(0));
    NS_ABORT_MSG_IF(!dnsApp->HasCacheContent(cdn.GetCacheAddress(0), 510) ||
                        !dnsApp->HasCacheContent(cdn.GetCacheAddress(0), 766),
                    "Cache update records did not reach the DNS directory");
    NS_ABORT_MSG_IF(stats.duplicateOriginAttemptRequests != 0,
                    "Query framing fix introduced duplicate origin connections");
    Simulator::Destroy();
    std::cout << "PASS " << directory.filename()
              << " queries=4 queryBytes=16 replies=4 cacheUpdates=2 cacheUpdateBytes=48\n";
}

} // namespace

int main(int argc, char* argv[])
{
    std::string output = "/tmp/ns3-cdn-notification-regression";
    CommandLine cmd(__FILE__);
    cmd.AddValue("output", "Regression result directory", output);
    cmd.Parse(argc, argv);
    const std::filesystem::path root(output);
    for (const auto& [name, scenario] : std::vector<std::pair<std::string, Scenario>>{
        {"origin-alias", Scenario::Alias}, {"client-contexts", Scenario::Contexts},
        {"unreported-insert", Scenario::Unreported}, {"notified-insert", Scenario::Flushed},
        {"stale-selected-entry", Scenario::StaleSelection}, {"no-replica", Scenario::NoReplica},
        {"policy-origin", Scenario::PolicyOrigin}, {"post-resolution-eviction", Scenario::LaterEviction}})
        RunScenario(scenario, root / name);
    RunScenario(Scenario::Hit, root / "observer-on");
    RunScenario(Scenario::Hit, root / "observer-off", false);
    NS_ABORT_MSG_IF(OriginalColumns(root / "observer-on/user-0.txt") !=
                        OriginalColumns(root / "observer-off/user-0.txt"),
                    "Observer changed data-plane transfer records");
    std::cout << "PASS passive observation preserves original transfer columns\n";
    RunQueryFramingScenario(root / "query-cache-tag-collision");
}
