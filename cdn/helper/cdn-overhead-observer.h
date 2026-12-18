#ifndef CDN_OVERHEAD_OBSERVER_H
#define CDN_OVERHEAD_OBSERVER_H

#include "ns3/ipv4.h"
#include "ns3/ipv4-header.h"
#include "ns3/node-container.h"
#include "ns3/tcp-header.h"
#include "ns3/packet.h"
#include <algorithm>
#include <cstdint>
#include <iterator>
#include <map>
#include <ostream>
#include <string>
#include <tuple>

namespace ns3 {

// Passive IPv4 observer. Does not inject packets, consume random numbers or
// schedule events. Port 5000 is the shared DNS/query/cache-announcement service.
class CdnOverheadObserver
{
public:
  void Attach(const NodeContainer& nodes, const NodeContainer& users)
  {
    for (auto i = nodes.Begin(); i != nodes.End(); ++i)
      {
        auto ipv4 = (*i)->GetObject<Ipv4>();
        for (uint32_t j = 0; j < ipv4->GetNInterfaces(); ++j)
          for (uint32_t k = 0; k < ipv4->GetNAddresses(j); ++k)
            m_owners[ipv4->GetAddress(j, k).GetLocal()] = (*i)->GetId();
        ipv4->TraceConnectWithoutContext("Tx", MakeCallback(&CdnOverheadObserver::Tx, this));
      }
    for (auto i = users.Begin(); i != users.End(); ++i)
      m_users[(*i)->GetId()] = true;
  }

  void Write(std::ostream& out) const
  {
    out << "category,sourceIpPackets,sourceIpBytes,hopIpPackets,hopIpBytes,"
           "sourceDataIpPackets,sourceDataIpBytes,sourceDataPayloadBytes,"
           "sourcePureAckPackets,sourcePureAckBytes,"
           "sourceOtherControlPackets,sourceOtherControlBytes,"
           "sourceToServicePackets,sourceToServiceBytes,"
           "sourceFromServicePackets,sourceFromServiceBytes,"
           "source24ByteDataPackets,sourceOtherSizeDataPackets,"
           "minDataPayloadBytes,maxDataPayloadBytes,"
           "sourceRetransmittedPackets,sourceRetransmittedPayloadBytes,"
           "sourceUniqueDataPayloadBytes,sourceIpTcpHeaderBytes\n";
    for (const auto& entry : m_counts)
      out << entry.first << ',' << entry.second.sourcePackets << ','
          << entry.second.sourceBytes << ',' << entry.second.hopPackets << ','
          << entry.second.hopBytes << ','
          << entry.second.dataPackets << ',' << entry.second.dataBytes << ','
          << entry.second.payloadBytes << ',' << entry.second.ackPackets << ','
          << entry.second.ackBytes << ',' << entry.second.controlPackets << ','
          << entry.second.controlBytes << ',' << entry.second.toServicePackets << ','
          << entry.second.toServiceBytes << ',' << entry.second.fromServicePackets << ','
          << entry.second.fromServiceBytes << ',' << entry.second.recordPackets << ','
          << entry.second.otherSizePackets << ',' << entry.second.minPayloadBytes << ','
          << entry.second.maxPayloadBytes << ',' << entry.second.retransmittedPackets << ','
          << entry.second.retransmittedPayloadBytes << ','
          << entry.second.payloadBytes - entry.second.retransmittedPayloadBytes << ','
          << entry.second.sourceBytes - entry.second.payloadBytes << '\n';
  }

private:
  struct Counts
  {
    uint64_t sourcePackets=0, sourceBytes=0, hopPackets=0, hopBytes=0;
    uint64_t dataPackets=0, dataBytes=0, payloadBytes=0;
    uint64_t ackPackets=0, ackBytes=0, controlPackets=0, controlBytes=0;
    uint64_t toServicePackets=0, toServiceBytes=0;
    uint64_t fromServicePackets=0, fromServiceBytes=0;
    uint64_t recordPackets=0, otherSizePackets=0;
    uint64_t minPayloadBytes=0, maxPayloadBytes=0;
    uint64_t retransmittedPackets=0, retransmittedPayloadBytes=0;
  };
  std::map<std::string, Counts> m_counts{{"dns", {}}, {"cacheControl", {}}};
  std::map<Ipv4Address, uint32_t> m_owners;
  std::map<uint32_t, bool> m_users;
  using Flow = std::tuple<uint32_t, uint16_t, uint32_t, uint16_t>;
  using Ranges = std::map<uint64_t, uint64_t>;
  std::map<Flow, Ranges> m_sourceDataRanges;

