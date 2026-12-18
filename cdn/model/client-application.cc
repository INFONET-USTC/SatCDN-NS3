#include "client-application.h"
#include "ns3/log.h"
#include "ns3/uinteger.h"
#include "ns3/double.h"
#include "ns3/address.h"
#include "ns3/inet-socket-address.h"
#include "ns3/socket-factory.h"
#include "ns3/tcp-socket-factory.h"
#include "ns3/simulator.h"
#include "ns3/packet.h"
#include <algorithm>
#include <cstring>
#include <fstream>

namespace ns3 {

NS_LOG_COMPONENT_DEFINE ("ClientApplication");

TypeId
ClientApplication::GetTypeId ()
{
    static TypeId tid = TypeId ("ns3::ClientApplication")
        .SetParent<Application> ()
        .AddConstructor<ClientApplication> ()
        .AddAttribute ("Local",
                        "Local address",
                        AddressValue (),
                        MakeAddressAccessor (&ClientApplication::m_local),
                        MakeAddressChecker ())
        .AddAttribute ("ZipfAlpha",
                        "Zipf alpha parameter",
                        DoubleValue (1.0),
                        MakeDoubleAccessor (&ClientApplication::m_alpha),
                        MakeDoubleChecker<double> ())
        .AddAttribute ("ZipfRequests",
                        "Number of Zipf requests",
                        UintegerValue (1),
                        MakeUintegerAccessor (&ClientApplication::m_m),
                        MakeUintegerChecker<uint32_t> ())
        .AddAttribute ("CatalogSize",
                        "Total content catalog size",
                        UintegerValue (1),
                        MakeUintegerAccessor (&ClientApplication::m_M),
                        MakeUintegerChecker<uint32_t> ());
    return tid;
}

ClientApplication::ClientApplication () :
    m_originFallbackAddr (Ipv4Address::GetZero (), 0),
    m_hasOriginFallbackAddr (false),
    m_cacheFillTargetAddr (Ipv4Address::GetZero (), 0),
    m_hasCacheFillTargetAddr (false),
    m_inPathCacheFillStarted (false),
    m_dnsSocket (0),
    m_contentSocket (0),
    m_waitingForCacheHitCandidates (false),
    m_originFallbackActive (false),
    m_requestIndex (0),
    m_m (1),
    m_M (1),
    m_alpha (1.0),
    m_useExplicitList (false),
    m_writeResultOutput (false),
    m_resultRequestId (0),
    m_resultUserId (0),
    m_scheduledRequestTime (0.0),
    m_currentContentId (0),
    m_requestStatus ("created"),
    m_contentHeaderReceived (false),
    m_contentHeaderBytes (0),
    m_responseContentId (0),
    m_expectedContentSize (0),
    m_responseCacheHit (false),
    m_receivedContentSize (0),
    m_contentRttMeasured (false),
    m_contentRequestSendTime (Seconds (0)),
    m_contentRtt (Seconds (0)),
    m_dnsQueryTxPackets (0),
    m_dnsQueryTxBytes (0),
    m_dnsReplyRxPackets (0),
    m_dnsReplyRxBytes (0),
    m_totalDelay (Seconds (0)),
    m_completedRequests (0)
{
}

ClientApplication::~ClientApplication ()
{
}

void
ClientApplication::SetDnsServer (InetSocketAddress dnsAddr)
{
    m_dnsAddr = dnsAddr;
}

void
ClientApplication::SetOriginFallback (InetSocketAddress originAddr)
{
    m_originFallbackAddr = originAddr;
    m_hasOriginFallbackAddr = true;
    RegisterOriginEndpoint (originAddr);
}

void
ClientApplication::RegisterOriginEndpoint (InetSocketAddress originAddr)
{
    m_originEndpoints.insert (originAddr);
}

void
ClientApplication::SetCacheResolutionObservation (uint32_t contentId,
                                                 const CacheResolutionObservation& observation)
{
    NS_ABORT_MSG_IF (contentId != m_currentContentId, "DNS observation does not match in-flight request");
    m_cacheObservation = observation;
}

const CacheMissNotificationStats&
ClientApplication::GetCacheMissNotificationStats () const
{
    return m_notificationStats;
}

void
ClientApplication::SetCacheFillTarget (InetSocketAddress cacheAddr)
{
    m_cacheFillTargetAddr = cacheAddr;
    m_hasCacheFillTargetAddr = true;
}

void
ClientApplication::SetInPathCacheFillCallbacks (std::function<void(uint32_t, uint32_t)> beginCallback,
                                                  std::function<void(uint32_t, uint32_t)> completeCallback)
{
    m_inPathCacheFillBeginCallback = beginCallback;
    m_inPathCacheFillCompleteCallback = completeCallback;
}

void
ClientApplication::SetDynamicContentRequestCallback (std::function<uint32_t()> callback)
{
    m_dynamicContentRequestCallback = callback;
}

void
ClientApplication::SetRequestStartCallback (std::function<void(uint32_t)> callback)
{
    m_requestStartCallback = callback;
}

void
ClientApplication::SetRequestList (const std::vector<uint32_t> &contents)
{
    m_requestList = contents;
    m_useExplicitList = true;
}

void
ClientApplication::SetZipfParameters (uint32_t m, uint32_t M, double alpha)
{
    m_m = m;
    m_M = M;
    m_alpha = alpha;
}

void
ClientApplication::SetResultOutput (const std::string &filePath,
                                    uint32_t requestId,
                                    double scheduledTime,
                                    uint32_t userId)
{
    m_writeResultOutput = true;
    m_resultFilePath = filePath;
    m_resultRequestId = requestId;
    m_resultUserId = userId;
    m_scheduledRequestTime = scheduledTime;
}

void
ClientApplication::SetServiceNodeLabel (InetSocketAddress serviceAddr, const std::string &label)
{
    m_serviceNodeLabels[serviceAddr] = label;
}

void
ClientApplication::StartApplication ()
{
    m_requestStatus = "dnsConnecting";
    InetSocketAddress local = InetSocketAddress::ConvertFrom (m_local);

    m_dnsSocket = Socket::CreateSocket (GetNode (), TcpSocketFactory::GetTypeId ());
    m_dnsSocket->Bind (local);
    InetSocketAddress dnsAddr = InetSocketAddress::ConvertFrom (m_dnsAddr);
    m_dnsSocket->SetConnectCallback (
        MakeCallback (&ClientApplication::HandleDnsConnect, this),
        MakeCallback (&ClientApplication::HandleDnsConnectFailed, this));
    m_dnsSocket->Connect (dnsAddr);
    m_dnsSocket->SetRecvCallback (MakeCallback (&ClientApplication::HandleDnsResponse, this));

    if (!m_useExplicitList && !m_dynamicContentRequestCallback)
    {
        m_zipf = CreateObject<ZipfRandomVariable> ();
        m_zipf->SetAttribute ("N", UintegerValue (m_M));
        m_zipf->SetAttribute ("Alpha", DoubleValue (m_alpha));
    }

}

void
ClientApplication::StopApplication ()
{
    if (m_dnsSocket)
    {
        m_dnsSocket->Close ();
    }
    if (m_contentSocket)
    {
        m_contentSocket->Close ();
    }
    for (auto &socket : m_contentSockets)
    {
        if (socket && socket != m_contentSocket)
        {
            socket->Close ();
        }
    }
    m_contentSockets.clear ();
    m_contentSocketAddresses.clear ();
    m_contentRequestSendTimes.clear ();
    m_contentResponseStates.clear ();
    if (m_cacheCandidateTimeoutEvent.IsPending ())
    {
        m_cacheCandidateTimeoutEvent.Cancel ();
    }
}

void
ClientApplication::HandleDnsConnect (Ptr<Socket> socket)
{
    NS_LOG_INFO ("Client connected to DNS");
    Simulator::ScheduleNow (&ClientApplication::SendNextRequest, this);
}

void
ClientApplication::HandleDnsConnectFailed (Ptr<Socket> socket)
{
    m_requestStatus = "dnsConnectFailed";
    NS_LOG_WARN ("Client failed to connect to DNS");
}

void
ClientApplication::SendNextRequest ()
{
    uint32_t contentId;

    if (m_dynamicContentRequestCallback)
    {
        contentId = m_dynamicContentRequestCallback ();
        if (contentId == 0)
        {
            return;
        }
        ++m_requestIndex;
    }
    else if (m_useExplicitList)
    {
        if (m_requestIndex >= m_requestList.size ())
            return;
        contentId = m_requestList[m_requestIndex++];
    }
    else
    {
        if (m_requestIndex >= m_m)
            return;
        contentId = GenerateZipfRequest ();
        m_requestIndex++;
    }

    m_currentContentId = contentId;
    m_cacheObservation = {};
    m_requestOriginAttempts = 0;
    m_requestOriginAliasReplies = 0;
    m_requestCacheMissResponses = 0;
    m_requestCacheCandidateTimeout = false;
    m_scheduledRequestTime = Simulator::Now ().GetSeconds ();
    if (m_requestStartCallback)
    {
        m_requestStartCallback (contentId);
    }
    m_requestStatus = "dnsQuerySent";
    m_requestSendTime[contentId] = Simulator::Now ();
    Ptr<Packet> packet = Create<Packet> ((uint8_t*)&contentId, sizeof(uint32_t));
    int sent = m_dnsSocket->Send (packet);
    if (sent > 0)
    {
        ++m_dnsQueryTxPackets;
        m_dnsQueryTxBytes += static_cast<uint64_t> (sent);
    }
    NS_LOG_INFO ("Client sent DNS query for content " << contentId);
}

void
ClientApplication::HandleDnsResponse (Ptr<Socket> socket)
{
    Ptr<Packet> packet;
    while ((packet = socket->Recv ()))
    {
        if (packet->GetSize () == 0)
        {
            break;
        }

        ++m_dnsReplyRxPackets;
        m_dnsReplyRxBytes += packet->GetSize ();
        uint32_t oldSize = m_dnsResponseBuffer.size ();
        m_dnsResponseBuffer.resize (oldSize + packet->GetSize ());
        packet->CopyData (m_dnsResponseBuffer.data () + oldSize, packet->GetSize ());
    }

    if (m_dnsResponseBuffer.size () < 1)
    {
        return;
    }

    uint32_t addressCount = m_dnsResponseBuffer[0];
    uint32_t responseSize = 1 + addressCount * 6;
    if (addressCount == 0 || m_dnsResponseBuffer.size () < responseSize)
    {
        return;
    }

    std::vector<InetSocketAddress> serviceAddrs;
    for (uint32_t i = 0; i < addressCount; ++i)
    {
        uint32_t offset = 1 + i * 6;
        Ipv4Address ip = Ipv4Address::Deserialize (m_dnsResponseBuffer.data () + offset);
        uint16_t port = (m_dnsResponseBuffer[offset + 4] << 8) | m_dnsResponseBuffer[offset + 5];
        serviceAddrs.push_back (InetSocketAddress (ip, port));
    }
    m_dnsResponseBuffer.erase (m_dnsResponseBuffer.begin (),
                               m_dnsResponseBuffer.begin () + responseSize);
    StartContentRequests (serviceAddrs);
}

void
ClientApplication::StartContentRequests (const std::vector<InetSocketAddress>& serviceAddrs)
{
    m_dnsResolvedTime = Simulator::Now ();
    for (auto &socket : m_contentSockets)
    {
        if (socket)
        {
            socket->Close ();
        }
    }
    m_contentSockets.clear ();
    m_contentSocketAddresses.clear ();
    m_contentRequestSendTimes.clear ();
    m_contentResponseStates.clear ();
    m_contentSocket = 0;
    if (m_cacheCandidateTimeoutEvent.IsPending ())
    {
        m_cacheCandidateTimeoutEvent.Cancel ();
    }
    // A DNS answer may directly name the origin on a satellite-cache miss.  Such
    // an answer is not a cache candidate: it must start immediately and must not
    // enter the cache-candidate timeout/fallback path.
    m_waitingForCacheHitCandidates = false;
    m_originFallbackActive = false;
    m_contentHeaderReceived = false;
    m_contentHeaderBytes = 0;
    m_responseContentId = 0;
    m_expectedContentSize = 0;
    m_responseCacheHit = false;
    m_receivedContentSize = 0;
    m_contentRttMeasured = false;
    m_contentRtt = Seconds (0);
    m_inPathCacheFillStarted = false;
    m_requestStatus = "dnsResolved";

    uint32_t cacheCandidateCount = 0;
    for (const auto& serviceAddr : serviceAddrs)
    {
        auto serviceLabelIt = m_serviceNodeLabels.find (serviceAddr);
        std::string serviceLabel =
            serviceLabelIt == m_serviceNodeLabels.end () ? "unknown" : serviceLabelIt->second;
        NS_LOG_INFO ("Client received DNS answer for content " << m_currentContentId
                     << ": " << serviceAddr.GetIpv4 () << ":" << serviceAddr.GetPort ()
                     << " node=" << serviceLabel);

        Ptr<Socket> contentSocket = Socket::CreateSocket (GetNode (), TcpSocketFactory::GetTypeId ());
        m_contentSockets.push_back (contentSocket);
        m_contentSocketAddresses.emplace (contentSocket, serviceAddr);
        ContentResponseState responseState;
        responseState.connectStart = Simulator::Now ();
        const bool isDirectOrigin = m_originEndpoints.count (serviceAddr) != 0;
        if (isDirectOrigin)
        {
            ++m_requestOriginAttempts;
            m_requestOriginAliasReplies += serviceAddr != m_originFallbackAddr ? 1 : 0;
        }
        responseState.cacheCandidate = !isDirectOrigin;
        cacheCandidateCount += responseState.cacheCandidate ? 1 : 0;
        m_contentResponseStates.emplace (contentSocket, responseState);
        m_waitingForCacheHitCandidates =
            m_waitingForCacheHitCandidates || responseState.cacheCandidate;
        m_originFallbackActive = m_originFallbackActive || isDirectOrigin;
        m_requestStatus = isDirectOrigin ? "originConnecting" : "contentConnecting";
        contentSocket->SetConnectCallback (
            MakeCallback (&ClientApplication::HandleContentConnect, this),
            MakeCallback (&ClientApplication::HandleContentConnectFailed, this));
        contentSocket->Connect (serviceAddr);
        contentSocket->SetRecvCallback (MakeCallback (&ClientApplication::HandleContentResponse, this));
    }

    ++m_cacheCandidateCounts[cacheCandidateCount];
    if (m_waitingForCacheHitCandidates)
    {
        m_cacheCandidateTimeoutEvent =
            Simulator::Schedule (Seconds (3.0), &ClientApplication::HandleCacheCandidateTimeout, this);
    }
}

const std::map<uint32_t, uint64_t>&
ClientApplication::GetCacheCandidateCounts () const
{
    return m_cacheCandidateCounts;
}

void
ClientApplication::StartOriginFallbackRequest ()
{
    if (m_requestStatus == "completed" || m_originFallbackActive)
    {
        return;
    }

    if (m_cacheCandidateTimeoutEvent.IsPending ())
    {
        m_cacheCandidateTimeoutEvent.Cancel ();
    }

    for (auto &socket : m_contentSockets)
    {
        if (socket)
        {
            socket->Close ();
        }
    }
    m_contentSockets.clear ();
    m_contentSocketAddresses.clear ();
    m_contentRequestSendTimes.clear ();
    m_contentResponseStates.clear ();
    m_contentSocket = 0;
    m_waitingForCacheHitCandidates = false;
    m_originFallbackActive = true;

    if (!m_hasOriginFallbackAddr)
    {
        m_requestStatus = "originFallbackMissing";
        NS_LOG_WARN ("Client has no origin fallback address for content " << m_currentContentId);
        return;
    }
    ++m_requestOriginAttempts;

    auto serviceLabelIt = m_serviceNodeLabels.find (m_originFallbackAddr);
    std::string serviceLabel =
        serviceLabelIt == m_serviceNodeLabels.end () ? "unknown" : serviceLabelIt->second;
    NS_LOG_INFO ("Client falling back to origin for content " << m_currentContentId
                 << ": " << m_originFallbackAddr.GetIpv4 () << ":" << m_originFallbackAddr.GetPort ()
                 << " node=" << serviceLabel);

    Ptr<Socket> originSocket = Socket::CreateSocket (GetNode (), TcpSocketFactory::GetTypeId ());
    m_contentSockets.push_back (originSocket);
    m_contentSocketAddresses.emplace (originSocket, m_originFallbackAddr);
    ContentResponseState responseState;
    responseState.connectStart = Simulator::Now ();
    responseState.cacheCandidate = false;
    m_contentResponseStates.emplace (originSocket, responseState);
    m_requestStatus = "originConnecting";
    originSocket->SetConnectCallback (
        MakeCallback (&ClientApplication::HandleContentConnect, this),
        MakeCallback (&ClientApplication::HandleContentConnectFailed, this));
    originSocket->Connect (m_originFallbackAddr);
    originSocket->SetRecvCallback (MakeCallback (&ClientApplication::HandleContentResponse, this));
}

void
ClientApplication::HandleContentConnect (Ptr<Socket> socket)
{
    if (m_requestStatus == "completed")
    {
        socket->Close ();
        return;
    }

    auto stateIt = m_contentResponseStates.find (socket);
    bool cacheCandidate =
        stateIt != m_contentResponseStates.end () && stateIt->second.cacheCandidate;
    uint32_t requestFields[2] = {m_currentContentId, 0};
    if (cacheCandidate)
    {
        auto addressIt = m_contentSocketAddresses.find (socket);
        requestFields[1] =
            m_hasCacheFillTargetAddr &&
                    addressIt != m_contentSocketAddresses.end () &&
                    addressIt->second == m_cacheFillTargetAddr
                ? 1
                : 0;
    }
    uint32_t requestSize = cacheCandidate ? sizeof (requestFields) : sizeof (requestFields[0]);
    Ptr<Packet> req = Create<Packet> (reinterpret_cast<uint8_t*> (requestFields), requestSize);
    m_contentRequestSendTimes[socket] = Simulator::Now ();
    m_requestStatus = "contentRequestSent";
    NS_LOG_INFO ("Client sent content request " << m_currentContentId
                 << " allowCacheFill=" << requestFields[1]);
    socket->Send (req);
}

void
ClientApplication::HandleContentConnectFailed (Ptr<Socket> socket)
{
    auto stateIt = m_contentResponseStates.find (socket);
    if (stateIt != m_contentResponseStates.end () && stateIt->second.cacheCandidate)
    {
        MarkCacheCandidateFailed (socket, "connectFailed");
        return;
    }

    m_requestStatus = m_originFallbackActive ? "originConnectFailed" : "contentConnectFailed";
    NS_LOG_WARN ("Client failed to connect to content server");
}

void
ClientApplication::HandleContentResponse (Ptr<Socket> socket)
{
    if (m_contentSocket && socket != m_contentSocket)
    {
        socket->Close ();
        return;
    }

    Ptr<Packet> packet;
    while ((packet = socket->Recv ()))
    {
        if (packet->GetSize () == 0)
        {
            break;
        }

        auto stateIt = m_contentResponseStates.find (socket);
        if (stateIt == m_contentResponseStates.end ())
        {
            socket->Close ();
            return;
        }

        ContentResponseState& state = stateIt->second;
        uint32_t packetSize = packet->GetSize ();
        state.receivedSize += packetSize;
        if (!state.rttMeasured)
        {
            auto sendTimeIt = m_contentRequestSendTimes.find (socket);
            state.requestSendTime =
                sendTimeIt == m_contentRequestSendTimes.end () ? Simulator::Now () : sendTimeIt->second;
            state.rtt = Simulator::Now () - state.requestSendTime;
            state.rttMeasured = true;
        }

        if (!state.headerReceived)
        {
            uint32_t needed = sizeof (state.header) - state.headerBytes;
            uint32_t toCopy = std::min (needed, packetSize);
            packet->CopyData (state.header + state.headerBytes, toCopy);
            state.headerBytes += toCopy;

            if (state.headerBytes == sizeof (state.header))
            {
                uint32_t cacheHitFlag = 0;
                std::memcpy (&state.responseContentId, state.header, sizeof (state.responseContentId));
                std::memcpy (&state.expectedSize, state.header + 4, sizeof (state.expectedSize));
                std::memcpy (&cacheHitFlag, state.header + 8, sizeof (cacheHitFlag));
                state.cacheHit = cacheHitFlag != 0;
                state.headerReceived = true;

                if (state.cacheCandidate && !state.cacheHit)
                {
                    ++m_requestCacheMissResponses;
                    NS_LOG_INFO ("Client ignored cache miss response for content "
                                 << state.responseContentId);
                    MarkCacheCandidateFailed (socket, "cacheMiss");
                    return;
                }

                if (!m_contentSocket)
                {
                    m_contentSocket = socket;
                    auto addrIt = m_contentSocketAddresses.find (socket);
                    if (addrIt != m_contentSocketAddresses.end ())
                    {
                        auto serviceLabelIt = m_serviceNodeLabels.find (addrIt->second);
                        m_currentServiceNodeLabel =
                            serviceLabelIt == m_serviceNodeLabels.end () ? "unknown" : serviceLabelIt->second;
                    }
                    m_contentRequestSendTime = state.requestSendTime;
                    m_contentRtt = state.rtt;
                    m_contentRttMeasured = true;
                    CloseLosingContentSockets (socket);
                    if (m_cacheCandidateTimeoutEvent.IsPending ())
                    {
                        m_cacheCandidateTimeoutEvent.Cancel ();
                    }
                }

                m_responseContentId = state.responseContentId;
                m_expectedContentSize = state.expectedSize;
                m_responseCacheHit = state.cacheHit;
                m_contentHeaderReceived = true;
                // The direct origin stream traverses the selected access satellite.  We
                // record only content metadata while forwarding; this is intentionally not
                // inserted into the serving cache until the full stream completes.
                if (!state.cacheCandidate && !m_inPathCacheFillStarted &&
                    m_inPathCacheFillBeginCallback)
                {
                    m_inPathCacheFillStarted = true;
                    m_inPathCacheFillBeginCallback (state.responseContentId, state.expectedSize);
                }
                m_requestStatus = m_originFallbackActive ? "originReceiving" : "contentReceiving";
            }
        }

        if (socket == m_contentSocket)
        {
            m_receivedContentSize = state.receivedSize;
            if (state.headerReceived && state.receivedSize >= state.expectedSize)
            {
                CompleteContentRequest (socket);
                return;
            }
        }
    }
}

void
ClientApplication::HandleCacheCandidateTimeout ()
{
    if (!m_waitingForCacheHitCandidates || m_requestStatus == "completed")
    {
        return;
    }

    NS_LOG_INFO ("Client cache candidate timeout for content " << m_currentContentId
                 << ", falling back to origin");
    m_requestCacheCandidateTimeout = true;
    StartOriginFallbackRequest ();
}

void
ClientApplication::MarkCacheCandidateFailed (Ptr<Socket> socket, const std::string& reason)
{
    if (m_requestStatus == "completed" || m_originFallbackActive)
    {
        return;
    }

    NS_LOG_INFO ("Client cache candidate failed for content " << m_currentContentId
                 << " reason=" << reason);
    socket->Close ();
    m_contentResponseStates.erase (socket);
    m_contentSocketAddresses.erase (socket);
    m_contentRequestSendTimes.erase (socket);
    m_contentSockets.erase (std::remove (m_contentSockets.begin (), m_contentSockets.end (), socket),
                            m_contentSockets.end ());

    if (m_waitingForCacheHitCandidates && m_contentResponseStates.empty ())
    {
        NS_LOG_INFO ("Client received no cache-hit candidate for content " << m_currentContentId
                     << ", falling back to origin");
        StartOriginFallbackRequest ();
    }
}

void
ClientApplication::CompleteContentRequest (Ptr<Socket> socket)
{
    auto stateIt = m_contentResponseStates.find (socket);
    if (stateIt == m_contentResponseStates.end ())
    {
        return;
    }

    ContentResponseState& state = stateIt->second;
    auto it = m_requestSendTime.find (state.responseContentId);
    if (it != m_requestSendTime.end ())
    {
        Time transferDelay = Simulator::Now () - it->second;
        m_responseContentId = state.responseContentId;
        m_expectedContentSize = state.expectedSize;
        m_responseCacheHit = state.cacheHit;
        m_receivedContentSize = state.receivedSize;
        m_contentRtt = state.rtt;
        m_contentRttMeasured = true;
        m_totalDelay += m_contentRtt;
        m_completedRequests++;
        m_requestStatus = "completed";
        m_requestSendTime.erase (it);
        const auto missReason = ClassifyCacheMiss (m_responseCacheHit, m_cacheObservation);
        ++m_notificationStats.completedRequests;
        m_notificationStats.observedCompletedRequests += m_cacheObservation.observed;
        m_notificationStats.originConnectionAttempts += m_requestOriginAttempts;
        m_notificationStats.originAliasReplies += m_requestOriginAliasReplies;
        m_notificationStats.duplicateOriginAttemptRequests += m_requestOriginAttempts > 1;
        m_notificationStats.cacheMissResponses += m_requestCacheMissResponses;
        m_notificationStats.cacheCandidateTimeouts += m_requestCacheCandidateTimeout;
        if (!m_responseCacheHit)
        {
            ++m_notificationStats.completedMisses;
            m_notificationStats.observedCompletedMisses += m_cacheObservation.observed;
            m_notificationStats.missesWithStaleSelectedEntries +=
                m_cacheObservation.observed && m_cacheObservation.selectedStaleDirectoryCaches > 0;
            switch (missReason)
            {
            case CacheMissReason::UnreportedLiveCopy:
                ++m_notificationStats.unreportedLiveCopyMisses;
                ++m_notificationStats.notificationRelatedMisses;
                break;
            case CacheMissReason::StaleSelectedEntry:
                ++m_notificationStats.staleSelectionMisses;
                ++m_notificationStats.notificationRelatedMisses;
                break;
            case CacheMissReason::NoReplica: ++m_notificationStats.noReplicaMisses; break;
            case CacheMissReason::Unobserved: ++m_notificationStats.unobservedMisses; break;
            default: ++m_notificationStats.otherMisses; break;
            }
        }
        NS_LOG_INFO ("Client received content " << m_responseContentId
                    << " size=" << m_expectedContentSize
                    << " receivedBytes=" << m_receivedContentSize
                    << " cacheHit=" << m_responseCacheHit
                    << " completeTime=" << Simulator::Now ().GetSeconds () << "s"
                    << " delay=" << m_contentRtt.GetSeconds () << "s"
                    << " transferDelay=" << transferDelay.GetSeconds () << "s");
        if (m_inPathCacheFillStarted && m_inPathCacheFillCompleteCallback)
        {
            m_inPathCacheFillCompleteCallback (m_responseContentId, m_expectedContentSize);
        }
        if (m_writeResultOutput)
        {
            std::ofstream out (m_resultFilePath, std::ios::app);
            out << m_resultRequestId + m_requestIndex << " "
                << m_resultUserId << " "
                << m_scheduledRequestTime << " "
                << m_currentServiceNodeLabel << " "
                << (m_responseCacheHit ? 1 : 0) << " "
                << m_responseContentId << " "
                << m_expectedContentSize << " "
                << m_receivedContentSize << " "
                << Simulator::Now ().GetSeconds () << " "
                << m_contentRtt.GetSeconds () << " "
                << transferDelay.GetSeconds () << " "
                << (m_dnsResolvedTime.GetSeconds () - m_scheduledRequestTime) << " "
                << (state.connectStart - m_dnsResolvedTime).GetSeconds () << " "
                << (state.requestSendTime - state.connectStart).GetSeconds () << " "
                << state.rtt.GetSeconds () << " "
                << (Simulator::Now () - state.requestSendTime - state.rtt).GetSeconds () << " "
                << m_cacheObservation.observed << " " << m_cacheObservation.resolutionTimeSeconds << " "
                << m_cacheObservation.actualReplicas << " " << m_cacheObservation.directoryReplicas << " "
                << m_cacheObservation.liveDirectoryReplicas << " " << m_cacheObservation.selectedCaches << " "
                << m_cacheObservation.selectedLiveCaches << " "
                << m_cacheObservation.selectedStaleDirectoryCaches << " "
                << m_cacheObservation.directoryMissToOrigin << " "
                << m_requestOriginAttempts << " " << m_requestOriginAliasReplies << " "
                << m_requestCacheMissResponses << " " << m_requestCacheCandidateTimeout << " "
                << CacheMissReasonName (missReason) << "\n";
        }
    }

    if (m_cacheCandidateTimeoutEvent.IsPending ())
    {
        m_cacheCandidateTimeoutEvent.Cancel ();
    }
    socket->Close ();
    Simulator::ScheduleNow (&ClientApplication::SendNextRequest, this);
}

void
ClientApplication::CloseLosingContentSockets (Ptr<Socket> winner)
{
    for (auto &socket : m_contentSockets)
    {
        if (socket && socket != winner)
        {
            socket->Close ();
        }
    }
}

uint32_t
ClientApplication::GenerateZipfRequest ()
{
    return m_zipf->GetInteger ();
}

Time
ClientApplication::GetAverageDelay () const
{
    if (m_completedRequests == 0)
        return Seconds (0);
        
    return m_totalDelay / m_completedRequests;
}

uint64_t
ClientApplication::GetDnsQueryTxPackets () const
{
    return m_dnsQueryTxPackets;
}

uint64_t
ClientApplication::GetDnsQueryTxBytes () const
{
    return m_dnsQueryTxBytes;
}

uint64_t
ClientApplication::GetDnsReplyRxPackets () const
{
    return m_dnsReplyRxPackets;
}

uint64_t
ClientApplication::GetDnsReplyRxBytes () const
{
    return m_dnsReplyRxBytes;
}

std::string
ClientApplication::GetRequestStatus () const
{
    return m_requestStatus;
}

uint32_t
ClientApplication::GetCurrentContentId () const
{
    return m_currentContentId;
}

uint32_t
ClientApplication::GetExpectedContentSize () const
{
    return m_expectedContentSize;
}

uint32_t
ClientApplication::GetReceivedContentSize () const
{
    return m_receivedContentSize;
}

} // namespace ns3
