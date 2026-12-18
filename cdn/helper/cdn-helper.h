#ifndef CDN_HELPER_H
#define CDN_HELPER_H

#include "ns3/node-container.h"
#include "ns3/ptr.h"
#include "ns3/address.h"
#include "ns3/inet-socket-address.h"
#include "ns3/dns-server-application.h"
#include "ns3/cache-application.h"
#include "ns3/origin-application.h"
#include "ns3/client-application.h"
#include "ns3/content-trace-generator.h"
#include "ns3/popularity-trace.h"
#include <functional>
#include <map>
#include <ostream>
#include <string>
#include <vector>

namespace ns3 {

struct CdnControlPlaneOverheadStats
{
  uint64_t clientDnsQueryTxPackets = 0;
  uint64_t clientDnsQueryTxBytes = 0;
  uint64_t clientDnsReplyRxPackets = 0;
  uint64_t clientDnsReplyRxBytes = 0;
  uint64_t dnsQueryRxPackets = 0;
  uint64_t dnsQueryRxBytes = 0;
  uint64_t dnsReplyTxPackets = 0;
  uint64_t dnsReplyTxBytes = 0;
  uint64_t cacheUpdateTxPackets = 0;
  uint64_t cacheUpdateTxBytes = 0;
  uint64_t cacheUpdateRxPackets = 0;
  uint64_t cacheUpdateRxBytes = 0;

  uint64_t GetTotalTxBytes () const;
  uint64_t GetTotalTxPackets () const;
};

class CdnHelper
{
public:
  CdnHelper(NodeContainer dnsNodes, NodeContainer cacheNodes, NodeContainer originNodes, NodeContainer clientNodes);

  void InstallDnsServer(uint16_t port);
  void InstallCacheServers(uint64_t cacheSize, uint16_t startPort);
  void SetCacheReplacementPolicy(const std::string& policyName);
  void SetDnsSelectionPolicy(const std::string& policyName);
  void SetDnsOrderedCandidateSelection(bool enabled);
  void SetDnsMultiReplyConfig(uint32_t maxAddresses, double growthThreshold);
  void SetDnsAdaptiveCandidateSelection(bool enabled, double uncertaintyAlpha);
  void SetCacheUpdateAnnouncementsEnabled(bool enabled);
  void SetCacheUpdateAnnouncementMode(const std::string& mode);
  void FlushCacheUpdateAnnouncements();
  void SetVirtualCacheRequests(bool enabled,
                               double requestRate,
                               uint32_t requestBatchSize,
                               double zipfAlpha,
                               uint32_t catalogSize,
                               double popularityUpdateInterval,
                               uint32_t popularityCenterShift);
  void SetCacheVirtualRequestRegion(uint32_t cacheIndex, uint32_t regionId);
  void SetOriginCatalog(uint32_t contentCount, uint32_t contentSize);
  void InstallOriginCatalog(const std::vector<ContentCatalogRange>& catalog);
  void AddOriginContentRange(uint32_t firstContentId, uint32_t lastContentId, uint32_t contentSize);
  void InstallOriginServers(uint16_t port);
  void InstallClients(const std::vector<std::vector<uint32_t>>& requestLists, uint16_t startPort);
  void PreloadCacheContent(uint32_t cacheIndex, uint32_t contentId, uint32_t size);
  void BeginInPathCacheFill(uint32_t cacheIndex, uint32_t contentId, uint32_t size);
  void PreloadCacheContent(uint32_t cacheIndex,
                           uint32_t contentId,
                           uint32_t size,
                           double dnsLastUpdateTimeSeconds);
  void PreloadCachesByZipf(uint64_t cacheCapacityBytes,
                           const PopularityTraceModel& popularity,
                           const std::vector<ContentCatalogRange>& catalog,
                           std::ostream& cacheOutput);
  void SetCacheSelectionMetric(uint32_t cacheIndex, double metric);
  void SetCachePolygonMetrics(uint32_t cacheIndex, double delayMetric, double bandwidthMetric);
  void SetOcrRouteMetric(uint32_t cacheIndex,
                         double cacheHitDelaySeconds,
                         double cacheMissDelaySeconds,
                         double originDelaySeconds);
  void RefreshOcrPopularityTable(uint32_t cacheIndex,
                                 const std::vector<double>& popularity,
                                 double requestRatePerSecond,
                                 double snapshotTimeSeconds);
  void SetContentBandwidthSensitive(uint32_t contentId, bool bandwidthSensitive);
  void SetCacheSelectionUncertainty(uint32_t cacheIndex, double uncertaintySeconds);
  void SetCacheNodeLabel(uint32_t cacheIndex, const std::string& label);
  void SetDefaultCacheNode(uint32_t cacheIndex);
  void SetOriginFallbackForCacheMiss();
  void SetOriginFallbackAddress(InetSocketAddress originAddr);
  void SetClientOriginFallback(uint32_t clientIndex, InetSocketAddress originAddr);
  void SetDnsResolutionObserver(std::function<void(Ipv4Address, uint32_t,
                                const CacheResolutionObservation&)> observer);
  CacheResolutionObservation ObserveCacheResolution(uint32_t contentId,
      const std::vector<InetSocketAddress>& selected, bool directoryMissToOrigin,
      uint32_t dnsIndex = 0) const;
  void SetCacheMissCallback(std::function<void(uint32_t)> callback);
  void SetCacheMissTargetCallback(std::function<void(uint32_t, InetSocketAddress)> callback);
  bool CacheHasContent(uint32_t cacheIndex, uint32_t contentId) const;
  double GetCacheContentConfidence(uint32_t cacheIndex,
                                   uint32_t contentId,
                                   double minimumConfidence) const;
  InetSocketAddress GetCacheAddress(uint32_t cacheIndex) const;
  InetSocketAddress GetOriginAddressForDns() const;
  CdnControlPlaneOverheadStats GetControlPlaneOverheadStats() const;
  uint64_t GetDnsCachedContentRecordCount() const;

private:
  NodeContainer m_dnsNodes;
  NodeContainer m_cacheNodes;
  NodeContainer m_originNodes;
  NodeContainer m_clientNodes;

  std::vector<Ptr<DnsServerApplication>> m_dnsApps;
  std::vector<Ptr<CacheApplication>> m_cacheApps;
  std::vector<Ptr<OriginApplication>> m_originApps;
  std::vector<Ptr<ClientApplication>> m_clientApps;

  uint16_t m_dnsPort;
  uint16_t m_originPort;
  uint16_t m_cacheStartPort;
  std::string m_dnsSelectionPolicyName;
  std::string m_cacheReplacementPolicyName;
  bool m_cacheUpdateAnnouncementsEnabled;
  std::string m_cacheUpdateAnnouncementMode;
  bool m_virtualCacheRequestsEnabled;
  double m_virtualCacheRequestRate;
  uint32_t m_virtualCacheRequestBatchSize;
  double m_virtualCacheZipfAlpha;
  double m_virtualPopularityUpdateInterval;
  uint32_t m_virtualPopularityCenterShift;
  uint32_t m_virtualCacheCatalogSize;
  uint32_t m_originContentCount;
  uint32_t m_originContentSize;
  std::map<uint32_t, uint32_t> m_originContentSizes;
};

} // namespace ns3

#endif // CDN_HELPER_H
