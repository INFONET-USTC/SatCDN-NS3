#include "cache-application.h"
#include "ns3/log.h"
#include "ns3/packet.h"
#include "ns3/tcp-socket-factory.h"
#include "ns3/core-module.h"
#include "ns3/double.h"
#include "ns3/boolean.h"
#include <algorithm>
#include <cstring>
#include <utility>

namespace ns3 {

NS_LOG_COMPONENT_DEFINE ("CacheApplication");
NS_OBJECT_ENSURE_REGISTERED (CacheApplication);

namespace {

constexpr uint32_t kClientContentHeaderSize = 12;
constexpr uint32_t kClientRequestSize = 2 * sizeof (uint32_t);
constexpr uint32_t kContentChunkSize = 1024;
constexpr uint8_t kDnsCacheUpdateMessageType = 0xfe;
constexpr uint32_t kDnsCacheUpdateRecordSize = 24;

Ptr<Packet>
CreateContentChunk (uint32_t contentId,
                    uint32_t totalSize,
                    bool cacheHit,
                    uint32_t offset,
                    uint32_t maxBytes)
{
  uint8_t header[kClientContentHeaderSize];
  uint32_t cacheHitFlag = cacheHit ? 1 : 0;
  std::memcpy (header, &contentId, sizeof (contentId));
  std::memcpy (header + 4, &totalSize, sizeof (totalSize));
  std::memcpy (header + 8, &cacheHitFlag, sizeof (cacheHitFlag));

  uint32_t chunkSize = std::min (maxBytes, totalSize - offset);

  if (offset < kClientContentHeaderSize)
    {
      uint32_t headerBytes = std::min (chunkSize, kClientContentHeaderSize - offset);
      Ptr<Packet> packet = Create<Packet> (header + offset, headerBytes);
      if (chunkSize > headerBytes)
        {
          packet->AddAtEnd (Create<Packet> (chunkSize - headerBytes));
        }
      return packet;
    }

  return Create<Packet> (chunkSize);
}

} // namespace

TypeId
CacheApplication::GetTypeId (void)
{
  static TypeId tid = TypeId ("ns3::CacheApplication")
    .SetParent<Application> ()
    .SetGroupName ("Applications")
    .AddConstructor<CacheApplication> ()
    .AddAttribute ("Local",
               "Local address to bind",
               AddressValue (),
               MakeAddressAccessor (&CacheApplication::m_local),
               MakeAddressChecker ())
    .AddAttribute ("CacheSize",
                   "Cache size in bytes",
                   UintegerValue (50 * 1024 * 1024),
                   MakeUintegerAccessor (&CacheApplication::m_cacheSize),
                   MakeUintegerChecker<uint64_t> ())
    .AddAttribute ("ReplacementPolicy",
                   "Cache replacement policy name",
                   StringValue ("LRU"),
                   MakeStringAccessor (&CacheApplication::m_replacementPolicyName),
                   MakeStringChecker ())
    .AddAttribute ("ImmediateUpdatePerPacket",
                   "Limit immediate DNS updates to one 24-byte record per TCP data segment",
                   BooleanValue (true),
                   MakeBooleanAccessor (&CacheApplication::m_immediateUpdatePerPacket),
                   MakeBooleanChecker ())
    .AddAttribute ("EnableVirtualRequests",
                   "Enable locally generated virtual cache requests",
                   BooleanValue (false),
                   MakeBooleanAccessor (&CacheApplication::m_enableVirtualRequests),
                   MakeBooleanChecker ())
    .AddAttribute ("VirtualRequestRate",
                   "Virtual request batch generation rate in batches per second",
                   DoubleValue (0.0),
                   MakeDoubleAccessor (&CacheApplication::m_virtualRequestRate),
                   MakeDoubleChecker<double> (0.0))
    .AddAttribute ("VirtualRequestBatchSize",
                   "Number of content requests generated in each virtual request batch",
                   UintegerValue (1),
                   MakeUintegerAccessor (&CacheApplication::m_virtualRequestBatchSize),
                   MakeUintegerChecker<uint32_t> (1))
    .AddAttribute ("VirtualZipfAlpha",
                   "Zipf alpha for locally generated virtual cache requests",
                   DoubleValue (1.0),
                   MakeDoubleAccessor (&CacheApplication::m_virtualZipfAlpha),
                   MakeDoubleChecker<double> (0.0))
    .AddAttribute ("VirtualPopularityUpdateInterval",
                   "Popularity vector update interval for virtual requests, in seconds",
                   DoubleValue (7.5),
                   MakeDoubleAccessor (&CacheApplication::m_virtualPopularityUpdateInterval),
                   MakeDoubleChecker<double> (0.0))
    .AddAttribute ("VirtualPopularityCenterShift",
                   "Symmetric Zipf center offset applied at each popularity update",
                   UintegerValue (2),
                   MakeUintegerAccessor (&CacheApplication::m_virtualPopularityCenterShift),
                   MakeUintegerChecker<uint32_t> ())
    .AddAttribute ("VirtualRegionId",
                   "Region identifier used by locally generated virtual cache requests",
                   UintegerValue (0),
                   MakeUintegerAccessor (&CacheApplication::m_virtualRegionId),
                   MakeUintegerChecker<uint32_t> ())
    .AddAttribute ("VirtualCatalogSize",
                   "Catalog size for locally generated virtual cache requests",
                   UintegerValue (1),
                   MakeUintegerAccessor (&CacheApplication::m_virtualCatalogSize),
                   MakeUintegerChecker<uint32_t> (1));
  return tid;
}

CacheApplication::CacheApplication ()
  : m_clientSocket (0),
    m_dnsSocket (0),
    m_advertisedCacheAddr (Ipv4Address::GetZero (), 0),
    m_dnsConnected (false),
    m_dnsUpdateAnnouncementsEnabled (true),
    m_dnsUpdateAnnouncementMode ("Immediate"),
    m_immediateUpdatePerPacket (true),
    m_cacheSize (0),
    m_replacementPolicyName ("LRU"),
    m_replacementPolicy (std::make_unique<LruCacheReplacementPolicy> ()),
    m_cacheHit (0),
    m_cacheMiss (0),
    m_dnsUpdateTxPackets (0),
    m_dnsUpdateTxBytes (0),
    m_enableVirtualRequests (false),
    m_virtualRequestRate (0.0),
    m_virtualRequestBatchSize (1),
    m_virtualZipfAlpha (1.0),
    m_virtualPopularityUpdateInterval (7.5),
    m_virtualPopularityCenterShift (2),
    m_virtualCatalogSize (1),
    m_virtualRegionId (0)
{
  NS_LOG_FUNCTION (this);
}

CacheApplication::~CacheApplication ()
{
  NS_LOG_FUNCTION (this);
  m_clientSocket = 0;
  m_dnsSocket = 0;
}

void
CacheApplication::SetDnsServer (InetSocketAddress dnsAddr)
{
  m_dnsAddr = dnsAddr;
}

void
CacheApplication::SetOriginServer (InetSocketAddress originAddr)
{
  m_originAddr = originAddr;
}

void
CacheApplication::SetAdvertisedCacheAddress (InetSocketAddress cacheAddr)
{
  m_advertisedCacheAddr = cacheAddr;
}

void
CacheApplication::SetReplacementPolicy (const std::string& policyName)
{
  m_replacementPolicyName = policyName;

  if (policyName == "LRU" || policyName == "lru")
    {
      m_replacementPolicy = std::make_unique<LruCacheReplacementPolicy> ();
      m_replacementPolicy->SetCapacity (m_cacheSize);
      return;
    }

  NS_FATAL_ERROR ("Unsupported cache replacement policy: " << policyName);
}

void
CacheApplication::SetDnsUpdateAnnouncementsEnabled (bool enabled)
{
  m_dnsUpdateAnnouncementsEnabled = enabled;
  if (!enabled)
    {
      m_pendingCacheUpdates.clear ();
    }
}

void
CacheApplication::SetDnsUpdateAnnouncementMode (const std::string& mode)
{
  if (mode == "Immediate" || mode == "immediate")
    {
      m_dnsUpdateAnnouncementMode = "Immediate";
      m_dnsUpdateAnnouncementsEnabled = true;
      return;
    }

  if (mode == "Deferred" || mode == "deferred")
    {
      m_dnsUpdateAnnouncementMode = "Deferred";
      m_dnsUpdateAnnouncementsEnabled = true;
      return;
    }

  if (mode == "Disabled" || mode == "disabled")
    {
      m_dnsUpdateAnnouncementMode = "Disabled";
      m_dnsUpdateAnnouncementsEnabled = false;
      m_pendingCacheUpdates.clear ();
      return;
    }

  NS_FATAL_ERROR ("Unsupported DNS update announcement mode: " << mode);
}

void
CacheApplication::SetCacheContentUpdateCallback (std::function<void(uint32_t, bool)> callback)
{
  m_cacheContentUpdateCallback = std::move (callback);
}

void
CacheApplication::PreloadContent (uint32_t contentId, uint32_t size)
{
  m_inPathFills.erase (contentId);
  InsertContent (contentId, size);
  NS_LOG_INFO ("Cache preloaded content " << contentId << " size=" << size);
}

void
CacheApplication::BeginInPathFill (uint32_t contentId, uint32_t size)
{
  m_inPathFills[contentId] = size;
  NS_LOG_INFO ("Cache began in-path fill for content " << contentId << " size=" << size);
}

void
CacheApplication::AddVirtualRequestContent (uint32_t contentId, uint32_t size)
{
  m_virtualContentSizes[contentId] = size;
  m_virtualCatalogSize = std::max (m_virtualCatalogSize, contentId);
}

void
CacheApplication::SetVirtualRequestCatalogSize (uint32_t catalogSize)
{
  m_virtualCatalogSize = std::max<uint32_t> (1, catalogSize);
}

void
CacheApplication::SetVirtualRequestRegion (uint32_t regionId)
{
  m_virtualRegionId = regionId;
}

void
CacheApplication::StartApplication (void)
{
  NS_LOG_FUNCTION (this);
  if (!m_replacementPolicy)
    {
      SetReplacementPolicy (m_replacementPolicyName);
    }
  else
    {
      m_replacementPolicy->SetCapacity (m_cacheSize);
    }

  // === Client-facing socket (server) ===
  m_clientSocket = Socket::CreateSocket (GetNode (), TcpSocketFactory::GetTypeId ());
  InetSocketAddress local = InetSocketAddress::ConvertFrom (m_local);
  m_clientSocket->Bind (local);
  m_clientSocket->Listen ();
  m_clientSocket->SetAcceptCallback (
      MakeCallback (&CacheApplication::ConnectionRequested, this),
      MakeCallback (&CacheApplication::HandleClientAccept, this));

  // === DNS-facing socket (content update announcements) ===
  if (!InetSocketAddress::ConvertFrom (m_dnsAddr).GetIpv4 ().IsAny ())
    {
      m_dnsSocket = Socket::CreateSocket (GetNode (), TcpSocketFactory::GetTypeId ());
      if (m_dnsUpdateAnnouncementMode == "Immediate" && m_immediateUpdatePerPacket)
        {
          // TCP defers SendPendingData by one time step, so same-event Send
          // calls may share a segment even with Nagle disabled. A record-sized
          // MSS preserves one update per data segment without changing the
          // application workload or any content-transfer socket.
          m_dnsSocket->SetAttribute ("TcpNoDelay", BooleanValue (true));
          m_dnsSocket->SetAttribute ("SegmentSize", UintegerValue (kDnsCacheUpdateRecordSize));
        }
      InetSocketAddress dnsAddr = InetSocketAddress::ConvertFrom (m_dnsAddr);
      m_dnsSocket->SetConnectCallback (
          MakeCallback (&CacheApplication::HandleDnsConnect, this),
          MakeCallback (&CacheApplication::HandleDnsConnectFailed, this));
      m_dnsSocket->Connect (dnsAddr);
    }

  if (m_enableVirtualRequests && m_virtualRequestRate > 0.0)
    {
      PopularityTraceConfig config;
      config.catalogSize = m_virtualCatalogSize;
      config.zipfAlpha = m_virtualZipfAlpha;
      config.updateIntervalSeconds = m_virtualPopularityUpdateInterval;
      config.centerShift = m_virtualPopularityCenterShift;
      config.baseCenter = (m_virtualCatalogSize + 1) / 2;
      m_virtualPopularity.SetConfig (config);
      m_virtualRequestRv = CreateObject<UniformRandomVariable> ();
      ScheduleNextVirtualRequest ();
    }
}

void
CacheApplication::StopApplication (void)
{
  NS_LOG_FUNCTION (this);

  if (m_clientSocket)
    {
      m_clientSocket->Close ();
      m_clientSocket->SetRecvCallback (MakeNullCallback<void, Ptr<Socket> > ());
    }

  for (auto &socket : m_clientConnections)
    {
      socket->Close ();
    }
  m_clientConnections.clear ();
  m_clientRequestBuffers.clear ();
  m_sendStates.clear ();

  for (auto &entry : m_originRequests)
    {
      entry.first->Close ();
    }
  m_originRequests.clear ();

  if (m_dnsSocket)
    {
      m_dnsSocket->Close ();
    }

  if (m_virtualRequestEvent.IsPending ())
    {
      Simulator::Cancel (m_virtualRequestEvent);
    }
}

bool
CacheApplication::ConnectionRequested (Ptr<Socket> socket, const Address &from)
{
  NS_LOG_FUNCTION (this << socket << from);
  return true;
}

void
CacheApplication::HandleClientAccept (Ptr<Socket> socket, const Address &from)
{
  NS_LOG_INFO ("Cache accepted client connection from " << InetSocketAddress::ConvertFrom (from).GetIpv4 ());
  socket->SetRecvCallback (MakeCallback (&CacheApplication::HandleClientRead, this));
  m_clientConnections.push_back (socket);
}

void
CacheApplication::HandleOriginConnect (Ptr<Socket> socket)
{
  NS_LOG_INFO ("Cache connected to origin");

  auto it = m_originRequests.find (socket);
  if (it == m_originRequests.end () || it->second.requestSent)
    {
      return;
    }

  Ptr<Packet> request = Create<Packet> (reinterpret_cast<uint8_t*> (&it->second.contentId), sizeof(uint32_t));
  socket->Send (request);
  it->second.requestSent = true;
}

void
CacheApplication::HandleOriginConnectFailed (Ptr<Socket> socket)
{
  NS_LOG_WARN ("Cache failed to connect to origin");
}

void
CacheApplication::HandleDnsConnect (Ptr<Socket> socket)
{
  NS_LOG_INFO ("Cache connected to DNS for content update announcements");
  m_dnsConnected = true;
  FlushPendingCacheContentUpdates ();
}

void
CacheApplication::HandleDnsConnectFailed (Ptr<Socket> socket)
{
  NS_LOG_WARN ("Cache failed to connect to DNS for content update announcements");
  m_dnsConnected = false;
}

void
CacheApplication::HandleClientRead (Ptr<Socket> socket)
{
  Ptr<Packet> packet;
  Address from;

  while ((packet = socket->RecvFrom (from)))
    {
      if (packet->GetSize () == 0)
        {
          break;
        }

      std::vector<uint8_t>& requestBuffer = m_clientRequestBuffers[socket];
      uint32_t oldSize = requestBuffer.size ();
      requestBuffer.resize (oldSize + packet->GetSize ());
      packet->CopyData (requestBuffer.data () + oldSize, packet->GetSize ());

      while (requestBuffer.size () >= kClientRequestSize)
        {
          uint32_t contentId = 0;
          uint32_t allowCacheFillFlag = 0;
          std::memcpy (&contentId, requestBuffer.data (), sizeof (contentId));
          std::memcpy (&allowCacheFillFlag,
                       requestBuffer.data () + sizeof (contentId),
                       sizeof (allowCacheFillFlag));
          requestBuffer.erase (requestBuffer.begin (),
                               requestBuffer.begin () + kClientRequestSize);

          bool allowCacheFill = allowCacheFillFlag != 0;
          NS_LOG_INFO ("Cache received request for content " << contentId
                       << " allowCacheFill=" << allowCacheFill);

          if (HasContent (contentId))
            {
              NS_LOG_INFO ("Cache hit for content " << contentId);
              m_cacheHit++;
              SendToClient (socket, contentId, true);
            }
          else
            {
              NS_LOG_INFO ("Cache miss for content " << contentId
                           << " allowCacheFill=" << allowCacheFill);
              m_cacheMiss++;
              if (allowCacheFill)
                {
                  RequestFromOrigin (contentId, socket);
                }
              else
                {
                  SendToClient (socket, contentId, false);
                }
            }
        }
    }
}

void
CacheApplication::SendToClient (Ptr<Socket> socket, uint32_t contentId, bool cacheHit)
{
  uint32_t size = m_replacementPolicy->GetContentSize (contentId);
  uint32_t totalSize = std::max<uint32_t> (size, kClientContentHeaderSize);

  m_sendStates[socket] = SendState{contentId, totalSize, 0, cacheHit};
  socket->SetSendCallback (MakeCallback (&CacheApplication::HandleContentSendAvailable, this));
  ContinueContentSend (socket);

  m_replacementPolicy->Touch (contentId);
}

void
CacheApplication::ContinueContentSend (Ptr<Socket> socket)
{
  auto stateIt = m_sendStates.find (socket);
  if (stateIt == m_sendStates.end ())
    {
      return;
    }

  SendState &state = stateIt->second;
  while (state.sentBytes < state.totalSize)
    {
      uint32_t remaining = state.totalSize - state.sentBytes;
      uint32_t chunkSize = std::min (kContentChunkSize, remaining);
      Ptr<Packet> chunk = CreateContentChunk (state.contentId,
                                             state.totalSize,
                                             state.cacheHit,
                                             state.sentBytes,
                                             chunkSize);
      int sent = socket->Send (chunk);
      if (sent <= 0)
        {
          return;
        }
      state.sentBytes += static_cast<uint32_t> (sent);
    }

  NS_LOG_INFO ("Cache sent content " << state.contentId
               << " size=" << state.totalSize
               << " cacheHit=" << state.cacheHit);
  socket->SetSendCallback (MakeNullCallback<void, Ptr<Socket>, uint32_t> ());
  m_sendStates.erase (stateIt);
}

void
CacheApplication::HandleContentSendAvailable (Ptr<Socket> socket, uint32_t available)
{
  ContinueContentSend (socket);
}

void
CacheApplication::RequestFromOrigin (uint32_t contentId, Ptr<Socket> clientSocket)
{
  Ptr<Socket> originSocket = Socket::CreateSocket (GetNode (), TcpSocketFactory::GetTypeId ());
  OriginRequestState state;
  state.contentId = contentId;
  state.clientSocket = clientSocket;
  state.headerReceived = false;
  state.headerBytes = 0;
  state.responseContentId = 0;
  state.expectedSize = 0;
  state.receivedSize = 0;
  state.requestSent = false;
  m_originRequests[originSocket] = state;

  InetSocketAddress originAddr = InetSocketAddress::ConvertFrom (m_originAddr);
  originSocket->SetConnectCallback (
      MakeCallback (&CacheApplication::HandleOriginConnect, this),
      MakeCallback (&CacheApplication::HandleOriginConnectFailed, this));
  originSocket->SetRecvCallback (MakeCallback (&CacheApplication::HandleOriginRead, this));
  originSocket->Connect (originAddr);
}

void
CacheApplication::HandleOriginRead (Ptr<Socket> socket)
{
  auto stateIt = m_originRequests.find (socket);
  if (stateIt == m_originRequests.end ())
    {
      return;
    }

  OriginRequestState &state = stateIt->second;
  Ptr<Packet> packet;

  while ((packet = socket->Recv ()))
    {
      if (packet->GetSize () == 0)
        {
          break;
        }

      uint32_t packetSize = packet->GetSize ();
      state.receivedSize += packetSize;

      if (!state.headerReceived)
        {
          uint32_t needed = sizeof (state.header) - state.headerBytes;
          uint32_t toCopy = std::min (needed, packetSize);
          packet->CopyData (state.header + state.headerBytes, toCopy);
          state.headerBytes += toCopy;

          if (state.headerBytes == sizeof (state.header))
            {
              std::memcpy (&state.responseContentId, state.header, sizeof (state.responseContentId));
              std::memcpy (&state.expectedSize, state.header + 4, sizeof (state.expectedSize));
              state.headerReceived = true;
            }
        }

      if (!state.headerReceived || state.receivedSize < state.expectedSize)
        {
          continue;
        }

      uint32_t contentId = state.contentId;
      Ptr<Socket> clientSocket = state.clientSocket;
      uint32_t expectedSize = state.expectedSize;

      InsertContent (contentId, expectedSize);
      SendToClient (clientSocket, contentId, false);

      NS_LOG_INFO ("Cache fetched and served content " << contentId
                   << " size=" << expectedSize);

      socket->Close ();
      m_originRequests.erase (stateIt);
      return;
    }
}

bool
CacheApplication::HasContent (uint32_t contentId) const
{
  return m_replacementPolicy && m_replacementPolicy->HasContent (contentId);
}

void
CacheApplication::InsertContent (uint32_t contentId, uint32_t size)
{
  if (!m_replacementPolicy)
    {
      SetReplacementPolicy (m_replacementPolicyName);
    }
  else
    {
      m_replacementPolicy->SetCapacity (m_cacheSize);
  }

  bool wasPresent = m_replacementPolicy->HasContent (contentId);
  std::vector<uint32_t> evictedContents = m_replacementPolicy->Insert (contentId, size);
  bool isPresent = m_replacementPolicy->HasContent (contentId);

  for (uint32_t evictedContentId : evictedContents)
    {
      uint32_t evictedSize = 0;
      auto sizeIt = m_contentSizeMetadata.find (evictedContentId);
      if (sizeIt != m_contentSizeMetadata.end ())
        {
          evictedSize = sizeIt->second;
          m_contentSizeMetadata.erase (sizeIt);
        }
      NotifyContentUpdate (evictedContentId, false, evictedSize);
      NS_LOG_INFO ("Cache evicted content " << evictedContentId
                   << " policy=" << m_replacementPolicy->GetName ());
    }

  if (isPresent && !wasPresent)
    {
      NotifyContentUpdate (contentId, true, size);
    }
  if (isPresent)
    {
      m_contentSizeMetadata[contentId] = size;
    }
}

void
CacheApplication::NotifyContentUpdate (uint32_t contentId, bool present, uint32_t contentSizeBytes)
{
  double updateTimeSeconds = Simulator::Now ().GetSeconds ();
  if (m_cacheContentUpdateCallback)
    {
      m_cacheContentUpdateCallback (contentId, present);
    }

  if (m_dnsUpdateAnnouncementMode == "Deferred")
    {
      m_pendingCacheUpdates.push_back ({contentId, present, updateTimeSeconds, contentSizeBytes});
      return;
    }

  SendCacheContentUpdateAnnouncement (contentId, present, updateTimeSeconds, contentSizeBytes);
}

void
CacheApplication::ScheduleNextVirtualRequest (void)
{
  if (!m_enableVirtualRequests || m_virtualRequestRate <= 0.0)
    {
      return;
    }

  m_virtualRequestEvent =
      Simulator::Schedule (Seconds (1.0 / m_virtualRequestRate),
                           &CacheApplication::GenerateVirtualRequest,
                           this);
}

bool
CacheApplication::HasCachedContent (uint32_t contentId) const
{
  return HasContent (contentId);
}

void
CacheApplication::GenerateVirtualRequest (void)
{
  if (!m_virtualRequestRv)
    {
      ScheduleNextVirtualRequest ();
      return;
    }

  for (uint32_t requestIndex = 0; requestIndex < m_virtualRequestBatchSize; ++requestIndex)
    {
      uint32_t contentId = m_virtualPopularity.SampleContentId (Simulator::Now ().GetSeconds (),
                                                                m_virtualRegionId,
                                                                m_virtualRequestRv);
      if (contentId == 0)
        {
          continue;
        }

      if (HasContent (contentId))
        {
          m_replacementPolicy->Touch (contentId);
          continue;
        }

      auto sizeIt = m_virtualContentSizes.find (contentId);
      if (sizeIt != m_virtualContentSizes.end ())
        {
          InsertContent (contentId, sizeIt->second);
          NS_LOG_INFO ("Cache virtual request inserted content " << contentId
                       << " size=" << sizeIt->second);
        }
    }

  ScheduleNextVirtualRequest ();
}

void
CacheApplication::SendCacheContentUpdateAnnouncement (uint32_t contentId,
                                                     bool present,
                                                     double updateTimeSeconds,
                                                     uint32_t contentSizeBytes)
{
  if (!m_dnsUpdateAnnouncementsEnabled)
    {
      return;
    }

  if (!m_dnsSocket || !m_dnsConnected)
    {
      m_pendingCacheUpdates.push_back (
          {contentId, present, updateTimeSeconds, contentSizeBytes});
      return;
    }

  uint8_t buffer[kDnsCacheUpdateRecordSize];
  buffer[0] = kDnsCacheUpdateMessageType;
  m_advertisedCacheAddr.GetIpv4 ().Serialize (buffer + 1);
  uint16_t port = m_advertisedCacheAddr.GetPort ();
  buffer[5] = static_cast<uint8_t> ((port >> 8) & 0xff);
  buffer[6] = static_cast<uint8_t> (port & 0xff);
  std::memcpy (buffer + 7, &contentId, sizeof (contentId));
  buffer[11] = present ? 1 : 0;
  std::memcpy (buffer + 12, &updateTimeSeconds, sizeof (updateTimeSeconds));
  std::memcpy (buffer + 20, &contentSizeBytes, sizeof (contentSizeBytes));

  Ptr<Packet> packet = Create<Packet> (buffer, sizeof (buffer));
  int sent = m_dnsSocket->Send (packet);
  if (sent <= 0)
    {
      m_pendingCacheUpdates.push_back (
          {contentId, present, updateTimeSeconds, contentSizeBytes});
      return;
    }

  ++m_dnsUpdateTxPackets;
  m_dnsUpdateTxBytes += sizeof (buffer);

  NS_LOG_INFO ("Cache announced content update to DNS content=" << contentId
               << " present=" << present
               << " cache=" << m_advertisedCacheAddr.GetIpv4 ()
               << ":" << m_advertisedCacheAddr.GetPort ());
}

void
CacheApplication::FlushPendingCacheContentUpdates (void)
{
  if (!m_dnsUpdateAnnouncementsEnabled || m_dnsUpdateAnnouncementMode == "Disabled")
    {
      m_pendingCacheUpdates.clear ();
      return;
    }

  std::vector<PendingCacheUpdate> pending;
  pending.swap (m_pendingCacheUpdates);
  if (pending.empty ())
    {
      return;
    }

  if (m_dnsUpdateAnnouncementMode == "Deferred")
    {
      SendCacheContentUpdateReport (pending);
      return;
    }

  for (const auto& update : pending)
    {
      SendCacheContentUpdateAnnouncement (update.contentId,
                                          update.present,
                                          update.updateTimeSeconds,
                                          update.contentSizeBytes);
    }
}

void
CacheApplication::SendCacheContentUpdateReport (const std::vector<PendingCacheUpdate>& updates)
{
  if (!m_dnsSocket || !m_dnsConnected)
    {
      m_pendingCacheUpdates.insert (m_pendingCacheUpdates.end (), updates.begin (), updates.end ());
      return;
    }

  std::map<uint32_t, PendingCacheUpdate> latestUpdates;
  for (const auto& update : updates)
    {
      latestUpdates[update.contentId] = update;
    }

  std::vector<uint8_t> buffer;
  buffer.reserve (latestUpdates.size () * kDnsCacheUpdateRecordSize);
  for (const auto& update : latestUpdates)
    {
      uint8_t record[kDnsCacheUpdateRecordSize];
      record[0] = kDnsCacheUpdateMessageType;
      m_advertisedCacheAddr.GetIpv4 ().Serialize (record + 1);
      uint16_t port = m_advertisedCacheAddr.GetPort ();
      record[5] = static_cast<uint8_t> ((port >> 8) & 0xff);
      record[6] = static_cast<uint8_t> (port & 0xff);
      uint32_t contentId = update.first;
      std::memcpy (record + 7, &contentId, sizeof (contentId));
      record[11] = update.second.present ? 1 : 0;
      double updateTimeSeconds = update.second.updateTimeSeconds;
      std::memcpy (record + 12, &updateTimeSeconds, sizeof (updateTimeSeconds));
      uint32_t contentSizeBytes = update.second.contentSizeBytes;
      std::memcpy (record + 20, &contentSizeBytes, sizeof (contentSizeBytes));
      buffer.insert (buffer.end (), record, record + sizeof (record));
    }

  if (buffer.empty ())
    {
      return;
    }

  Ptr<Packet> packet = Create<Packet> (buffer.data (), buffer.size ());
  int sent = m_dnsSocket->Send (packet);
  if (sent <= 0)
    {
      m_pendingCacheUpdates.insert (m_pendingCacheUpdates.end (), updates.begin (), updates.end ());
      return;
    }

  ++m_dnsUpdateTxPackets;
  m_dnsUpdateTxBytes += static_cast<uint64_t> (sent);

  NS_LOG_INFO ("Cache sent deferred DNS content update report records=" << latestUpdates.size ()
               << " bytes=" << sent
               << " cache=" << m_advertisedCacheAddr.GetIpv4 ()
               << ":" << m_advertisedCacheAddr.GetPort ());
}

uint64_t CacheApplication::GetCacheHit () const { return m_cacheHit; }

uint64_t CacheApplication::GetCacheMiss () const { return m_cacheMiss; }

uint64_t CacheApplication::GetDnsUpdateTxPackets () const { return m_dnsUpdateTxPackets; }

uint64_t CacheApplication::GetDnsUpdateTxBytes () const { return m_dnsUpdateTxBytes; }

} // namespace ns3
