#include "ns3/cache-application.h"
#include "ns3/cdn-overhead-observer.h"
#include "ns3/core-module.h"
#include "ns3/dns-server-application.h"
#include "ns3/error-model.h"
#include "ns3/internet-module.h"
#include "ns3/network-module.h"
#include "ns3/point-to-point-module.h"

#include <algorithm>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

using namespace ns3;

namespace
{

constexpr uint32_t kRecordBytes = 24;
constexpr uint32_t kContentBytes = 128;

class OneDataDropErrorModel : public ErrorModel
{
  public:
    static TypeId GetTypeId()
    {
        static TypeId tid = TypeId("ns3::CdnUpdateOneDataDropErrorModel")
                                .SetParent<ErrorModel>()
                                .AddConstructor<OneDataDropErrorModel>();
        return tid;
    }

    void ArmFirstData(uint64_t uid)
    {
        if (!m_armed && !m_dropped)
        {
            m_uid = uid;
            m_armed = true;
        }
    }

    bool Dropped() const
    {
        return m_dropped;
    }

  private:
    bool DoCorrupt(Ptr<Packet> packet) override
    {
        if (m_armed && !m_dropped && packet->GetUid() == m_uid)
        {
            m_dropped = true;
            return true;
        }
        return false;
    }

    void DoReset() override
    {
        m_armed = false;
        m_dropped = false;
    }

    uint64_t m_uid = 0;
    bool m_armed = false;
    bool m_dropped = false;
};

struct SourceTraffic
{
    Ipv4Address cacheAddress;
    Ipv4Address dnsAddress;
    uint64_t totalIpPackets = 0;
    uint64_t totalIpBytes = 0;
    uint64_t dataIpPackets = 0;
    uint64_t dataIpBytes = 0;
    uint64_t dataPayloadBytes = 0;
    uint64_t pureAckIpPackets = 0;
    uint64_t pureAckIpBytes = 0;
    uint64_t dnsAckIpPackets = 0;
    uint64_t dnsAckIpBytes = 0;
    uint64_t otherControlIpPackets = 0;
    uint64_t otherControlIpBytes = 0;
    uint64_t toServicePackets = 0;
    uint64_t toServiceBytes = 0;
    uint64_t fromServicePackets = 0;
    uint64_t fromServiceBytes = 0;
    uint64_t retransmittedPackets = 0;
    uint64_t retransmittedPayloadBytes = 0;
    Ptr<OneDataDropErrorModel> dropper;
    std::vector<uint32_t> dataPayloadSizes;
    std::map<uint32_t, uint32_t> dataSequences;

