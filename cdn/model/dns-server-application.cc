#include "dns-server-application.h"
#include "ocr-routing-strategy.h"
#include "ns3/log.h"
#include "ns3/packet.h"
#include "ns3/tcp-socket-factory.h"
#include "ns3/random-variable-stream.h"
#include "ns3/ipv4-address.h"
#include "ns3/simulator.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <cstring>

namespace ns3 {

NS_LOG_COMPONENT_DEFINE ("DnsServerApplication");
NS_OBJECT_ENSURE_REGISTERED (DnsServerApplication);

namespace {

constexpr uint32_t kDnsQueryMessageSize = 4;
constexpr uint32_t kDnsCacheUpdateMessageSize = 24;
constexpr uint8_t kDnsCacheUpdateMessageType = 0xfe;
constexpr double kMinimumAverageReplacementTimeSeconds = 1.0e-9;

} // namespace

TypeId
DnsServerApplication::GetTypeId (void)
{
  static TypeId tid = TypeId ("ns3::DnsServerApplication")
    .SetParent<Application> ()
    .SetGroupName ("Applications")
    .AddConstructor<DnsServerApplication> ()
    .AddAttribute ("Local",
                   "Local address to bind",
                   AddressValue (),
                   MakeAddressAccessor (&DnsServerApplication::m_local),
                   MakeAddressChecker ());
  return tid;
}

DnsServerApplication::DnsServerApplication ()
  : m_socket (0),
    m_selectionPolicyName ("MetricAware"),
    m_orderedCandidateSelectionEnabled (false),
    m_multiReplyMaxAddresses (1),
    m_multiReplyGrowthThreshold (0.0),
    m_adaptiveCandidateSelectionEnabled (false),
    m_uncertaintyAlpha (1.0),
    m_defaultCacheAddr (Ipv4Address::GetZero (), 0),
    m_originFallbackAddr (Ipv4Address::GetZero (), 0),
    m_hasDefaultCache (false),
    m_hasOriginFallback (false),
    m_dnsQueryRxPackets (0),
    m_dnsQueryRxBytes (0),
    m_dnsReplyTxPackets (0),
    m_dnsReplyTxBytes (0),
    m_cacheUpdateRxPackets (0),
    m_cacheUpdateRxBytes (0)
{
  NS_LOG_FUNCTION (this);
}

DnsServerApplication::~DnsServerApplication ()
{
  NS_LOG_FUNCTION (this);
  m_socket = 0;
}

void
DnsServerApplication::SetSelectionPolicy (const std::string &policyName)
{
  m_selectionPolicyName = policyName;
}

void
DnsServerApplication::SetOrderedCandidateSelectionEnabled (bool enabled)
{
  m_orderedCandidateSelectionEnabled = enabled;
}

void
DnsServerApplication::SetMultiReplyConfig (uint32_t maxAddresses, double growthThreshold)
{
  m_multiReplyMaxAddresses = std::max<uint32_t> (1, maxAddresses);
  m_multiReplyGrowthThreshold = std::max (0.0, growthThreshold);
}

void
DnsServerApplication::SetAdaptiveCandidateSelection (bool enabled, double uncertaintyAlpha)
{
  m_adaptiveCandidateSelectionEnabled = enabled;
  m_uncertaintyAlpha = std::max (0.0, uncertaintyAlpha);
}

void
DnsServerApplication::RegisterCache (InetSocketAddress cacheAddr)
{
  if (m_cacheTable.find (cacheAddr) == m_cacheTable.end ())
    {
      m_cacheTable[cacheAddr] = std::map<uint32_t, CacheContentState> ();
      m_cacheMetrics[cacheAddr] = 0.0;
      m_cachePolygonDelayMetrics[cacheAddr] = 0.0;
      m_cachePolygonBandwidthMetrics[cacheAddr] = 0.0;
      m_cacheUncertainties[cacheAddr] = 0.0;
      m_averageReplacementTimeSeconds[cacheAddr] = kMinimumAverageReplacementTimeSeconds;
      m_replacementSampleCounts[cacheAddr] = 0;
      m_cacheList.push_back (cacheAddr);
    }
}

void
DnsServerApplication::SetCacheSelectionUncertainty (InetSocketAddress cacheAddr,
                                                     double uncertaintySeconds)
{
  RegisterCache (cacheAddr);
  m_cacheUncertainties[cacheAddr] = std::max (0.0, uncertaintySeconds);
}

void
DnsServerApplication::SetCacheSelectionMetric (InetSocketAddress cacheAddr, double metric)
{
  RegisterCache (cacheAddr);
  m_cacheMetrics[cacheAddr] = metric;
  NS_LOG_INFO ("DNS cache metric " << cacheAddr.GetIpv4 () << ":"
                                    << cacheAddr.GetPort ()
                                    << " metric=" << metric << "s");
}

void
DnsServerApplication::SetOcrRouteMetric (InetSocketAddress cacheAddr,
                                           double cacheHitDelaySeconds,
                                           double cacheMissDelaySeconds,
                                           double originDelaySeconds)
{
  RegisterCache (cacheAddr);
  m_ocrRouting.SetRouteMetric (cacheAddr, {std::max (0.0, cacheHitDelaySeconds),
                                            std::max (0.0, cacheMissDelaySeconds),
                                            std::max (0.0, originDelaySeconds)});
}

uint64_t
DnsServerApplication::GetCachedContentRecordCount() const
{
  uint64_t count = 0;
  for (const auto& entry : m_cacheTable) count += entry.second.size();
  return count;
}

void
DnsServerApplication::RefreshOcrPopularityTable (InetSocketAddress cacheAddr,
                                                   const std::vector<double>& popularity,
                                                   double requestRatePerSecond,
                                                   double snapshotTimeSeconds)
{
  RegisterCache (cacheAddr);
  auto cacheIt = m_cacheTable.find (cacheAddr);
  const std::map<uint32_t, CacheContentState> empty;
  const auto& contents = cacheIt == m_cacheTable.end () ? empty : cacheIt->second;
  std::map<uint32_t, uint32_t> snapshotContents;
  for (const auto& content : contents)
    {
      snapshotContents.emplace (content.first, content.second.contentSizeBytes);
    }
  m_ocrRouting.UpdatePopularityTable (cacheAddr, snapshotContents, popularity,
                                      requestRatePerSecond, snapshotTimeSeconds);
}

void
DnsServerApplication::SetCachePolygonMetrics (InetSocketAddress cacheAddr, double delayMetric, double bandwidthMetric)
{
  RegisterCache (cacheAddr);
  m_cachePolygonDelayMetrics[cacheAddr] = delayMetric;
  m_cachePolygonBandwidthMetrics[cacheAddr] = bandwidthMetric;
}

void
DnsServerApplication::SetContentBandwidthSensitive (uint32_t contentId, bool bandwidthSensitive)
{
  m_contentBandwidthSensitive[contentId] = bandwidthSensitive;
}

void
DnsServerApplication::SetCacheNodeLabel (InetSocketAddress cacheAddr, const std::string &label)
{
  RegisterCache (cacheAddr);
  m_cacheLabels[cacheAddr] = label;
}

void
DnsServerApplication::SetDefaultCache (InetSocketAddress cacheAddr)
{
  RegisterCache (cacheAddr);
  m_defaultCacheAddr = cacheAddr;
  m_hasDefaultCache = true;
}

void
DnsServerApplication::SetOriginFallback (InetSocketAddress originAddr)
{
  m_originFallbackAddr = originAddr;
  m_hasOriginFallback = true;
}

void
DnsServerApplication::RegisterQueryClient (Ipv4Address clientAddr)
{
  if (!clientAddr.IsLocalhost () && !clientAddr.IsAny ())
    {
      m_queryClients.insert (clientAddr);
    }
}

void
DnsServerApplication::SetClientOriginFallback (Ipv4Address clientAddr, InetSocketAddress originAddr)
{
  RegisterQueryClient (clientAddr);
  m_clientOriginFallbacks.insert_or_assign (clientAddr, originAddr);
}

void
DnsServerApplication::SetResolutionObserver (
    std::function<void(Ipv4Address, uint32_t, const std::vector<InetSocketAddress>&, bool)> observer)
{
  m_resolutionObserver = observer;
}

void
DnsServerApplication::SetCacheMissCallback (std::function<void(uint32_t)> callback)
{
  m_cacheMissCallback = callback;
}

void
DnsServerApplication::SetCacheMissTargetCallback (std::function<void(uint32_t, InetSocketAddress)> callback)
{
  m_cacheMissTargetCallback = callback;
}

uint64_t DnsServerApplication::GetDnsQueryRxPackets () const { return m_dnsQueryRxPackets; }

uint64_t DnsServerApplication::GetDnsQueryRxBytes () const { return m_dnsQueryRxBytes; }

uint64_t DnsServerApplication::GetDnsReplyTxPackets () const { return m_dnsReplyTxPackets; }

uint64_t DnsServerApplication::GetDnsReplyTxBytes () const { return m_dnsReplyTxBytes; }

uint64_t DnsServerApplication::GetCacheUpdateRxPackets () const { return m_cacheUpdateRxPackets; }

uint64_t DnsServerApplication::GetCacheUpdateRxBytes () const { return m_cacheUpdateRxBytes; }

void
DnsServerApplication::AddCacheContent (InetSocketAddress cacheAddr,
                                       uint32_t contentId,
                                       double lastUpdateTimeSeconds,
                                       uint32_t contentSizeBytes)
{
  RegisterCache (cacheAddr);
  m_cacheTable[cacheAddr][contentId] = CacheContentState{lastUpdateTimeSeconds, contentSizeBytes};
}

void
DnsServerApplication::RemoveCacheContent (InetSocketAddress cacheAddr, uint32_t contentId)
{
  auto it = m_cacheTable.find (cacheAddr);
  if (it != m_cacheTable.end ())
    {
      it->second.erase (contentId);
    }
}

bool
DnsServerApplication::HasCacheContent (InetSocketAddress cacheAddr, uint32_t contentId) const
{
  auto it = m_cacheTable.find (cacheAddr);
  return it != m_cacheTable.end () && it->second.find (contentId) != it->second.end ();
}

double
DnsServerApplication::GetCacheContentConfidence (InetSocketAddress cacheAddr,
                                                 uint32_t contentId,
                                                 double minimumConfidence) const
{
  auto cacheIt = m_cacheTable.find (cacheAddr);
  if (cacheIt == m_cacheTable.end ())
    {
      return 0.0;
    }

  auto contentIt = cacheIt->second.find (contentId);
  if (contentIt == cacheIt->second.end ())
    {
      return 0.0;
    }

  double boundedMinimumConfidence = std::clamp (minimumConfidence, 0.0, 1.0);
  auto sampleCountIt = m_replacementSampleCounts.find (cacheAddr);
  if (sampleCountIt == m_replacementSampleCounts.end () || sampleCountIt->second == 0)
    {
      return 1.0;
    }

  auto averageIt = m_averageReplacementTimeSeconds.find (cacheAddr);
  double averageReplacementTimeSeconds =
      averageIt == m_averageReplacementTimeSeconds.end ()
          ? kMinimumAverageReplacementTimeSeconds
          : std::max (kMinimumAverageReplacementTimeSeconds, averageIt->second);
  double ageSeconds =
      std::max (0.0, Simulator::Now ().GetSeconds () - contentIt->second.lastUpdateTimeSeconds);
  double confidence = std::pow (0.5, ageSeconds / averageReplacementTimeSeconds);
  return boundedMinimumConfidence + (1.0 - boundedMinimumConfidence) * confidence;
}

void
DnsServerApplication::StartApplication (void)
{
  NS_LOG_FUNCTION (this);

  if (!m_socket)
    {
      m_socket = Socket::CreateSocket (GetNode (), TcpSocketFactory::GetTypeId ());
      m_socket->Bind (m_local);
      m_socket->Listen ();
      m_socket->SetAcceptCallback (
          MakeCallback (&DnsServerApplication::ConnectionRequested, this),
          MakeCallback (&DnsServerApplication::HandleAccept, this));
    }
}

void
DnsServerApplication::StopApplication (void)
{
  NS_LOG_FUNCTION (this);

  if (m_socket)
    {
      m_socket->Close ();
      m_socket->SetRecvCallback (MakeNullCallback<void, Ptr<Socket> > ());
    }

  for (auto &socket : m_connections)
    {
      socket->Close ();
    }
  m_connections.clear ();
  m_rxBuffers.clear ();
}

bool
DnsServerApplication::ConnectionRequested (Ptr<Socket> socket, const Address &from)
{
  NS_LOG_FUNCTION (this << socket << from);
  return true;
}

void
DnsServerApplication::HandleAccept (Ptr<Socket> socket, const Address &from)
{
  NS_LOG_INFO ("DNS accepted connection from " << InetSocketAddress::ConvertFrom (from).GetIpv4 ());
  socket->SetRecvCallback (MakeCallback (&DnsServerApplication::HandleRead, this));
  m_connections.push_back (socket);
}

void
DnsServerApplication::HandleRead (Ptr<Socket> socket)
{
  Ptr<Packet> packet;
  Address from;
  Address peer;
  const bool isQueryClient =
      socket->GetPeerName (peer) == 0 && InetSocketAddress::IsMatchingType (peer) &&
      m_queryClients.count (InetSocketAddress::ConvertFrom (peer).GetIpv4 ()) != 0;

  while ((packet = socket->RecvFrom (from)))
    {
      if (packet->GetSize () == 0)
        {
          break;
        }

      std::vector<uint8_t>& rxBuffer = m_rxBuffers[socket];
      uint32_t oldSize = rxBuffer.size ();
      rxBuffer.resize (oldSize + packet->GetSize ());
      packet->CopyData (rxBuffer.data () + oldSize, packet->GetSize ());

      while (!rxBuffer.empty ())
        {
          // A registered client stream contains 4-byte queries even when an
          // ID's first byte is 0xfe. Unregistered streams retain the cache
          // update framing used by cache applications and standalone fixtures.
          if (!isQueryClient && rxBuffer[0] == kDnsCacheUpdateMessageType)
            {
              if (rxBuffer.size () < kDnsCacheUpdateMessageSize)
                {
                  break;
                }

              HandleCacheUpdate (rxBuffer.data ());
              rxBuffer.erase (rxBuffer.begin (), rxBuffer.begin () + kDnsCacheUpdateMessageSize);
              continue;
            }

          if (rxBuffer.size () < kDnsQueryMessageSize)
            {
              break;
            }

          HandleDnsQuery (socket, rxBuffer.data ());
          rxBuffer.erase (rxBuffer.begin (), rxBuffer.begin () + kDnsQueryMessageSize);
        }
    }
}

void
DnsServerApplication::HandleDnsQuery (Ptr<Socket> socket, const uint8_t* buffer)
{
  uint32_t contentId;
  std::memcpy (&contentId, buffer, sizeof (contentId));
  ++m_dnsQueryRxPackets;
  m_dnsQueryRxBytes += kDnsQueryMessageSize;

  NS_LOG_INFO ("DNS received query for content " << contentId);

  Address peer;
  Ipv4Address clientIp = Ipv4Address::GetZero ();
  if (socket->GetPeerName (peer) == 0 && InetSocketAddress::IsMatchingType (peer))
    clientIp = InetSocketAddress::ConvertFrom (peer).GetIpv4 ();
  const auto context = m_clientOriginFallbacks.find (clientIp);
  const InetSocketAddress* clientOrigin =
      context == m_clientOriginFallbacks.end () ? nullptr : &context->second;
  bool directoryMissToOrigin = false;
  std::vector<InetSocketAddress> selectedCaches =
      SelectCaches (contentId, clientOrigin, &directoryMissToOrigin);
  if (m_resolutionObserver)
    m_resolutionObserver (clientIp, contentId, selectedCaches, directoryMissToOrigin);
  if (selectedCaches.empty ())
    {
      selectedCaches.push_back (InetSocketAddress (Ipv4Address::GetZero (), 0));
    }

  // Serialize reply: [count (1B) | repeated IPv4 (4B), port (2B)]
  std::vector<uint8_t> replyBuffer (1 + selectedCaches.size () * 6);
  replyBuffer[0] = static_cast<uint8_t> (selectedCaches.size ());
  for (uint32_t i = 0; i < selectedCaches.size (); ++i)
    {
      uint32_t offset = 1 + i * 6;
      uint16_t port = selectedCaches[i].GetPort ();
      selectedCaches[i].GetIpv4 ().Serialize (replyBuffer.data () + offset);
      replyBuffer[offset + 4] = static_cast<uint8_t> ((port >> 8) & 0xff);
      replyBuffer[offset + 5] = static_cast<uint8_t> (port & 0xff);
    }

  Ptr<Packet> reply = Create<Packet> (replyBuffer.data (), replyBuffer.size ());
  socket->Send (reply);
  ++m_dnsReplyTxPackets;
  m_dnsReplyTxBytes += replyBuffer.size ();
}

void
DnsServerApplication::HandleCacheUpdate (const uint8_t* buffer)
{
  if (buffer[0] != kDnsCacheUpdateMessageType)
    {
      NS_LOG_WARN ("DNS ignored unknown cache update message type " << static_cast<uint32_t> (buffer[0]));
      return;
    }

  Ipv4Address cacheIp = Ipv4Address::Deserialize (buffer + 1);
  uint16_t cachePort = (buffer[5] << 8) | buffer[6];
  uint32_t contentId = 0;
  std::memcpy (&contentId, buffer + 7, sizeof (contentId));
  bool present = buffer[11] != 0;
  double lastUpdateTimeSeconds = 0.0;
  std::memcpy (&lastUpdateTimeSeconds, buffer + 12, sizeof (lastUpdateTimeSeconds));
  uint32_t contentSizeBytes = 0;
  std::memcpy (&contentSizeBytes, buffer + 20, sizeof (contentSizeBytes));
  InetSocketAddress cacheAddr (cacheIp, cachePort);
  ++m_cacheUpdateRxPackets;
  m_cacheUpdateRxBytes += kDnsCacheUpdateMessageSize;

  RegisterCache (cacheAddr);
  if (present)
    {
      AddCacheContent (cacheAddr, contentId, lastUpdateTimeSeconds, contentSizeBytes);
    }
  else
    {
      auto cacheIt = m_cacheTable.find (cacheAddr);
      if (cacheIt != m_cacheTable.end ())
        {
          auto contentIt = cacheIt->second.find (contentId);
          if (contentIt != cacheIt->second.end ())
            {
              double replacementTimeSeconds =
                  std::max (0.0, lastUpdateTimeSeconds - contentIt->second.lastUpdateTimeSeconds);
              uint64_t sampleCount = ++m_replacementSampleCounts[cacheAddr];
              double& averageReplacementTimeSeconds = m_averageReplacementTimeSeconds[cacheAddr];
              averageReplacementTimeSeconds +=
                  (replacementTimeSeconds - averageReplacementTimeSeconds) /
                  static_cast<double> (sampleCount);
            }
        }
      RemoveCacheContent (cacheAddr, contentId);
    }

  NS_LOG_INFO ("DNS received cache update cache=" << cacheIp << ":" << cachePort
               << " content=" << contentId
               << " present=" << present
               << " lastUpdateTime=" << lastUpdateTimeSeconds << "s"
               << " contentSize=" << contentSizeBytes);
}

InetSocketAddress
DnsServerApplication::SelectCache (uint32_t contentId)
{
  std::vector<InetSocketAddress> selectedCaches = SelectCaches (contentId);
  return selectedCaches.empty () ? InetSocketAddress (Ipv4Address::GetZero (), 0)
                                : selectedCaches.front ();
}

std::vector<InetSocketAddress>
DnsServerApplication::SelectCaches (uint32_t contentId,
                                  const InetSocketAddress* clientOrigin,
                                  bool* directoryMissToOrigin)
{
  const InetSocketAddress& originAddr = clientOrigin ? *clientOrigin : m_originFallbackAddr;
  const bool hasOrigin = clientOrigin || m_hasOriginFallback;
  if (directoryMissToOrigin) *directoryMissToOrigin = false;
  if (m_selectionPolicyName == "OCR")
    {
      OcrRoutingStrategy::Decision decision =
          m_ocrRouting.Select (contentId, Simulator::Now ().GetSeconds ());
      if (decision.useCache)
        {
          NS_LOG_INFO ("OCR selected predicted cache " << decision.cache.GetIpv4 () << ":"
                       << decision.cache.GetPort () << " content=" << contentId
                       << " hitProbability=" << decision.predictedHitProbability
                       << " gain=" << decision.potentialGainSeconds << "s");
          return {decision.cache};
        }
      if (hasOrigin)
        {
          NS_LOG_INFO ("OCR selected ground origin for content " << contentId
                       << " because every potential gain is non-positive");
          return {originAddr};
        }
      return {};
    }
  if (m_selectionPolicyName == "OFN" || m_selectionPolicyName == "Baseline1")
    {
      for (const auto &cacheAddr : m_cacheList)
        {
          auto cacheIt = m_cacheTable.find (cacheAddr);
          if (cacheIt == m_cacheTable.end () ||
              cacheIt->second.find (contentId) == cacheIt->second.end ())
            {
              continue;
            }

          auto labelIt = m_cacheLabels.find (cacheAddr);
          std::string label = labelIt == m_cacheLabels.end () ? "unknown" : labelIt->second;
          NS_LOG_INFO ("DNS OFN selected first content cache " << cacheAddr.GetIpv4 () << ":"
                                                                     << cacheAddr.GetPort ()
                                                                     << " node=" << label
                                                                     << " for content " << contentId);
          return {cacheAddr};
        }

      NS_LOG_INFO ("DNS OFN found no cache for content " << contentId);
    }

  std::vector<std::pair<double, InetSocketAddress>> candidates;

  // First: content-aware selection by configured metric.
  for (auto &entry : m_cacheTable)
    {
      if (entry.second.find (contentId) != entry.second.end ())
        {
          double metric = std::numeric_limits<double>::max ();
          bool polygonBandwidthDemand = m_selectionPolicyName == "Polygon" && m_contentBandwidthSensitive[contentId];
          const auto &metrics = m_selectionPolicyName == "Polygon" ?
              (polygonBandwidthDemand ? m_cachePolygonBandwidthMetrics : m_cachePolygonDelayMetrics) : m_cacheMetrics;
          auto metricIt = metrics.find (entry.first);
          if (metricIt != metrics.end ())
            {
              metric = metricIt->second;
            }

          candidates.push_back ({metric, entry.first});
        }
    }

  std::sort (candidates.begin (), candidates.end (),
             [] (const auto& lhs, const auto& rhs) {
               return lhs.first < rhs.first;
             });

  if (!candidates.empty ())
    {
      uint32_t maxAddresses = m_orderedCandidateSelectionEnabled
                                  ? m_multiReplyMaxAddresses
                                  : 1;
      std::vector<InetSocketAddress> selectedCaches;
      double bestMetric = candidates.front ().first;
      double bestUncertainty = 0.0;
      auto bestUncertaintyIt = m_cacheUncertainties.find (candidates.front ().second);
      if (bestUncertaintyIt != m_cacheUncertainties.end ())
        {
          bestUncertainty = bestUncertaintyIt->second;
        }
      for (const auto& candidate : candidates)
        {
          if (!selectedCaches.empty ())
            {
              bool includeCandidate = false;
              if (m_adaptiveCandidateSelectionEnabled)
                {
                  double uncertainty = 0.0;
                  auto uncertaintyIt = m_cacheUncertainties.find (candidate.second);
                  if (uncertaintyIt != m_cacheUncertainties.end ())
                    {
                      uncertainty = uncertaintyIt->second;
                    }
                  double relativeUncertainty =
                      std::sqrt (bestUncertainty * bestUncertainty + uncertainty * uncertainty);
                  includeCandidate = candidate.first - bestMetric <=
                                     m_uncertaintyAlpha * relativeUncertainty;
                }
              else
                {
                  double growth = bestMetric <= 0.0
                                      ? std::numeric_limits<double>::infinity ()
                                      : (candidate.first - bestMetric) / bestMetric;
                  includeCandidate = growth <= m_multiReplyGrowthThreshold;
                }
              if (!m_orderedCandidateSelectionEnabled || !includeCandidate)
                {
                  break;
                }
            }

          selectedCaches.push_back (candidate.second);
          if (selectedCaches.size () >= maxAddresses)
            {
              break;
            }
        }

      auto labelIt = m_cacheLabels.find (selectedCaches.front ());
      std::string label = labelIt == m_cacheLabels.end () ? "unknown" : labelIt->second;
      NS_LOG_INFO ("DNS selected cache " << selectedCaches.front ().GetIpv4 () << ":"
                                         << selectedCaches.front ().GetPort ()
                                         << " node=" << label
                                         << " for content " << contentId
                                         << " metric=" << bestMetric
                                         << "s candidates=" << selectedCaches.size ());
      return selectedCaches;
    }

  if (m_cacheMissCallback)
    {
      m_cacheMissCallback (contentId);
    }

  if (m_cacheMissTargetCallback && m_hasDefaultCache)
    {
      m_cacheMissTargetCallback (contentId, m_defaultCacheAddr);
    }

  // DNS directly returns the ground origin when no satellite cache holds the object.
  if (hasOrigin)
    {
      if (directoryMissToOrigin) *directoryMissToOrigin = true;
      NS_LOG_INFO ("DNS selected origin fallback " << originAddr.GetIpv4 () << ":"
                                                   << originAddr.GetPort ()
                                                   << " for uncached content " << contentId);
      return {originAddr};
    }

  // Keep the legacy direct-service cache only as a last-resort fallback.
  if (m_hasDefaultCache)
    {
      return {m_defaultCacheAddr};
    }

  // Fallback: invalid address
  return {InetSocketAddress (Ipv4Address::GetZero (), 0)};
}

} // namespace ns3