  // Union of already emitted TCP byte intervals. Counting overlap also handles
  // retransmissions resegmented differently from the original transmission.
  static uint64_t AddRange(Ranges& ranges, uint64_t start, uint64_t end)
  {
    auto next = ranges.lower_bound(start);
    if (next != ranges.begin())
      {
        auto previous = std::prev(next);
        if (previous->second >= start) next = previous;
      }
    uint64_t first = start, last = end, overlap = 0;
    while (next != ranges.end() && next->first <= last)
      {
        const uint64_t left = std::max(start, next->first);
        const uint64_t right = std::min(end, next->second);
        if (right > left) overlap += right - left;
        first = std::min(first, next->first);
        last = std::max(last, next->second);
        next = ranges.erase(next);
      }
    ranges.emplace(first, last);
    return overlap;
  }

  uint64_t ObserveData(const Ipv4Header& ip, const TcpHeader& tcp, uint32_t bytes)
  {
    auto& ranges = m_sourceDataRanges[{ip.GetSource().Get(), tcp.GetSourcePort(),
                                      ip.GetDestination().Get(), tcp.GetDestinationPort()}];
    const uint64_t start = tcp.GetSequenceNumber().GetValue();
    const uint64_t end = start + bytes;
    constexpr uint64_t modulus = uint64_t{1} << 32;
    if (end > modulus)
      return AddRange(ranges, start, modulus) + AddRange(ranges, 0, end - modulus);
    return AddRange(ranges, start, end);
  }

  void Tx(Ptr<const Packet> packet, Ptr<Ipv4> ipv4, uint32_t)
  {
    auto copy = packet->Copy();
    Ipv4Header ip;
    copy->RemoveHeader(ip);
    if (ip.GetProtocol() != 6 || ip.GetFragmentOffset() != 0) return;
    TcpHeader tcp;
    copy->PeekHeader(tcp);
    if (tcp.GetSourcePort() != 5000 && tcp.GetDestinationPort() != 5000) return;
    auto src = m_owners.find(ip.GetSource());
    auto dst = m_owners.find(ip.GetDestination());
    if (src == m_owners.end() || dst == m_owners.end()) return;
    auto& count = m_counts[(m_users.count(src->second) || m_users.count(dst->second))
                              ? "dns" : "cacheControl"];
    ++count.hopPackets;
    count.hopBytes += packet->GetSize();
    if (src->second == ipv4->GetObject<Node>()->GetId())
      {
        ++count.sourcePackets;
        count.sourceBytes += packet->GetSize();
        if (tcp.GetDestinationPort() == 5000)
          {
            ++count.toServicePackets;
            count.toServiceBytes += packet->GetSize();
          }
        else
          {
            ++count.fromServicePackets;
            count.fromServiceBytes += packet->GetSize();
          }

        const uint32_t payload = copy->GetSize() - tcp.GetSerializedSize();
        if (payload > 0)
          {
            ++count.dataPackets;
            count.dataBytes += packet->GetSize();
            count.payloadBytes += payload;
            if (payload == 24) ++count.recordPackets;
            else ++count.otherSizePackets;
            if (count.minPayloadBytes == 0) count.minPayloadBytes = payload;
            count.minPayloadBytes = std::min(count.minPayloadBytes, uint64_t{payload});
            count.maxPayloadBytes = std::max(count.maxPayloadBytes, uint64_t{payload});
            const auto repeated = ObserveData(ip, tcp, payload);
            if (repeated) ++count.retransmittedPackets;
            count.retransmittedPayloadBytes += repeated;
          }
        else if ((tcp.GetFlags() & TcpHeader::ACK) &&
                 !(tcp.GetFlags() & (TcpHeader::SYN | TcpHeader::FIN | TcpHeader::RST)))
          {
            ++count.ackPackets;
            count.ackBytes += packet->GetSize();
          }
        else
          {
            ++count.controlPackets;
            count.controlBytes += packet->GetSize();
          }
      }
  }
};
} // namespace ns3
#endif