    void Tx(Ptr<const Packet> packet, Ptr<Ipv4>, uint32_t)
    {
        auto copy = packet->Copy();
        Ipv4Header ip;
        copy->RemoveHeader(ip);
        if (ip.GetProtocol() != 6 || ip.GetFragmentOffset() != 0)
        {
            return;
        }
        TcpHeader tcp;
        copy->RemoveHeader(tcp);
        if (tcp.GetSourcePort() != 5000 && tcp.GetDestinationPort() != 5000)
        {
            return;
        }
        NS_ABORT_MSG_IF(ip.GetSource() != cacheAddress && ip.GetSource() != dnsAddress,
                        "Unexpected endpoint in the two-node control topology");
        ++totalIpPackets;
        totalIpBytes += packet->GetSize();
        if (tcp.GetDestinationPort() == 5000)
        {
            ++toServicePackets;
            toServiceBytes += packet->GetSize();
        }
        else
        {
            ++fromServicePackets;
            fromServiceBytes += packet->GetSize();
        }
        const uint32_t payload = copy->GetSize();
        if (payload > 0)
        {
            NS_ABORT_MSG_IF(ip.GetSource() != cacheAddress,
                            "The DNS must not originate update payload");
            ++dataIpPackets;
            dataIpBytes += packet->GetSize();
            dataPayloadBytes += payload;
            dataPayloadSizes.push_back(payload);
            const auto [entry, inserted] =
                dataSequences.emplace(tcp.GetSequenceNumber().GetValue(), payload);
            if (!inserted)
            {
                NS_ABORT_MSG_IF(!dropper || entry->second != payload,
                                "Unexpected or resegmented regression retransmission");
                ++retransmittedPackets;
                retransmittedPayloadBytes += payload;
            }
            if (dropper)
            {
                dropper->ArmFirstData(packet->GetUid());
            }
        }
        else if ((tcp.GetFlags() & TcpHeader::ACK) &&
                 !(tcp.GetFlags() & (TcpHeader::SYN | TcpHeader::FIN | TcpHeader::RST)))
        {
            ++pureAckIpPackets;
            pureAckIpBytes += packet->GetSize();
            if (ip.GetSource() == dnsAddress)
            {
                ++dnsAckIpPackets;
                dnsAckIpBytes += packet->GetSize();
            }
        }
        else
        {
            ++otherControlIpPackets;
            otherControlIpBytes += packet->GetSize();
        }
    }
};

void
CheckObserver(const CdnOverheadObserver& observer, const SourceTraffic& traffic)
{
    std::ostringstream output;
    observer.Write(output);
    std::istringstream input(output.str());
    std::string line, value;
    std::getline(input, line);
    std::vector<std::string> columns;
    std::istringstream header(line);
    while (std::getline(header, value, ','))
    {
        columns.push_back(value);
    }
    std::map<std::string, uint64_t> values;
    while (std::getline(input, line))
    {
        std::istringstream row(line);
        std::getline(row, value, ',');
        if (value != "cacheControl")
        {
            continue;
        }
        for (size_t column = 1; column < columns.size(); ++column)
        {
            NS_ABORT_MSG_IF(!std::getline(row, value, ','), "Observer CSV row is incomplete");
            values[columns[column]] = std::stoull(value);
        }
    }
    const uint64_t recordPackets =
        std::count(traffic.dataPayloadSizes.begin(), traffic.dataPayloadSizes.end(), kRecordBytes);
    uint64_t uniquePayloadBytes = 0;
    for (const auto& entry : traffic.dataSequences)
    {
        uniquePayloadBytes += entry.second;
    }
    const std::map<std::string, uint64_t> expected = {
        {"sourceIpPackets", traffic.totalIpPackets},
        {"sourceIpBytes", traffic.totalIpBytes},
        {"hopIpPackets", traffic.totalIpPackets},
        {"hopIpBytes", traffic.totalIpBytes},
        {"sourceDataIpPackets", traffic.dataIpPackets},
        {"sourceDataIpBytes", traffic.dataIpBytes},
        {"sourceDataPayloadBytes", traffic.dataPayloadBytes},
        {"sourcePureAckPackets", traffic.pureAckIpPackets},
        {"sourcePureAckBytes", traffic.pureAckIpBytes},
        {"sourceOtherControlPackets", traffic.otherControlIpPackets},
        {"sourceOtherControlBytes", traffic.otherControlIpBytes},
        {"sourceToServicePackets", traffic.toServicePackets},
        {"sourceToServiceBytes", traffic.toServiceBytes},
        {"sourceFromServicePackets", traffic.fromServicePackets},
        {"sourceFromServiceBytes", traffic.fromServiceBytes},
        {"source24ByteDataPackets", recordPackets},
        {"sourceOtherSizeDataPackets", traffic.dataIpPackets - recordPackets},
        {"minDataPayloadBytes", *std::min_element(traffic.dataPayloadSizes.begin(),
                                                 traffic.dataPayloadSizes.end())},
        {"maxDataPayloadBytes", *std::max_element(traffic.dataPayloadSizes.begin(),
                                                 traffic.dataPayloadSizes.end())},
        {"sourceRetransmittedPackets", traffic.retransmittedPackets},
        {"sourceRetransmittedPayloadBytes", traffic.retransmittedPayloadBytes},
        {"sourceUniqueDataPayloadBytes", uniquePayloadBytes},
        {"sourceIpTcpHeaderBytes", traffic.totalIpBytes - traffic.dataPayloadBytes},
    };
    for (const auto& [column, expectedValue] : expected)
    {
        NS_ABORT_MSG_IF(values.count(column) == 0 || values.at(column) != expectedValue,
                        "Independent observer disagreement for " << column);
    }
    NS_ABORT_MSG_IF(traffic.totalIpBytes != traffic.dataIpBytes + traffic.pureAckIpBytes +
                                              traffic.otherControlIpBytes,
                    "Data, receipts and control traffic do not partition the source total");
}

SourceTraffic
RunScenario(const std::string& name, bool strict, bool deferred, bool evictions,
            bool dropFirstData = false)
{
    RngSeedManager::SetSeed(1);
    RngSeedManager::SetRun(1);
    NodeContainer nodes;
    nodes.Create(2);
    InternetStackHelper internet;
    internet.Install(nodes);
    PointToPointHelper link;
    link.SetDeviceAttribute("DataRate", StringValue("1Gbps"));
    link.SetChannelAttribute("Delay", StringValue("1ms"));
    auto devices = link.Install(nodes);
    Ipv4AddressHelper addresses;
    addresses.SetBase("10.81.0.0", "255.255.255.0");
    const auto interfaces = addresses.Assign(devices);
    Ipv4GlobalRoutingHelper::PopulateRoutingTables();
    const InetSocketAddress cacheEndpoint(interfaces.GetAddress(0), 6000);

    auto dns = CreateObject<DnsServerApplication>();
    dns->SetAttribute("Local",
                      AddressValue(InetSocketAddress(Ipv4Address::GetAny(), 5000)));
    nodes.Get(1)->AddApplication(dns);
    dns->SetStartTime(Seconds(0));

    auto cache = CreateObject<CacheApplication>();
    cache->SetAttribute("Local", AddressValue(cacheEndpoint));
    cache->SetAttribute("CacheSize",
                        UintegerValue(evictions ? 2 * kContentBytes : 64 * 1024));
    cache->SetAttribute("ImmediateUpdatePerPacket", BooleanValue(strict));
    cache->SetDnsServer(InetSocketAddress(interfaces.GetAddress(1), 5000));
    cache->SetAdvertisedCacheAddress(cacheEndpoint);
    cache->SetDnsUpdateAnnouncementMode(deferred ? "Deferred" : "Immediate");
    nodes.Get(0)->AddApplication(cache);
    cache->SetStartTime(Seconds(0));

    SourceTraffic traffic;
    traffic.cacheAddress = interfaces.GetAddress(0);
    traffic.dnsAddress = interfaces.GetAddress(1);
    if (dropFirstData)
    {
        traffic.dropper = CreateObject<OneDataDropErrorModel>();
        devices.Get(1)->SetAttribute("ReceiveErrorModel", PointerValue(traffic.dropper));
    }
    for (auto node = nodes.Begin(); node != nodes.End(); ++node)
    {
        (*node)->GetObject<Ipv4>()->TraceConnectWithoutContext(
            "Tx", MakeCallback(&SourceTraffic::Tx, &traffic));
    }
    CdnOverheadObserver observer;
    NodeContainer noUsers;
    observer.Attach(nodes, noUsers);

    // All changes occur inside one event, as happens when a virtual batch has
    // multiple misses. The strict behavior must not depend on app time spacing.
    const uint32_t contentCount = evictions ? 4 : 20;
    const uint32_t recordCount = evictions ? 6 : 20;
    Simulator::Schedule(MilliSeconds(20), [cache, contentCount]() {
        for (uint32_t id = 1; id <= contentCount; ++id)
        {
            cache->PreloadContent(id, kContentBytes);
        }
    });
    if (deferred)
    {
        Simulator::Schedule(MilliSeconds(30), [cache]() {
            cache->FlushPendingCacheContentUpdates();
        });
    }
    Simulator::Schedule(MilliSeconds(40), [&nodes]() {
        auto contentSocket = Socket::CreateSocket(nodes.Get(0), TcpSocketFactory::GetTypeId());
        UintegerValue segmentSize;
        contentSocket->GetAttribute("SegmentSize", segmentSize);
        NS_ABORT_MSG_IF(segmentSize.Get() != 1448,
                        "Immediate update packetization changed the global/content MSS");
        contentSocket->Close();
    });
    Simulator::Stop(Seconds(dropFirstData ? 3 : 1));
    Simulator::Run();

    NS_ABORT_MSG_IF(cache->GetDnsUpdateTxBytes() != recordCount * kRecordBytes ||
                        dns->GetCacheUpdateRxBytes() != recordCount * kRecordBytes ||
                        dns->GetCacheUpdateRxPackets() != recordCount,
                    "Generated update records did not arrive completely");
    NS_ABORT_MSG_IF(cache->GetDnsUpdateTxPackets() != (deferred ? 1 : recordCount),
                    "Application update/aggregate Send count changed");
    NS_ABORT_MSG_IF(traffic.dataPayloadBytes - traffic.retransmittedPayloadBytes !=
                        recordCount * kRecordBytes,
                    "Unique emitted update payload differs from application records");
    if (dropFirstData)
    {
        NS_ABORT_MSG_IF(!traffic.dropper->Dropped() || traffic.retransmittedPackets == 0 ||
                            traffic.retransmittedPayloadBytes == 0,
                        "Deterministic data loss did not exercise retransmission accounting");
        NS_ABORT_MSG_IF(traffic.dataSequences.size() != recordCount,
                        "Loss recovery changed the unique 24-byte update records");
    }
    NS_ABORT_MSG_IF(traffic.dnsAckIpPackets == 0 || traffic.dnsAckIpBytes == 0,
                    "DNS TCP receipts were not observed or counted");
    NS_ABORT_MSG_IF(traffic.totalIpBytes <= traffic.dataIpBytes ||
                        traffic.totalIpBytes < traffic.dataIpBytes + traffic.pureAckIpBytes,
                    "Total communication omitted reverse/control traffic");
    for (uint32_t id = 1; id <= contentCount; ++id)
    {
        const bool present = !evictions || id > 2;
        NS_ABORT_MSG_IF(dns->HasCacheContent(cacheEndpoint, id) != present,
                        "DNS did not preserve insertion/eviction state");
    }
    if (strict && !deferred)
    {
        NS_ABORT_MSG_IF((!dropFirstData && traffic.dataIpPackets != recordCount) ||
                            !std::all_of(traffic.dataPayloadSizes.begin(),
                                         traffic.dataPayloadSizes.end(),
                                         [](uint32_t size) { return size == kRecordBytes; }),
                        "Immediate updates coalesced or split across TCP data segments");
    }
    else
    {
        NS_ABORT_MSG_IF(traffic.dataIpPackets >= recordCount ||
                            *std::max_element(traffic.dataPayloadSizes.begin(),
                                              traffic.dataPayloadSizes.end()) <= kRecordBytes,
                        "Regression did not exercise transport coalescing/normal aggregation");
    }
    CheckObserver(observer, traffic);
    std::cout << "PASS " << name << " records=" << recordCount
              << " dataIpPackets=" << traffic.dataIpPackets
              << " dataPayloadBytes=" << traffic.dataPayloadBytes
              << " retransmittedPayloadBytes=" << traffic.retransmittedPayloadBytes
              << " reverseAckIpBytes=" << traffic.dnsAckIpBytes
              << " totalSourceIpBytes=" << traffic.totalIpBytes
              << " observerAgreement=1\n";
    Simulator::Destroy();
    return traffic;
}

} // namespace

int
main(int argc, char* argv[])
{
    CommandLine cmd(__FILE__);
    cmd.Parse(argc, argv);
    Config::SetDefault("ns3::TcpL4Protocol::SocketType", TypeIdValue(TcpBbr::GetTypeId()));
    Config::SetDefault("ns3::TcpSocket::SegmentSize", UintegerValue(1448));
    Config::SetDefault("ns3::TcpSocket::TcpNoDelay", BooleanValue(true));
    const auto legacy = RunScenario("legacy-same-event-coalescing", false, false, false);
    const auto strict = RunScenario("strict-same-event-insertions", true, false, false);
    NS_ABORT_MSG_IF(strict.totalIpBytes <= legacy.totalIpBytes,
                    "One-update-per-packet did not account for the extra TCP/IP traffic");
    RunScenario("strict-insertions-and-evictions", true, false, true);
    RunScenario("deferred-report-keeps-normal-segmentation", true, true, false);
    RunScenario("strict-one-data-loss-retransmission", true, false, false, true);
}
