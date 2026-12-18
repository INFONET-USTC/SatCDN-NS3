#ifndef DNS_SERVER_APPLICATION_H
#define DNS_SERVER_APPLICATION_H

#include "ns3/application.h"
#include "ns3/address.h"
#include "ns3/socket.h"
#include "ns3/ptr.h"
#include "ns3/inet-socket-address.h"
#include "ns3/ipv4-address.h"
#include "ocr-routing-strategy.h"
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace ns3 {

class DnsServerApplication : public Application
{
public:
  static TypeId GetTypeId (void);
  DnsServerApplication ();
  virtual ~DnsServerApplication ();

  // Register a cache server (IPv4 + port)
  void RegisterCache (InetSocketAddress cacheAddr);
  void SetCacheSelectionMetric (InetSocketAddress cacheAddr, double metric);
  void SetOcrRouteMetric (InetSocketAddress cacheAddr,
                          double cacheHitDelaySeconds,
                          double cacheMissDelaySeconds,
                          double originDelaySeconds);
  void RefreshOcrPopularityTable (InetSocketAddress cacheAddr,
                                  const std::vector<double>& popularity,
                                  double requestRatePerSecond,
                                  double snapshotTimeSeconds);
  void SetCachePolygonMetrics (InetSocketAddress cacheAddr, double delayMetric, double bandwidthMetric);
  void SetContentBandwidthSensitive (uint32_t contentId, bool bandwidthSensitive);
  void SetCacheSelectionUncertainty (InetSocketAddress cacheAddr, double uncertaintySeconds);
  void SetSelectionPolicy (const std::string &policyName);
  void SetOrderedCandidateSelectionEnabled (bool enabled);
  void SetMultiReplyConfig (uint32_t maxAddresses, double growthThreshold);
  void SetAdaptiveCandidateSelection (bool enabled, double uncertaintyAlpha);
  void SetCacheNodeLabel (InetSocketAddress cacheAddr, const std::string &label);
  void SetDefaultCache (InetSocketAddress cacheAddr);
  void SetOriginFallback (InetSocketAddress originAddr);
  // Queries are raw 4-byte content IDs, so a query may begin with the cache
  // update tag 0xfe. Helpers register every client interface automatically;
  // standalone clients must register their query source address explicitly.
  void RegisterQueryClient (Ipv4Address clientAddr);
  void SetClientOriginFallback (Ipv4Address clientAddr, InetSocketAddress originAddr);
  void SetResolutionObserver (std::function<void(Ipv4Address, uint32_t,
                              const std::vector<InetSocketAddress>&, bool)> observer);
  void SetCacheMissCallback (std::function<void(uint32_t)> callback);
  void SetCacheMissTargetCallback (std::function<void(uint32_t, InetSocketAddress)> callback);
  uint64_t GetDnsQueryRxPackets () const;
  uint64_t GetDnsQueryRxBytes () const;
  uint64_t GetDnsReplyTxPackets () const;
  uint64_t GetDnsReplyTxBytes () const;
  uint64_t GetCacheUpdateRxPackets () const;
  uint64_t GetCacheUpdateRxBytes () const;

  // Update content availability at a cache server
  void AddCacheContent (InetSocketAddress cacheAddr,
                        uint32_t contentId,
                        double lastUpdateTimeSeconds,
                        uint32_t contentSizeBytes);
  void RemoveCacheContent (InetSocketAddress cacheAddr, uint32_t contentId);
  bool HasCacheContent (InetSocketAddress cacheAddr, uint32_t contentId) const;
  uint64_t GetCachedContentRecordCount() const;
  double GetCacheContentConfidence (InetSocketAddress cacheAddr,
                                    uint32_t contentId,
                                    double minimumConfidence) const;

protected:
  virtual void StartApplication (void);
  virtual void StopApplication (void);

private:
  bool ConnectionRequested (Ptr<Socket> socket, const Address &from);
  void HandleAccept (Ptr<Socket> socket, const Address &from);
  void HandleRead (Ptr<Socket> socket);
  void HandleCacheUpdate (const uint8_t* buffer);
  void HandleDnsQuery (Ptr<Socket> socket, const uint8_t* buffer);
  InetSocketAddress SelectCache (uint32_t contentId);
  std::vector<InetSocketAddress> SelectCaches (uint32_t contentId,
      const InetSocketAddress* clientOrigin = nullptr, bool* directoryMissToOrigin = nullptr);

  Ptr<Socket> m_socket;
  std::vector<Ptr<Socket>> m_connections;
  std::map<Ptr<Socket>, std::vector<uint8_t>> m_rxBuffers;
  Address     m_local;

  struct CacheContentState
  {
    double lastUpdateTimeSeconds;
    uint32_t contentSizeBytes;
  };

  // cacheAddr -> contentId -> cache content metadata
  std::map<InetSocketAddress, std::map<uint32_t, CacheContentState>> m_cacheTable;
  std::map<InetSocketAddress, double> m_cacheMetrics;
  OcrRoutingStrategy m_ocrRouting;
  std::map<InetSocketAddress, double> m_cachePolygonDelayMetrics;
  std::map<InetSocketAddress, double> m_cachePolygonBandwidthMetrics;
  std::map<uint32_t, bool> m_contentBandwidthSensitive;
  std::map<InetSocketAddress, double> m_cacheUncertainties;
  std::map<InetSocketAddress, std::string> m_cacheLabels;
  std::map<InetSocketAddress, double> m_averageReplacementTimeSeconds;
  std::map<InetSocketAddress, uint64_t> m_replacementSampleCounts;
  std::string m_selectionPolicyName;
  bool m_orderedCandidateSelectionEnabled;
  uint32_t m_multiReplyMaxAddresses;
  double m_multiReplyGrowthThreshold;
  bool m_adaptiveCandidateSelectionEnabled;
  double m_uncertaintyAlpha;
  InetSocketAddress m_defaultCacheAddr;
  InetSocketAddress m_originFallbackAddr;
  std::map<Ipv4Address, InetSocketAddress> m_clientOriginFallbacks;
  std::set<Ipv4Address> m_queryClients;
  std::function<void(Ipv4Address, uint32_t, const std::vector<InetSocketAddress>&, bool)>
      m_resolutionObserver;
  bool m_hasDefaultCache;
  bool m_hasOriginFallback;
  uint64_t m_dnsQueryRxPackets;
  uint64_t m_dnsQueryRxBytes;
  uint64_t m_dnsReplyTxPackets;
  uint64_t m_dnsReplyTxBytes;
  uint64_t m_cacheUpdateRxPackets;
  uint64_t m_cacheUpdateRxBytes;
  std::function<void(uint32_t)> m_cacheMissCallback;
  std::function<void(uint32_t, InetSocketAddress)> m_cacheMissTargetCallback;

  // list of cache addresses
  std::vector<InetSocketAddress> m_cacheList;
};

} // namespace ns3

#endif // DNS_SERVER_APPLICATION_H
