#include "cdn-helper.h"
#include "ns3/log.h"
#include "ns3/socket-factory.h"
#include "ns3/tcp-socket-factory.h"
#include "ns3/core-module.h"
#include "ns3/ipv4.h"
#include "ns3/cdn-network-metric.h"

#include <set>
#include <algorithm>

namespace ns3 {

NS_LOG_COMPONENT_DEFINE ("CdnHelper");

uint64_t
CdnControlPlaneOverheadStats::GetTotalTxBytes () const
{
  return clientDnsQueryTxBytes + dnsReplyTxBytes + cacheUpdateTxBytes;
}

uint64_t
CdnControlPlaneOverheadStats::GetTotalTxPackets () const
{
  return clientDnsQueryTxPackets + dnsReplyTxPackets + cacheUpdateTxPackets;
}

namespace {

Ipv4Address
GetAddressOnSharedNetwork (Ptr<Node> target, Ptr<Node> peer)
{
  Ptr<Ipv4> targetIpv4 = target->GetObject<Ipv4> ();
  Ptr<Ipv4> peerIpv4 = peer->GetObject<Ipv4> ();

  for (uint32_t ti = 0; ti < targetIpv4->GetNInterfaces (); ++ti)
    {
      for (uint32_t tj = 0; tj < targetIpv4->GetNAddresses (ti); ++tj)
        {
          Ipv4InterfaceAddress targetIf = targetIpv4->GetAddress (ti, tj);
          Ipv4Address targetAddress = targetIf.GetLocal ();
          if (targetAddress.IsLocalhost () || targetAddress.IsAny ())
            {
              continue;
            }

          Ipv4Mask targetMask = targetIf.GetMask ();
          Ipv4Address targetNetwork = targetAddress.CombineMask (targetMask);

          for (uint32_t pi = 0; pi < peerIpv4->GetNInterfaces (); ++pi)
            {
              for (uint32_t pj = 0; pj < peerIpv4->GetNAddresses (pi); ++pj)
                {
                  Ipv4InterfaceAddress peerIf = peerIpv4->GetAddress (pi, pj);
                  Ipv4Address peerAddress = peerIf.GetLocal ();
                  if (peerAddress.IsLocalhost () || peerAddress.IsAny ())
                    {
                      continue;
                    }

                  if (peerAddress.CombineMask (targetMask) == targetNetwork)
                    {
                      return targetAddress;
                    }
                }
            }
        }
    }

  return GetFirstNonLoopbackAddress (target);
}

} // namespace

CdnHelper::CdnHelper(NodeContainer dnsNodes, NodeContainer cacheNodes, NodeContainer originNodes, NodeContainer clientNodes)
  : m_dnsNodes(dnsNodes),
    m_cacheNodes(cacheNodes),
    m_originNodes(originNodes),
    m_clientNodes(clientNodes),
    m_dnsPort(5000),
    m_originPort(7000),
    m_cacheStartPort(6000),
    m_dnsSelectionPolicyName("MetricAware"),
    m_cacheReplacementPolicyName("LRU"),
    m_cacheUpdateAnnouncementsEnabled(true),
    m_cacheUpdateAnnouncementMode("Immediate"),
    m_virtualCacheRequestsEnabled(false),
    m_virtualCacheRequestRate(0.0),
    m_virtualCacheRequestBatchSize(1),
    m_virtualCacheZipfAlpha(1.0),
    m_virtualPopularityUpdateInterval(7.5),
    m_virtualPopularityCenterShift(2),
    m_virtualCacheCatalogSize(1),
    m_originContentCount(100),
    m_originContentSize(100)
{
}

void
CdnHelper::InstallDnsServer(uint16_t port)
{
  m_dnsPort = port;
  for (uint32_t i = 0; i < m_dnsNodes.GetN(); ++i)
  {
    Ptr<DnsServerApplication> app = CreateObject<DnsServerApplication>();
    app->SetSelectionPolicy(m_dnsSelectionPolicyName);
    for (auto client = m_clientNodes.Begin(); client != m_clientNodes.End(); ++client)
    {
      Ptr<Ipv4> ipv4 = (*client)->GetObject<Ipv4>();
      if (!ipv4) continue;
      for (uint32_t interface = 0; interface < ipv4->GetNInterfaces(); ++interface)
        for (uint32_t address = 0; address < ipv4->GetNAddresses(interface); ++address)
          app->RegisterQueryClient(ipv4->GetAddress(interface, address).GetLocal());
    }
    Address localAddr = InetSocketAddress(Ipv4Address::GetAny(), port);
    app->SetAttribute("Local", AddressValue(localAddr));
    m_dnsNodes.Get(i)->AddApplication(app);
    app->SetStartTime(Seconds(0.));
    app->SetStopTime(Seconds(1000.));
    m_dnsApps.push_back(app);
  }
}

void
CdnHelper::SetDnsSelectionPolicy(const std::string& policyName)
{
  m_dnsSelectionPolicyName = policyName;
  for (auto &dnsApp : m_dnsApps)
  {
    dnsApp->SetSelectionPolicy(policyName);
  }
}

void
CdnHelper::SetDnsOrderedCandidateSelection(bool enabled)
{
  for (auto &dnsApp : m_dnsApps)
  {
    dnsApp->SetOrderedCandidateSelectionEnabled(enabled);
  }
}

void
CdnHelper::SetDnsMultiReplyConfig(uint32_t maxAddresses, double growthThreshold)
{
  for (auto &dnsApp : m_dnsApps)
  {
    dnsApp->SetMultiReplyConfig(maxAddresses, growthThreshold);
  }
}

void
CdnHelper::SetDnsAdaptiveCandidateSelection(bool enabled, double uncertaintyAlpha)
{
  for (auto &dnsApp : m_dnsApps)
  {
    dnsApp->SetAdaptiveCandidateSelection(enabled, uncertaintyAlpha);
  }
}

void
CdnHelper::SetCacheUpdateAnnouncementsEnabled(bool enabled)
{
  m_cacheUpdateAnnouncementsEnabled = enabled;
  m_cacheUpdateAnnouncementMode = enabled ? "Immediate" : "Disabled";
  for (auto &cacheApp : m_cacheApps)
  {
    cacheApp->SetDnsUpdateAnnouncementMode(m_cacheUpdateAnnouncementMode);
  }
}

void
CdnHelper::SetCacheUpdateAnnouncementMode(const std::string& mode)
{
  m_cacheUpdateAnnouncementMode = mode;
  m_cacheUpdateAnnouncementsEnabled = mode != "Disabled" && mode != "disabled";
  for (auto &cacheApp : m_cacheApps)
  {
    cacheApp->SetDnsUpdateAnnouncementMode(mode);
  }
}

void
CdnHelper::FlushCacheUpdateAnnouncements()
{
  for (auto &cacheApp : m_cacheApps)
  {
    cacheApp->FlushPendingCacheContentUpdates();
  }
}

void
CdnHelper::SetCacheReplacementPolicy(const std::string& policyName)
{
  m_cacheReplacementPolicyName = policyName;
  for (auto &cacheApp : m_cacheApps)
  {
    cacheApp->SetReplacementPolicy(policyName);
  }
}

void
CdnHelper::SetVirtualCacheRequests(bool enabled,
                                   double requestRate,
                                   uint32_t requestBatchSize,
                                   double zipfAlpha,
                                   uint32_t catalogSize,
                                   double popularityUpdateInterval,
                                   uint32_t popularityCenterShift)
{
  m_virtualCacheRequestsEnabled = enabled;
  m_virtualCacheRequestRate = requestRate;
  m_virtualCacheRequestBatchSize = std::max<uint32_t>(1, requestBatchSize);
  m_virtualCacheZipfAlpha = zipfAlpha;
  m_virtualPopularityUpdateInterval = popularityUpdateInterval;
  m_virtualPopularityCenterShift = popularityCenterShift;
  m_virtualCacheCatalogSize = catalogSize == 0 ? 1 : catalogSize;

  for (auto &cacheApp : m_cacheApps)
  {
    cacheApp->SetAttribute("EnableVirtualRequests", BooleanValue(enabled));
    cacheApp->SetAttribute("VirtualRequestRate", DoubleValue(requestRate));
    cacheApp->SetAttribute("VirtualRequestBatchSize", UintegerValue(m_virtualCacheRequestBatchSize));
    cacheApp->SetAttribute("VirtualZipfAlpha", DoubleValue(zipfAlpha));
    cacheApp->SetAttribute("VirtualPopularityUpdateInterval", DoubleValue(popularityUpdateInterval));
    cacheApp->SetAttribute("VirtualPopularityCenterShift", UintegerValue(popularityCenterShift));
    cacheApp->SetVirtualRequestCatalogSize(m_virtualCacheCatalogSize);
  }
}

void
CdnHelper::SetCacheVirtualRequestRegion(uint32_t cacheIndex, uint32_t regionId)
{
  if (cacheIndex >= m_cacheApps.size ())
  {
    NS_LOG_WARN ("Invalid cache index for virtual request region: " << cacheIndex);
    return;
  }

  m_cacheApps[cacheIndex]->SetVirtualRequestRegion(regionId);
}

void
CdnHelper::InstallCacheServers(uint64_t cacheSize, uint16_t startPort)
{
  m_cacheStartPort = startPort;
  for (uint32_t i = 0; i < m_cacheNodes.GetN(); ++i)
  {
    Ptr<CacheApplication> app = CreateObject<CacheApplication>();
    app->SetAttribute("CacheSize", UintegerValue(cacheSize));
    app->SetReplacementPolicy(m_cacheReplacementPolicyName);
    app->SetDnsUpdateAnnouncementMode(m_cacheUpdateAnnouncementMode);
    app->SetAttribute("EnableVirtualRequests", BooleanValue(m_virtualCacheRequestsEnabled));
    app->SetAttribute("VirtualRequestRate", DoubleValue(m_virtualCacheRequestRate));
    app->SetAttribute("VirtualRequestBatchSize", UintegerValue(m_virtualCacheRequestBatchSize));
    app->SetAttribute("VirtualZipfAlpha", DoubleValue(m_virtualCacheZipfAlpha));
    app->SetAttribute("VirtualPopularityUpdateInterval", DoubleValue(m_virtualPopularityUpdateInterval));
    app->SetAttribute("VirtualPopularityCenterShift", UintegerValue(m_virtualPopularityCenterShift));
    app->SetVirtualRequestRegion(i);
    app->SetVirtualRequestCatalogSize(m_virtualCacheCatalogSize);
    for (const auto &entry : m_originContentSizes)
    {
      app->AddVirtualRequestContent(entry.first, entry.second);
    }
    Address localAddr = InetSocketAddress(Ipv4Address::GetAny(), startPort + i);
    app->SetAttribute("Local", AddressValue(localAddr));

    if (m_dnsNodes.GetN () > 0)
    {
      Ipv4Address dnsIp = GetAddressOnSharedNetwork (m_dnsNodes.Get (0), m_clientNodes.Get (0));
      app->SetDnsServer (InetSocketAddress (dnsIp, m_dnsPort));
    }

    if (m_originNodes.GetN () > 0)
    {
      Ipv4Address originIp = GetAddressOnSharedNetwork (m_originNodes.Get (0), m_cacheNodes.Get (i));
      app->SetOriginServer (InetSocketAddress (originIp, m_originPort));
    }

    m_cacheNodes.Get(i)->AddApplication(app);
    app->SetStartTime(Seconds(0.));
    app->SetStopTime(Seconds(1000.));
    m_cacheApps.push_back(app);

    if (!m_dnsApps.empty () && m_clientNodes.GetN () > 0)
    {
      Ipv4Address cacheIp = GetAddressOnSharedNetwork (m_cacheNodes.Get (i), m_clientNodes.Get (0));
      InetSocketAddress cacheAddr (cacheIp, startPort + i);
      app->SetAdvertisedCacheAddress (cacheAddr);
      for (auto &dnsApp : m_dnsApps)
      {
        dnsApp->RegisterCache (cacheAddr);
      }
    }
  }
}

void
CdnHelper::BeginInPathCacheFill(uint32_t cacheIndex, uint32_t contentId, uint32_t size)
{
  if (cacheIndex < m_cacheApps.size ()) m_cacheApps[cacheIndex]->BeginInPathFill(contentId, size);
}

void
CdnHelper::PreloadCacheContent(uint32_t cacheIndex, uint32_t contentId, uint32_t size)
{
  PreloadCacheContent (cacheIndex, contentId, size, Simulator::Now ().GetSeconds ());
}

void
CdnHelper::PreloadCacheContent(uint32_t cacheIndex,
                               uint32_t contentId,
                               uint32_t size,
                               double dnsLastUpdateTimeSeconds)
{
  if (cacheIndex >= m_cacheApps.size ())
  {
    NS_LOG_WARN ("Invalid cache index for preload: " << cacheIndex);
    return;
  }

  m_cacheApps[cacheIndex]->PreloadContent (contentId, size);

  if (!m_dnsApps.empty () && m_clientNodes.GetN () > 0)
  {
    Ipv4Address cacheIp = GetAddressOnSharedNetwork (m_cacheNodes.Get (cacheIndex), m_clientNodes.Get (0));
    InetSocketAddress cacheAddr (cacheIp, m_cacheStartPort + cacheIndex);
    for (auto &dnsApp : m_dnsApps)
    {
      dnsApp->AddCacheContent (cacheAddr, contentId, dnsLastUpdateTimeSeconds, size);
    }
  }
}

void
CdnHelper::SetCacheSelectionMetric(uint32_t cacheIndex, double metric)
{
  if (cacheIndex >= m_cacheApps.size ())
  {
    NS_LOG_WARN ("Invalid cache index for metric: " << cacheIndex);
    return;
  }

  if (!m_dnsApps.empty () && m_clientNodes.GetN () > 0)
  {
    Ipv4Address cacheIp = GetAddressOnSharedNetwork (m_cacheNodes.Get (cacheIndex), m_clientNodes.Get (0));
    InetSocketAddress cacheAddr (cacheIp, m_cacheStartPort + cacheIndex);
    for (auto &dnsApp : m_dnsApps)
    {
      dnsApp->SetCacheSelectionMetric (cacheAddr, metric);
    }
  }
}

void
CdnHelper::SetCachePolygonMetrics(uint32_t cacheIndex, double delayMetric, double bandwidthMetric)
{
  if (cacheIndex >= m_cacheApps.size ()) return;
  if (!m_dnsApps.empty () && m_clientNodes.GetN () > 0)
    {
      Ipv4Address cacheIp = GetAddressOnSharedNetwork (m_cacheNodes.Get (cacheIndex), m_clientNodes.Get (0));
      InetSocketAddress cacheAddr (cacheIp, m_cacheStartPort + cacheIndex);
      for (auto &dnsApp : m_dnsApps) dnsApp->SetCachePolygonMetrics (cacheAddr, delayMetric, bandwidthMetric);
    }
}

void
CdnHelper::SetOcrRouteMetric(uint32_t cacheIndex,
                                  double cacheHitDelaySeconds,
                                  double cacheMissDelaySeconds,
                                  double originDelaySeconds)
{
  if (cacheIndex >= m_cacheApps.size () || m_clientNodes.GetN () == 0) return;
  Ipv4Address cacheIp = GetAddressOnSharedNetwork (m_cacheNodes.Get (cacheIndex), m_clientNodes.Get (0));
  InetSocketAddress cacheAddr (cacheIp, m_cacheStartPort + cacheIndex);
  for (auto &dnsApp : m_dnsApps)
    {
      dnsApp->SetOcrRouteMetric (cacheAddr, cacheHitDelaySeconds, cacheMissDelaySeconds, originDelaySeconds);
    }
}

uint64_t
CdnHelper::GetDnsCachedContentRecordCount() const
{
  return m_dnsApps.empty() ? 0 : m_dnsApps.front()->GetCachedContentRecordCount();
}

void
CdnHelper::RefreshOcrPopularityTable(uint32_t cacheIndex,
                                        const std::vector<double>& popularity,
                                        double requestRatePerSecond,
                                        double snapshotTimeSeconds)
{
  if (cacheIndex >= m_cacheApps.size () || m_clientNodes.GetN () == 0) return;
  Ipv4Address cacheIp = GetAddressOnSharedNetwork (m_cacheNodes.Get (cacheIndex), m_clientNodes.Get (0));
  InetSocketAddress cacheAddr (cacheIp, m_cacheStartPort + cacheIndex);
  for (auto &dnsApp : m_dnsApps)
    {
      dnsApp->RefreshOcrPopularityTable (cacheAddr, popularity, requestRatePerSecond, snapshotTimeSeconds);
    }
}

void
CdnHelper::SetContentBandwidthSensitive(uint32_t contentId, bool bandwidthSensitive)
{
  for (auto &dnsApp : m_dnsApps) dnsApp->SetContentBandwidthSensitive (contentId, bandwidthSensitive);
}

void
CdnHelper::SetCacheSelectionUncertainty(uint32_t cacheIndex, double uncertaintySeconds)
{
  if (cacheIndex >= m_cacheApps.size ())
  {
    NS_LOG_WARN ("Invalid cache index for uncertainty: " << cacheIndex);
    return;
  }

  if (!m_dnsApps.empty () && m_clientNodes.GetN () > 0)
  {
    Ipv4Address cacheIp = GetAddressOnSharedNetwork (m_cacheNodes.Get (cacheIndex), m_clientNodes.Get (0));
    InetSocketAddress cacheAddr (cacheIp, m_cacheStartPort + cacheIndex);
    for (auto &dnsApp : m_dnsApps)
    {
      dnsApp->SetCacheSelectionUncertainty(cacheAddr, uncertaintySeconds);
    }
  }
}

void
CdnHelper::SetCacheNodeLabel(uint32_t cacheIndex, const std::string& label)
{
  if (cacheIndex >= m_cacheApps.size ())
  {
    NS_LOG_WARN ("Invalid cache index for node label: " << cacheIndex);
    return;
  }

  if (!m_dnsApps.empty () && m_clientNodes.GetN () > 0)
  {
    Ipv4Address cacheIp = GetAddressOnSharedNetwork (m_cacheNodes.Get (cacheIndex), m_clientNodes.Get (0));
    InetSocketAddress cacheAddr (cacheIp, m_cacheStartPort + cacheIndex);
    for (auto &dnsApp : m_dnsApps)
    {
      dnsApp->SetCacheNodeLabel (cacheAddr, label);
    }
  }
}

void
CdnHelper::SetDefaultCacheNode(uint32_t cacheIndex)
{
  if (cacheIndex >= m_cacheApps.size ())
  {
    NS_LOG_WARN ("Invalid cache index for default cache node: " << cacheIndex);
    return;
  }

  if (!m_dnsApps.empty () && m_clientNodes.GetN () > 0)
  {
    Ipv4Address cacheIp = GetAddressOnSharedNetwork (m_cacheNodes.Get (cacheIndex), m_clientNodes.Get (0));
    InetSocketAddress cacheAddr (cacheIp, m_cacheStartPort + cacheIndex);
    for (auto &dnsApp : m_dnsApps)
    {
      dnsApp->SetDefaultCache (cacheAddr);
    }
  }
}

void
CdnHelper::SetOriginFallbackForCacheMiss()
{
  if (m_originNodes.GetN () == 0)
  {
    NS_LOG_WARN ("No origin node available for cache-miss fallback");
    return;
  }

  if (!m_dnsApps.empty () && m_dnsNodes.GetN () > 0)
  {
    Ipv4Address originIp = GetAddressOnSharedNetwork (m_originNodes.Get (0), m_dnsNodes.Get (0));
    InetSocketAddress originAddr (originIp, m_originPort);
    for (auto &dnsApp : m_dnsApps)
    {
      dnsApp->SetOriginFallback (originAddr);
    }
  }
}

void
CdnHelper::SetOriginFallbackAddress(InetSocketAddress originAddr)
{
  for (auto &dnsApp : m_dnsApps)
  {
    dnsApp->SetOriginFallback(originAddr);
  }
}

void
CdnHelper::SetCacheMissCallback(std::function<void(uint32_t)> callback)
{
  for (auto &dnsApp : m_dnsApps)
  {
    dnsApp->SetCacheMissCallback(callback);
  }
}

void
CdnHelper::SetClientOriginFallback(uint32_t clientIndex, InetSocketAddress originAddr)
{
  NS_ABORT_MSG_IF(clientIndex >= m_clientNodes.GetN(), "Invalid client index");
  Ptr<Ipv4> ipv4 = m_clientNodes.Get(clientIndex)->GetObject<Ipv4>();
  for (uint32_t i = 0; i < ipv4->GetNInterfaces(); ++i)
    for (uint32_t j = 0; j < ipv4->GetNAddresses(i); ++j)
      {
        Ipv4Address ip = ipv4->GetAddress(i, j).GetLocal();
        if (!ip.IsLocalhost() && !ip.IsAny())
          for (auto& dns : m_dnsApps) dns->SetClientOriginFallback(ip, originAddr);
      }
}

CacheResolutionObservation
CdnHelper::ObserveCacheResolution(uint32_t contentId,
    const std::vector<InetSocketAddress>& selected, bool directoryMissToOrigin,
    uint32_t dnsIndex) const
{
  NS_ABORT_MSG_IF(dnsIndex >= m_dnsApps.size(), "Invalid DNS index for observation");
  CacheResolutionObservation observation;
  observation.observed = true;
  observation.resolutionTimeSeconds = Simulator::Now().GetSeconds();
  observation.directoryMissToOrigin = directoryMissToOrigin;
  for (uint32_t i = 0; i < m_cacheApps.size(); ++i)
    {
      const auto address = GetCacheAddress(i);
      const bool actual = m_cacheApps[i]->HasCachedContent(contentId);
      const bool known = m_dnsApps[dnsIndex]->HasCacheContent(address, contentId);
      const bool chosen = std::find(selected.begin(), selected.end(), address) != selected.end();
      observation.actualReplicas += actual;
      observation.directoryReplicas += known;
      observation.liveDirectoryReplicas += actual && known;
      observation.selectedCaches += chosen;
      observation.selectedLiveCaches += chosen && actual;
      observation.selectedStaleDirectoryCaches += chosen && known && !actual;
    }
  return observation;
}

void
CdnHelper::SetDnsResolutionObserver(std::function<void(Ipv4Address, uint32_t,
                                   const CacheResolutionObservation&)> observer)
{
  for (uint32_t i = 0; i < m_dnsApps.size(); ++i)
  {
    if (!observer)
    {
      m_dnsApps[i]->SetResolutionObserver({});
      continue;
    }
    m_dnsApps[i]->SetResolutionObserver(
        [this, i, observer](Ipv4Address client, uint32_t content,
                           const std::vector<InetSocketAddress>& selected, bool directoryMiss) {
          observer(client, content, ObserveCacheResolution(content, selected, directoryMiss, i));
        });
  }
}

void
CdnHelper::SetCacheMissTargetCallback(std::function<void(uint32_t, InetSocketAddress)> callback)
{
  for (auto &dnsApp : m_dnsApps)
  {
    dnsApp->SetCacheMissTargetCallback(callback);
  }
}

bool
CdnHelper::CacheHasContent(uint32_t cacheIndex, uint32_t contentId) const
{
  if (cacheIndex >= m_cacheApps.size () || m_dnsApps.empty () || m_clientNodes.GetN () == 0)
  {
    return false;
  }

  Ipv4Address cacheIp = GetAddressOnSharedNetwork (m_cacheNodes.Get (cacheIndex), m_clientNodes.Get (0));
  InetSocketAddress cacheAddr (cacheIp, m_cacheStartPort + cacheIndex);
  return m_dnsApps.front ()->HasCacheContent (cacheAddr, contentId);
}

double
CdnHelper::GetCacheContentConfidence(uint32_t cacheIndex,
                                     uint32_t contentId,
                                     double minimumConfidence) const
{
  if (cacheIndex >= m_cacheApps.size () || m_dnsApps.empty () || m_clientNodes.GetN () == 0)
  {
    return 0.0;
  }

  Ipv4Address cacheIp = GetAddressOnSharedNetwork (m_cacheNodes.Get (cacheIndex), m_clientNodes.Get (0));
  InetSocketAddress cacheAddr (cacheIp, m_cacheStartPort + cacheIndex);
  return m_dnsApps.front ()->GetCacheContentConfidence (cacheAddr,
                                                        contentId,
                                                        minimumConfidence);
}

InetSocketAddress
CdnHelper::GetCacheAddress(uint32_t cacheIndex) const
{
  if (cacheIndex >= m_cacheNodes.GetN () || m_clientNodes.GetN () == 0)
  {
    NS_LOG_WARN ("Invalid cache index for address lookup: " << cacheIndex);
    return InetSocketAddress (Ipv4Address::GetZero (), 0);
  }

  Ipv4Address cacheIp = GetAddressOnSharedNetwork (m_cacheNodes.Get (cacheIndex), m_clientNodes.Get (0));
  return InetSocketAddress (cacheIp, m_cacheStartPort + cacheIndex);
}

InetSocketAddress
CdnHelper::GetOriginAddressForDns() const
{
  if (m_originNodes.GetN () == 0 || m_dnsNodes.GetN () == 0)
  {
    NS_LOG_WARN ("Invalid origin address lookup for DNS");
    return InetSocketAddress (Ipv4Address::GetZero (), 0);
  }

  Ipv4Address originIp = GetAddressOnSharedNetwork (m_originNodes.Get (0), m_dnsNodes.Get (0));
  return InetSocketAddress (originIp, m_originPort);
}

CdnControlPlaneOverheadStats
CdnHelper::GetControlPlaneOverheadStats() const
{
  CdnControlPlaneOverheadStats stats;
  for (const auto &clientApp : m_clientApps)
  {
    stats.clientDnsQueryTxPackets += clientApp->GetDnsQueryTxPackets();
    stats.clientDnsQueryTxBytes += clientApp->GetDnsQueryTxBytes();
    stats.clientDnsReplyRxPackets += clientApp->GetDnsReplyRxPackets();
    stats.clientDnsReplyRxBytes += clientApp->GetDnsReplyRxBytes();
  }
  for (const auto &dnsApp : m_dnsApps)
  {
    stats.dnsQueryRxPackets += dnsApp->GetDnsQueryRxPackets();
    stats.dnsQueryRxBytes += dnsApp->GetDnsQueryRxBytes();
    stats.dnsReplyTxPackets += dnsApp->GetDnsReplyTxPackets();
    stats.dnsReplyTxBytes += dnsApp->GetDnsReplyTxBytes();
    stats.cacheUpdateRxPackets += dnsApp->GetCacheUpdateRxPackets();
    stats.cacheUpdateRxBytes += dnsApp->GetCacheUpdateRxBytes();
  }
  for (const auto &cacheApp : m_cacheApps)
  {
    stats.cacheUpdateTxPackets += cacheApp->GetDnsUpdateTxPackets();
    stats.cacheUpdateTxBytes += cacheApp->GetDnsUpdateTxBytes();
  }
  return stats;
}

void
CdnHelper::SetOriginCatalog(uint32_t contentCount, uint32_t contentSize)
{
  m_originContentCount = contentCount;
  m_originContentSize = contentSize;
  m_originContentSizes.clear ();
}

void
CdnHelper::AddOriginContentRange(uint32_t firstContentId, uint32_t lastContentId, uint32_t contentSize)
{
  if (firstContentId > lastContentId)
  {
    NS_LOG_WARN ("Invalid origin content range: " << firstContentId << "-" << lastContentId);
    return;
  }

  for (uint32_t contentId = firstContentId; contentId <= lastContentId; ++contentId)
  {
    m_originContentSizes[contentId] = contentSize;
    for (auto &cacheApp : m_cacheApps)
    {
      cacheApp->AddVirtualRequestContent(contentId, contentSize);
    }
  }
}

void
CdnHelper::InstallOriginCatalog(const std::vector<ContentCatalogRange>& catalog)
{
  for (const auto& range : catalog)
  {
    AddOriginContentRange(range.firstContentId, range.lastContentId, range.contentSize);
  }
}

void
CdnHelper::PreloadCachesByZipf(uint64_t cacheCapacityBytes,
                               const PopularityTraceModel& popularity,
                               const std::vector<ContentCatalogRange>& catalog,
                               std::ostream& cacheOutput)
{
  uint32_t catalogSize = ContentTraceGenerator::GetCatalogSize(catalog);
  cacheOutput << "zipfAlpha " << popularity.GetConfig().zipfAlpha << "\n";
  cacheOutput << "distribution symmetric-zipf\n";
  cacheOutput << "cacheCapacityBytes " << cacheCapacityBytes << "\n";
  cacheOutput << "format: cacheIndex contentId contentSizeBytes usedBytesAfterInsert\n";

  for (uint32_t cacheIndex = 0; cacheIndex < m_cacheNodes.GetN(); ++cacheIndex)
  {
    Ptr<UniformRandomVariable> preloadRv = CreateObject<UniformRandomVariable>();

    uint64_t usedBytes = 0;
    std::set<uint32_t> selectedContents;
    uint32_t insertedContentCount = 0;
    double preloadTimeStepSeconds =
        m_virtualCacheRequestRate > 0.0 ? 1.0 / m_virtualCacheRequestRate / 0.65 : 0.0;

    while (selectedContents.size() < catalogSize)
    {
      uint32_t contentId = popularity.SampleContentId(0.0, cacheIndex, preloadRv);
      if (contentId == 0 || selectedContents.find(contentId) != selectedContents.end())
      {
        continue;
      }

      uint32_t contentSize = ContentTraceGenerator::GetContentSize(contentId, catalog);
      if (contentSize == 0)
      {
        selectedContents.insert(contentId);
        continue;
      }

      if (usedBytes + contentSize > cacheCapacityBytes)
      {
        cacheOutput << "cache " << cacheIndex << " stop contentId " << contentId
                    << " contentSizeBytes " << contentSize
                    << " usedBytes " << usedBytes << "\n";
        break;
      }

      double preloadInsertTimeSeconds =
          -static_cast<double> (insertedContentCount) * preloadTimeStepSeconds;
      PreloadCacheContent(cacheIndex, contentId, contentSize, preloadInsertTimeSeconds);
      selectedContents.insert(contentId);
      usedBytes += contentSize;
      ++insertedContentCount;
      cacheOutput << cacheIndex << " " << contentId << " " << contentSize << " "
                  << usedBytes << "\n";
    }

    cacheOutput << "cache " << cacheIndex << " summary contentCount "
                << selectedContents.size() << " usedBytes " << usedBytes << "\n";
  }
}

void
CdnHelper::InstallOriginServers(uint16_t port)
{
  m_originPort = port;
  for (uint32_t i = 0; i < m_originNodes.GetN(); ++i)
  {
    Ptr<OriginApplication> app = CreateObject<OriginApplication>();
    Address localAddr = InetSocketAddress(Ipv4Address::GetAny(), port);
    app->SetAttribute("Local", AddressValue(localAddr));
    if (m_originContentSizes.empty ())
    {
      for (uint32_t contentId = 1; contentId <= m_originContentCount; ++contentId)
      {
        app->AddContent (contentId, m_originContentSize);
      }
    }
    else
    {
      for (const auto &entry : m_originContentSizes)
      {
        app->AddContent (entry.first, entry.second);
      }
    }
    m_originNodes.Get(i)->AddApplication(app);
    app->SetStartTime(Seconds(0.));
    app->SetStopTime(Seconds(1000.));
    m_originApps.push_back(app);
  }
}

void
CdnHelper::InstallClients(const std::vector<std::vector<uint32_t>>& requestLists, uint16_t startPort)
{
  for (uint32_t i = 0; i < m_clientNodes.GetN(); ++i)
  {
    Ptr<ClientApplication> app = CreateObject<ClientApplication>();
    Address localAddr = InetSocketAddress(Ipv4Address::GetAny(), startPort + i);
    app->SetAttribute("Local", AddressValue(localAddr));
    if (m_dnsNodes.GetN () > 0)
    {
      Ipv4Address dnsIp = GetAddressOnSharedNetwork (m_dnsNodes.Get (0), m_clientNodes.Get (i));
      app->SetDnsServer (InetSocketAddress (dnsIp, m_dnsPort));
    }
    if (i < requestLists.size())
    {
      app->SetRequestList(requestLists[i]);
    }
    if (m_originNodes.GetN() > 0)
    {
      const auto fallback = InetSocketAddress(
          GetAddressOnSharedNetwork(m_originNodes.Get(0), m_clientNodes.Get(i)), m_originPort);
      app->SetOriginFallback(fallback);
      SetClientOriginFallback(i, fallback);
      for (uint32_t n = 0; n < m_originNodes.GetN(); ++n)
      {
        auto ipv4 = m_originNodes.Get(n)->GetObject<Ipv4>();
        for (uint32_t k = 0; k < ipv4->GetNInterfaces(); ++k)
          for (uint32_t j = 0; j < ipv4->GetNAddresses(k); ++j)
          {
            const auto ip = ipv4->GetAddress(k, j).GetLocal();
            if (!ip.IsLocalhost() && !ip.IsAny())
              app->RegisterOriginEndpoint(InetSocketAddress(ip, m_originPort));
          }
      }
    }
    m_clientNodes.Get(i)->AddApplication(app);
    app->SetStartTime(Seconds(0.));
    app->SetStopTime(Seconds(1000.));
    m_clientApps.push_back(app);
  }
}

} // namespace ns3
