#ifndef CACHE_APPLICATION_H
#define CACHE_APPLICATION_H

#include "cache-replacement-policy.h"
#include "popularity-trace.h"
#include "ns3/application.h"
#include "ns3/address.h"
#include "ns3/event-id.h"
#include "ns3/socket.h"
#include "ns3/ptr.h"
#include "ns3/inet-socket-address.h"
#include "ns3/random-variable-stream.h"
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace ns3 {

class CacheApplication : public Application
{
public:
  static TypeId GetTypeId (void);
  CacheApplication ();
  virtual ~CacheApplication ();

  void SetDnsServer (InetSocketAddress dnsAddr);
  void SetOriginServer (InetSocketAddress originAddr);
  void SetAdvertisedCacheAddress (InetSocketAddress cacheAddr);
  void SetReplacementPolicy (const std::string& policyName);
  void SetDnsUpdateAnnouncementsEnabled (bool enabled);
  void SetDnsUpdateAnnouncementMode (const std::string& mode);
  void SetCacheContentUpdateCallback (std::function<void(uint32_t, bool)> callback);
  void FlushPendingCacheContentUpdates (void);
  void PreloadContent (uint32_t contentId, uint32_t size);
  void BeginInPathFill (uint32_t contentId, uint32_t size);
  void AddVirtualRequestContent (uint32_t contentId, uint32_t size);
  void SetVirtualRequestCatalogSize (uint32_t catalogSize);
  void SetVirtualRequestRegion (uint32_t regionId);

  uint64_t GetCacheHit () const;
  uint64_t GetCacheMiss () const;
  // Read-only observation; does not touch LRU order or hit/miss counters.
  bool HasCachedContent (uint32_t contentId) const;
  uint64_t GetDnsUpdateTxPackets () const;
  uint64_t GetDnsUpdateTxBytes () const;

protected:
  virtual void StartApplication (void);
  virtual void StopApplication (void);

private:
  struct PendingCacheUpdate
  {
    uint32_t contentId;
    bool present;
    double updateTimeSeconds;
    uint32_t contentSizeBytes;
  };

  // === Client-facing server side ===
  bool ConnectionRequested (Ptr<Socket> socket, const Address &from);
  void HandleClientAccept (Ptr<Socket> socket, const Address &from);
  void HandleClientRead (Ptr<Socket> socket);
  void SendToClient (Ptr<Socket> socket, uint32_t contentId, bool cacheHit);
  void ContinueContentSend (Ptr<Socket> socket);
  void HandleContentSendAvailable (Ptr<Socket> socket, uint32_t available);

  // === Origin-facing client side ===
  void HandleOriginConnect (Ptr<Socket> socket);
  void HandleOriginConnectFailed (Ptr<Socket> socket);
  void RequestFromOrigin (uint32_t contentId, Ptr<Socket> clientSocket);
  void HandleOriginRead (Ptr<Socket> socket);

  // === DNS-facing update side ===
  void HandleDnsConnect (Ptr<Socket> socket);
  void HandleDnsConnectFailed (Ptr<Socket> socket);
  void SendCacheContentUpdateAnnouncement (uint32_t contentId,
                                           bool present,
                                           double updateTimeSeconds,
                                           uint32_t contentSizeBytes);
  void SendCacheContentUpdateReport (const std::vector<PendingCacheUpdate>& updates);

  // === Cache management ===
  bool HasContent (uint32_t contentId) const;
  void InsertContent (uint32_t contentId, uint32_t size);
  void NotifyContentUpdate (uint32_t contentId, bool present, uint32_t contentSizeBytes);
  void ScheduleNextVirtualRequest (void);
  void GenerateVirtualRequest (void);

  // === Internal state ===
  Ptr<Socket> m_clientSocket;   // server socket
  Ptr<Socket> m_dnsSocket;      // DNS update socket
  std::vector<Ptr<Socket>> m_clientConnections;
  std::map<Ptr<Socket>, std::vector<uint8_t>> m_clientRequestBuffers;

  Address m_local;
  Address m_dnsAddr;
  Address m_originAddr;
  InetSocketAddress m_advertisedCacheAddr;
  bool m_dnsConnected;
  bool m_dnsUpdateAnnouncementsEnabled;
  std::string m_dnsUpdateAnnouncementMode;
  bool m_immediateUpdatePerPacket;

  uint64_t m_cacheSize;   // bytes
  std::string m_replacementPolicyName;
  std::unique_ptr<CacheReplacementPolicy> m_replacementPolicy;
  std::function<void(uint32_t, bool)> m_cacheContentUpdateCallback;

  uint64_t m_cacheHit;
  uint64_t m_cacheMiss;
  uint64_t m_dnsUpdateTxPackets;
  uint64_t m_dnsUpdateTxBytes;
  bool m_enableVirtualRequests;
  double m_virtualRequestRate;
  uint32_t m_virtualRequestBatchSize;
  double m_virtualZipfAlpha;
  double m_virtualPopularityUpdateInterval;
  uint32_t m_virtualPopularityCenterShift;
  uint32_t m_virtualCatalogSize;
  uint32_t m_virtualRegionId;
  PopularityTraceModel m_virtualPopularity;
  Ptr<UniformRandomVariable> m_virtualRequestRv;
  EventId m_virtualRequestEvent;
  std::map<uint32_t, uint32_t> m_virtualContentSizes;
  std::map<uint32_t, uint32_t> m_contentSizeMetadata;
  std::map<uint32_t, uint32_t> m_inPathFills;

  struct SendState
  {
    uint32_t contentId;
    uint32_t totalSize;
    uint32_t sentBytes;
    bool cacheHit;
  };
  std::map<Ptr<Socket>, SendState> m_sendStates;

  struct OriginRequestState
  {
    uint32_t contentId;
    Ptr<Socket> clientSocket;
    bool headerReceived;
    uint8_t header[8];
    uint32_t headerBytes;
    uint32_t responseContentId;
    uint32_t expectedSize;
    uint32_t receivedSize;
    bool requestSent;
  };
  std::map<Ptr<Socket>, OriginRequestState> m_originRequests;

  std::vector<PendingCacheUpdate> m_pendingCacheUpdates;
};

} // namespace ns3

#endif // CACHE_APPLICATION_H
